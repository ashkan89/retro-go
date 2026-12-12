/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include "esp_cpu.h"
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
u32 read_memory32(u32 address)
{
  // Used by the unaligned word read in the RAM guard test.
  assert((address >> 24) == 3);
  u32 word = readaddress32(iwram + 0x8000, address & 0x7ffc);
  unsigned shift = (address & 3) * 8;
  return (word >> shift) | (word << ((32 - shift) & 31));
}
cpu_alert_type write_memory8(u32, u8) { abort(); }
cpu_alert_type write_memory16(u32, u16) { abort(); }
cpu_alert_type write_memory32(u32, u32) { abort(); }
}

static bool run_block(bool thumb, s32 *cycles)
{
  u32 psr = reg[REG_CPSR];
  return gpsp_xtensa_run(page, thumb, cycles, psr >> 31, (psr >> 30) & 1,
      (psr >> 29) & 1, (psr >> 28) & 1);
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
  assert(!run_block(thumb, &cycles));
  if (preflight)
  {
    s32 short_budget = first_cost;
    assert(!run_block(thumb, &short_budget));
    assert(short_budget == first_cost);
    idle_loop_target_pc = pc + width;
    assert(!run_block(thumb, &cycles));
    idle_loop_target_pc = UINT32_MAX;
    cheat_master_hook = pc + width;
    assert(!run_block(thumb, &cycles));
    cheat_master_hook = UINT32_MAX;
    assert(memcmp(reg, input, sizeof(input)) == 0);
  }
  assert(run_block(thumb, &cycles));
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
  assert(!run_block(thumb, &warm));
  assert(!run_block(thumb, &warm)); // Compile at the budget boundary.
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
        assert(run_block(thumb, &cycles));
        assert(cycles == expected_cycles);
        assert(!memcmp(expected, reg, sizeof(expected)));
      }
  }
  idle_loop_target_pc = UINT32_MAX;
}

static void compare_ram_loads()
{
  reset_cache();
  ws_cyc_nseq[2][0] = 3;
  ws_cyc_nseq[2][1] = 6;
  ws_cyc_nseq[3][0] = ws_cyc_nseq[3][1] = 1;
  memory_map_read[0x02000000 >> 15] = ewram;
  memory_map_read[0x03000000 >> 15] = iwram + 0x8000;
  memory_map_read[0x03008000 >> 15] = iwram + 0x8000;
  memory_map_read[0x03ff8000 >> 15] = iwram + 0x8000;
  address32(ewram, 4) = 0x12345678;
  address32(iwram + 0x8000, 4) = 0x89abcdef;
  address32(iwram + 0x8000, 0x7f04) = 0x76543210;
  compare(0x230f, 0x6842, true, 3, 0x02000000, 0); // MOVS; LDR r2, [r0, #4]
  compare(0x230f, 0x7942, true, 3, 0x03008000, 0); // LDRB immediate
  compare(0x230f, 0x8882, true, 3, 0x03ff8000, 0); // LDRH immediate
  compare(0x230f, 0x5842, true, 3, 0x03008000, 4); // LDR register offset
  compare(0x230f, 0x5a42, true, 3, 0x03008000, 4); // LDRH register offset
  compare(0x230f, 0x5c42, true, 3, 0x03008000, 4); // LDRB register offset
  compare(0x230f, 0x9a01, true, 3, 0, 0); // LDR r2, [SP, #4]
  compare(0xe3a0300f, 0xe5102004, false, 3, 0x03008008, 0); // LDR negative offset
  compare(0xe3a0300f, 0xe5d02005, false, 3, 0x02000000, 0); // LDRB
  compare(0xe3a0300f, 0xe1d020b4, false, 3, 0x03008000, 0); // LDRH

  const u32 pc = rom_base + slot;
  address16(page, slot) = 0x230f;
  address16(page, slot + 2) = 0x6842;
  address16(page, slot + 4) = 0x4700;
  // Both an unaligned RAM word and an I/O address must exit at the load.
  const u32 guarded_bases[] = {0x03008001u, 0x04000000u};
  for (u32 base : guarded_bases)
  {
    u32 input[REG_MAX] = {};
    input[0] = base;
    input[2] = 0xdeadbeef;
    input[REG_PC] = pc;
    input[REG_CPSR] = 0xf000003f;
    input[CPU_MODE] = MODE_SYSTEM;
    memcpy(reg, input, sizeof(input));
    if (base == 0x03008001)
    {
      s32 warm = 100;
      assert(!run_block(true, &warm));
    }
    s32 cycles = 100;
    assert(run_block(true, &cycles));
    assert(reg[REG_PC] == pc + 2 && reg[2] == input[2] && reg[3] == 15);
    assert(reg[REG_CPSR] == 0x3000003f);
    assert(cycles == 100 - ws_cyc_seq[8][0]);
    if (base == 0x03008001)
    {
      execute_arm_internal<true>(cycles, false);
      assert(reg[2] == 0xef89abcd);
    }
  }
}

