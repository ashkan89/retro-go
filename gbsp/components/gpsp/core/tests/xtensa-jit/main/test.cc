/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include "cpu.cc"
#include "xtensa/xtensa_jit.h"

static const u32 rom_base = 0x08000000;
static u32 slot;
alignas(4) static u8 page[0x8000];
static bool dispatch_test;
static s32 frame_remainder;

extern "C" {
u8 ws_cyc_seq[16][2];
u8 ws_cyc_nseq[16][2];
u32 gamepak_sticky_bit[1024 / 32];
u32 gamepak_size = sizeof(page);
u32 cheat_master_hook = UINT32_MAX;
u32 idle_loop_target_pc = UINT32_MAX;

u8 *load_gamepak_page(u32) { abort(); }
void process_cheats(void) { abort(); }
u32 update_gba(int cycles)
{
  assert(dispatch_test);
  frame_remainder = cycles;
  return 0x80000000;
}
u32 read_memory8(u32) { abort(); }
u32 read_memory16(u32) { abort(); }
u16 read_memory16_signed(u32) { abort(); }
u32 read_memory32(u32) { abort(); }
cpu_alert_type write_memory8(u32, u8) { abort(); }
cpu_alert_type write_memory16(u32, u16) { abort(); }
cpu_alert_type write_memory32(u32, u32) { abort(); }
}

static void reset_cache()
{
  gpsp_xtensa_init();
  assert(gpsp_xtensa_cache);
  slot = 0x100;
}

static void compare(u32 first, u32 second, bool thumb, u32 flags,
    u32 left, u32 right, bool preflight = false)
{
  u32 pc = rom_base + slot;
  unsigned width = thumb ? 2 : 4;
  assert(slot + 16 <= sizeof(page));
  if (thumb)
  {
    address16(page, slot) = first;
    address16(page, slot + 2) = second;
    address16(page, slot + 4) = 0x4700; // BX r0, interpreted
  }
  else
  {
    address32(page, slot) = first;
    address32(page, slot + 4) = second;
    address32(page, slot + 8) = 0xe7f000f0; // Unsupported encoding
  }
  address32(page, slot + 12) = 0x876fedcb;
  slot += 16;

  u32 input[REG_MAX] = {};
  input[0] = left;
  input[1] = right;
  input[REG_SP] = 0x03007f00;
  input[REG_PC] = pc;
  input[REG_CPSR] = (flags << 28) | (thumb ? 0x3f : 0x1f);
  input[CPU_MODE] = MODE_SYSTEM;
  memcpy(reg, input, sizeof(input));
  s32 expected_cycles = execute_arm_internal<true>(100, false);
  s32 first_cost = 100 - expected_cycles;
  assert(reg[REG_PC] == pc + width);
  expected_cycles = execute_arm_internal<true>(expected_cycles, false);
  u32 expected[REG_ARCH_COUNT];
  memcpy(expected, reg, sizeof(expected));

  memcpy(reg, input, sizeof(input));
  s32 cycles = 100;
  assert(!gpsp_xtensa_run(page, thumb, &cycles));
  if (preflight)
  {
    s32 short_budget = first_cost;
    assert(!gpsp_xtensa_run(page, thumb, &short_budget));
    assert(short_budget == first_cost);
    idle_loop_target_pc = pc + width;
    assert(!gpsp_xtensa_run(page, thumb, &cycles));
    idle_loop_target_pc = UINT32_MAX;
    cheat_master_hook = pc + width;
    assert(!gpsp_xtensa_run(page, thumb, &cycles));
    cheat_master_hook = UINT32_MAX;
    assert(memcmp(reg, input, sizeof(input)) == 0);
  }
  assert(gpsp_xtensa_run(page, thumb, &cycles));
  if (cycles != expected_cycles || memcmp(reg, expected, sizeof(expected)))
  {
    fprintf(stderr, "%s %08x/%08x, NZCV=%x, r0=%08x, r1=%08x\n",
        thumb ? "Thumb" : "ARM", first, second, flags, left, right);
    for (unsigned i = 0; i < REG_ARCH_COUNT; ++i)
      if (reg[i] != expected[i])
        fprintf(stderr, "reg[%u]: expected %08x, got %08x\n", i, expected[i], reg[i]);
    fprintf(stderr, "cycles: expected %d, got %d\n", expected_cycles, cycles);
    abort();
  }
}

static void compare_dispatch()
{
  gpsp_xtensa_deinit();
  address32(page, 0x100) = 0xe2800001; // ADD r0, r0, #1
  address32(page, 0x104) = 0xe2901007; // ADDS r1, r0, #7
  address32(page, 0x108) = 0xeafffffc; // B back to the first instruction
  u32 initial[REG_MAX] = {};
  initial[REG_PC] = rom_base + 0x100;
  initial[REG_CPSR] = 0x1f;
  initial[CPU_MODE] = MODE_SYSTEM;
  dispatch_test = true;
  memcpy(reg, initial, sizeof(initial));
  execute_arm(917);
  u32 expected[REG_ARCH_COUNT];
  memcpy(expected, reg, sizeof(expected));
  s32 expected_remainder = frame_remainder;

  reset_cache();
  for (unsigned run = 0; run < 2; run++)
  {
    memcpy(reg, initial, sizeof(initial));
    execute_arm(917);
    assert(!memcmp(expected, reg, sizeof(expected)));
    assert(frame_remainder == expected_remainder);
  }
  dispatch_test = false;
}

