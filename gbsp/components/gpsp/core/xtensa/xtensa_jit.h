/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef GPSP_XTENSA_JIT_H
#define GPSP_XTENSA_JIT_H

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned (*gpsp_xtensa_native)(volatile u32 *regs, unsigned iterations);

struct gpsp_xtensa_block
{
  u32 key;
  u32 target;
  gpsp_xtensa_native run;
  u8 count;
  u8 literal_loads;
  u8 ram_load_width : 3;
  u8 last_literal : 1;
  u8 pending : 1;
};

extern struct gpsp_xtensa_block *gpsp_xtensa_cache;
enum { GPSP_XTENSA_CACHE_BITS = 10 };

void gpsp_xtensa_init(void);
void gpsp_xtensa_deinit(void);
void gpsp_xtensa_prepare(struct gpsp_xtensa_block *block, u32 key, const u8 *page);

#ifdef __cplusplus
}
#endif

/* Cheap dispatch filter for instruction classes that can start a block.
 * A direct branch only terminates a block. */
static inline bool gpsp_xtensa_candidate(u32 opcode, bool thumb)
{
  if (thumb)
    return opcode < 0x4700 || (opcode >= 0x4800 && opcode < 0x5000) ||
        (opcode >= 0xa000 && opcode < 0xb100);
  return (opcode & 0x0c000000) == 0 || (opcode & 0xff7f0000) == 0xe51f0000;
}

/* The interpreter supplies live NZCV. Pack it into CPSR only when a block
 * can run. All entries stay private to the emulation task. */
static inline bool gpsp_xtensa_run(const u8 *page, bool thumb, s32 *cycles,
    u32 n_flag, u32 z_flag, u32 c_flag, u32 v_flag)
{
  u32 pc = reg[REG_PC];
  unsigned region = pc >> 24;
  if (!gpsp_xtensa_cache || region < 8 || region > 13)
    return false;

  u32 key = pc | thumb;
  u32 hash = (key ^ (key >> 11)) * UINT32_C(0x9e3779b1);
  struct gpsp_xtensa_block *block =
      &gpsp_xtensa_cache[hash >> (32 - GPSP_XTENSA_CACHE_BITS)];
  if (block->key != key || block->pending)
    gpsp_xtensa_prepare(block, key, page);
  if (!block->run)
    return false;

  unsigned width = thumb ? 2 : 4;
  unsigned span = block->count * width;
  s32 wait = ws_cyc_seq[region][!thumb];
  s32 literal_wait = block->literal_loads ? ws_cyc_nseq[region][1] : 0;
  s32 total = block->count * wait + block->literal_loads * literal_wait;
  s32 before_last = total - wait - (block->last_literal ? literal_wait : 0);
  /* The interpreter may overrun the deadline on the last instruction only.
   * Leave interior idle targets and cheat hooks to its per-instruction path. */
  if (*cycles <= before_last ||
      idle_loop_target_pc - (pc + width) < span - width ||
      cheat_master_hook - pc < span)
    return false;

  s32 branch_wait = ws_cyc_nseq[region][!thumb];
  unsigned iterations = 1;
  bool self_loop = block->target == pc;
  if (self_loop && idle_loop_target_pc != pc && total + branch_wait > 0)
  {
    iterations += (unsigned)(*cycles - before_last - 1) / (total + branch_wait);
  }
  reg[REG_CPSR] = (n_flag << 31) | (z_flag << 30) | (c_flag << 29) |
      (v_flag << 28) | (reg[REG_CPSR] & 0xff);
  unsigned result = block->run(reg, iterations);
  if (block->ram_load_width)
  {
    /* The last instruction can overrun the budget. A failed RAM guard
     * leaves its destination untouched and resumes at the load opcode. */
    if (result)
      total += ws_cyc_nseq[result][block->ram_load_width == 4];
    else
    {
      total -= wait;
      span -= width;
    }
    *cycles -= total;
    reg[REG_PC] = pc + span;
    if (reg[REG_PC] == idle_loop_target_pc && *cycles > 0)
      *cycles = 0;
    return true;
  }
  bool taken = result & 1;
  unsigned executed = iterations - (result >> 1);
  u32 next_pc = taken ? block->target : pc + span;
  *cycles -= (s32)executed * total;
  /* Earlier native iterations all took the branch. Thumb pays the
   * nonsequential cost even when its final conditional branch falls through. */
  if (block->target)
    *cycles -= (s32)(executed - (!taken && !thumb)) * branch_wait;
  if (next_pc == idle_loop_target_pc && *cycles > 0)
    *cycles = 0;
  reg[REG_PC] = next_pc;
  return true;
}

#endif