static void test_code_bank_reuse()
{
  reset_cache();
  // Issue enough flag-writing native code to overwrite the first bank,
  // then revisit every PC with an independent expected result.
  const unsigned block_bytes = 16 * sizeof(u32);
  for (u32 offset = 0x100; offset + block_bytes <= sizeof(page); offset += block_bytes)
    for (unsigned i = 0; i < 16; ++i)
      address32(page, offset + i * 4) = 0xe2900001; // ADDS r0, r0, #1
  for (unsigned pass = 0; pass < 2; ++pass)
    for (u32 offset = 0x100; offset + block_bytes <= sizeof(page); offset += block_bytes)
    {
      reg[0] = offset;
      reg[REG_PC] = rom_base + offset;
      reg[REG_CPSR] = 0x1f;
      s32 cycles = 100;
      if (!run_block(false, &cycles))
        assert(run_block(false, &cycles));
      assert(reg[0] == offset + 16 && reg[REG_PC] == rom_base + offset + block_bytes);
      assert(cycles == 100 - 16 * ws_cyc_seq[8][1]);
      assert(reg[REG_CPSR] == 0x1f);
    }
}

static void benchmark_dispatch()
{
  static const u16 program[] = {
    0x2203, // MOVS r2, #3
    0x3301, // ADDS r3, #1
    0x4053, // EORS r3, r2
    0x3401, // ADDS r4, #1
    0x686a, // LDR r2, [r5, #4]
    0x18b6, // ADDS r6, r6, r2
    0x3801, // SUBS r0, #1
    0xd1f7, // BNE to MOVS
    0xe7fe, // B .
  };
  ws_cyc_nseq[3][1] = 1;
  address32(iwram + 0x8000, 4) = 17;
  memory_map_read[0x03008000 >> 15] = iwram + 0x8000;
  memcpy(page + 0x100, program, sizeof(program));
  dispatch_test = true;
  u32 input[REG_MAX] = {};
  input[0] = 254;
  input[5] = 0x03008000;
  input[REG_PC] = rom_base + 0x100;
  input[REG_CPSR] = 0x3f;
  input[CPU_MODE] = MODE_SYSTEM;
  u32 expected[REG_ARCH_COUNT];
  s32 expected_remainder = 0;
  for (unsigned jit = 0; jit < 2; ++jit)
  {
    if (jit)
      reset_cache();
    else
      gpsp_xtensa_deinit();
    u32 best = UINT32_MAX;
    for (unsigned trial = 0; trial < 10; ++trial)
    {
      memcpy(reg, input, sizeof(input));
      u32 start = esp_cpu_get_cycle_count();
      execute_arm(2200);
      u32 elapsed = esp_cpu_get_cycle_count() - start;
      if (trial >= 2)
        best = MIN(best, elapsed);
      if (!jit && trial == 0)
      {
        memcpy(expected, reg, sizeof(expected));
        expected_remainder = frame_remainder;
      }
      assert(!memcmp(expected, reg, sizeof(expected)));
      assert(frame_remainder == expected_remainder);
    }
    printf("Thumb RAM loop %s: %lu CPU ticks, r6=%lu, remainder=%ld\n",
        jit ? "JIT" : "interpreter", (unsigned long)best,
        (unsigned long)reg[6], (long)frame_remainder);
  }
  dispatch_test = false;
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
  compare_ram_loads();
  compare_dispatch();
  test_code_bank_reuse();
  benchmark_dispatch();
  gpsp_xtensa_deinit();
  assert(!gpsp_xtensa_cache);
  puts("gpSP Xtensa JIT differential tests passed");
}