static void compare_loop(bool thumb)
{
  reset_cache();
  u32 pc = rom_base + slot;
  if (thumb)
  {
    address16(page, slot) = 0x4602; // MOV r2, r0
    address16(page, slot + 2) = 0x3801; // SUBS r0, #1
    address16(page, slot + 4) = 0xd1fc; // BNE to MOV
  }
  else
  {
    address32(page, slot) = 0x03a01013; // MOVEQ r1, #19
    address32(page, slot + 4) = 0xe2500001; // SUBS r0, r0, #1
    address32(page, slot + 8) = 0x1afffffc; // BNE to MOVEQ
  }
  s32 first_two = 2 * ws_cyc_seq[8][!thumb];
  reg[REG_PC] = pc;
  s32 warm = first_two;
  assert(!gpsp_xtensa_run(page, thumb, &warm));
  assert(!gpsp_xtensa_run(page, thumb, &warm)); // Compile at the budget boundary.
  for (unsigned idle = 0; idle < 2; ++idle)
  {
    idle_loop_target_pc = idle ? pc : UINT32_MAX;
    for (u32 counter = 1; counter <= 9; ++counter)
      for (s32 budget = first_two + 1; budget < 80; ++budget)
      {
        u32 input[REG_MAX] = {};
        input[0] = counter;
        input[1] = 0xbad;
        input[REG_PC] = pc;
        input[REG_CPSR] = 0x4000001f | (thumb ? 0x20 : 0);
        input[CPU_MODE] = MODE_SYSTEM;
        memcpy(reg, input, sizeof(input));
        s32 expected_cycles = budget;
        do
        {
          for (unsigned i = 0; i < 3; ++i)
            expected_cycles = execute_arm_internal<true>(expected_cycles, false);
        } while (reg[REG_PC] == pc && expected_cycles > first_two);
        u32 expected[REG_ARCH_COUNT];
        memcpy(expected, reg, sizeof(expected));

        memcpy(reg, input, sizeof(input));
        s32 cycles = budget;
        assert(gpsp_xtensa_run(page, thumb, &cycles));
        assert(cycles == expected_cycles);
        assert(!memcmp(expected, reg, sizeof(expected)));
      }
  }
  idle_loop_target_pc = UINT32_MAX;
}

extern "C" void app_main()
{
  memory_map_read[rom_base >> 15] = page;
  ws_cyc_seq[8][0] = 2;
  ws_cyc_seq[8][1] = 4;
  ws_cyc_nseq[8][0] = 5;
  ws_cyc_nseq[8][1] = 7;

  reset_cache();
  compare(0xe3a0001f, 0xe2801010, false, 0, 0, 0, true);
  compare(0xe1b00661, 0xe28f1210, false, 1, 0, 0x80000001);
  compare(0xe59f0004, 0xe59f1000, false, 3, 0, 0, true);
  compare(0x4802, 0x4902, true, 3, 0, 0, true);
  for (unsigned cond = 0; cond < 14; cond++)
    for (unsigned flags = 0; flags < 16; flags++)
    {
      compare((cond << 28) | 0x03a020ff, (cond << 28) | 0x0b000001,
          false, flags, 1, 2);
      compare(0x46c0, 0xd002 | (cond << 8), true, flags, 1, 2);
    }

  reset_cache();
  static const u32 values[] = {0, 1, 0x7fffffff, 0x80000000, 0xffffffff};
  for (u32 x : values)
    for (u32 y : values)
    {
      compare(0xe0902001, 0xe0503001, false, 15, x, y); // ADDS, SUBS
      compare(0xe0502001, 0xe0703001, false, 0, x, y);  // SUBS, RSBS
      compare(0x1842, 0x1a43, true, 15, x, y);          // ADDS, SUBS
      compare(0x4348, 0x4288, true, 0, x, y);           // MULS, CMP
    }
  for (unsigned shift = 0; shift < 32; shift++)
  {
    compare(0x0008 | (shift << 6), 0x080a | (shift << 6),
        true, 3, 0, 0x80000001);
    compare(0x1008 | (shift << 6), 0x46fa, true, 0, 0, 0x80000001);
    compare(0xe1b02061 | (shift << 7), 0xe1b03021 | (shift << 7),
        false, 3, 0, 0x87654321);
  }
  compare_loop(false);
  compare_loop(true);
  compare_dispatch();
  gpsp_xtensa_deinit();
  assert(!gpsp_xtensa_cache);
  puts("gpSP Xtensa JIT differential tests passed");
}
