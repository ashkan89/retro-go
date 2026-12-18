"""Check generated 65C816 translations and tile drawing on QEMU's RV32 machine."""

import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--cxx", default="riscv32-esp-elf-g++")
parser.add_argument("--qemu", default="qemu-system-riscv32")
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
temp = TemporaryDirectory(prefix="snes9x-rv32-")
work = Path(temp.name)
core = root / "retro-core/components/snes9x-full"

(work / "esp_cache.h").write_text("""
#include <stddef.h>
#define ESP_OK 0
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 1
#define ESP_CACHE_MSYNC_FLAG_DIR_M2C 2
#define ESP_CACHE_MSYNC_FLAG_TYPE_DATA 4
#define ESP_CACHE_MSYNC_FLAG_TYPE_INST 8
static int cache_calls;
static int cache_error;
inline int esp_cache_msync(void *, size_t, int) { ++cache_calls; return cache_error; }
""")
(work / "esp_heap_caps.h").write_text("""
#include <stddef.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
alignas(64) static unsigned char exec_memory[160 * 1024];
inline void *heap_caps_aligned_alloc(size_t, size_t, unsigned) { return exec_memory; }
""")
(work / "start.S").write_text("""
.section .text.start, "ax"
.global _start
_start:
    la sp, stack_top
    call test_main
1:  j 1b
""")
(work / "test.ld").write_text("""
ENTRY(_start)
SECTIONS {
    . = 0x80000000;
    .text : { *(.text.start) *(.text*) }
    .rodata : { *(.rodata*) *(.srodata*) }
    .data : { *(.data*) *(.sdata*) }
    .bss : { *(.bss*) *(.sbss*) *(COMMON) }
    . = ALIGN(16);
    . += 65536;
    stack_top = .;
}
""")
(work / "test.cpp").write_text("""
#include "snes9x.h"
#include "65c816.h"
#include "memmap.h"
#include "cpuexec.h"
#include "rv32_jit.inc"

SRegisters Registers;
SICPU ICPU;
SCPUState CPU;
STimings Timings;
SSettings Settings;
CMemory Memory;
uint8 OpenBus;
static uint8 rom[4096];

static void check(bool passed, unsigned id)
{
    if (!passed)
        *reinterpret_cast<volatile unsigned *>(0x100000) = (id << 16) | 0x3333;
}

static bool run(unsigned pc, unsigned mode)
{
    Registers.PCw = pc;
    Registers.P.W = mode;
    CPU.Cycles = 0;
    return rg_snes_run_rv32_block(rom[pc]);
}

extern "C" void test_main()
{
    // 16-bit LDA #$ffff, INC A, LDX #$8000, DEX, LDA #$0001, SEC.
    const unsigned code[] = {0xa9, 0xff, 0xff, 0x1a, 0xa2, 0, 0x80, 0xca, 0xa9, 1, 0, 0x38};
    for (unsigned i = 0; i < sizeof(code) / sizeof(*code); ++i)
        rom[i] = code[i];
    // 8-bit LDA #$00, DEC A, LDY #$ff, INY, CLV, SED.
    const unsigned code8[] = {0xa9, 0, 0x3a, 0xa0, 0xff, 0xc8, 0xb8, 0xf8};
    for (unsigned i = 0; i < sizeof(code8) / sizeof(*code8); ++i)
        rom[32 + i] = code8[i];
    rom[64] = 0xa9; rom[65] = 0xff; rom[66] = 0x7f; rom[67] = 0x1a;
    rom[96] = 0xa9; rom[97] = 0x00; rom[98] = 0x00; rom[99] = 0x3a;
    rom[128] = 0xa9; rom[129] = 0x42; // Next opcode is unsupported.
    rom[160] = rom[161] = 0xea;
    const unsigned logic[] = {0xa9, 0x34, 0x12, 0x09, 0x00, 0x80,
                              0x29, 0xff, 0x80, 0x49, 0x11, 0x08, 0xaa, 0xa8};
    for (unsigned i = 0; i < sizeof(logic) / sizeof(*logic); ++i)
        rom[192 + i] = logic[i];
    rom[224] = 0x8a; rom[225] = 0x9b; rom[226] = 0xbb; rom[227] = 0xba;
    const uint8 compares8[] = {0xa9, 0x00, 0xc9, 0x01, 0xa2, 0xff, 0xe0, 0x80,
                               0xa0, 0x20, 0xc0, 0x20, 0xb8};
    const uint8 compares16[] = {0xa0, 0x00, 0x00, 0xc0, 0x01, 0x00, 0xf8};
    const uint8 compare_then_change[] = {0xc9, 0x00, 0x80, 0x1a, 0xd8};
    for (unsigned i = 0; i < sizeof(compares8); ++i)
        rom[256 + i] = compares8[i];
    for (unsigned i = 0; i < sizeof(compares16); ++i)
        rom[272 + i] = compares16[i];
    for (unsigned i = 0; i < sizeof(compare_then_change); ++i)
        rom[288 + i] = compare_then_change[i];
    const uint8 mixed_width[] = {0xa9, 0x34, 0x12, 0xa2, 0x81, 0xea};
    for (unsigned i = 0; i < sizeof(mixed_width); ++i)
        rom[304 + i] = mixed_width[i];
    const uint8 shifts[] = {0x0a, 0x4a, 0x38, 0x6a, 0x2a, 0x2a};
    for (unsigned i = 0; i < sizeof(shifts); ++i)
        rom[336 + i] = shifts[i];
    rom[4094] = rom[4095] = 0xea;
    CPU.PCBase = Memory.ROM = rom;
    Memory.CalculatedSize = sizeof(rom);
    CPU.NextEvent = Timings.NextIRQTimer = 255;
    CPU.MemSpeed = 8;
    check(run(0, 0), 1);
    check(Registers.PCw == 12 && CPU.Cycles == 114, 2);
    check(Registers.A.W == 1 && Registers.X.W == 0x7fff && OpenBus == 0, 3);
    check(ICPU._Carry == 1 && ICPU._Zero == 1 && ICPU._Negative == 0, 4);
    check(cache_calls == 2 && run(0, 0) && cache_calls == 2, 5);
    CPU.NextEvent = 114;
    check(!run(0, 0) && CPU.Cycles == 0 && Registers.PCw == 0, 6);
    CPU.NextEvent = 255;
    CPU.NMIPending = TRUE;
    Timings.NMITriggerPos = 70;
    check(!run(0, 0), 7);
    CPU.NMIPending = FALSE;
    Timings.NextIRQTimer = 80;
    check(!run(0, 0), 8);
    Timings.NextIRQTimer = 255;
    CPU.IRQLine = TRUE;
    check(!run(0, 0), 9);
    CPU.IRQLine = FALSE;
    Registers.A.W = 0x5501;
    ICPU._Overflow = 1;
    check(run(32, Emulation | MemoryFlag | IndexFlag), 10);
    check(Registers.A.W == 0x55ff && Registers.Y.W == 0 && OpenBus == 0xff, 11);
    check(ICPU._Zero == 0 && ICPU._Negative == 0 &&
          ICPU._Overflow == 0 && CheckDecimal() && CPU.Cycles == 88, 12);
    check(run(64, 0) && Registers.A.W == 0x8000 && ICPU._Negative == 0x80 &&
          ICPU._Zero != 0, 13);
    check(run(96, 0) && Registers.A.W == 0xffff && ICPU._Negative == 0xff, 14);
    check(!run(128, 0) && !run(4094, 0), 15);
    Settings.SA1 = TRUE;
    check(!run(0, 0), 16);
    Settings.SA1 = FALSE;
    check(run(192, 0) && Registers.A.W == 0x8825 && Registers.X.W == 0x8825 &&
          Registers.Y.W == 0x8825 && OpenBus == 0x08 && CPU.Cycles == 124, 17);
    Registers.A.W = 0x55aa;
    Registers.X.W = 0x0080;
    Registers.Y.W = 0;
    Registers.S.W = 0x01f0;
    check(run(224, MemoryFlag | IndexFlag) && Registers.A.W == 0x5580 &&
          Registers.X.W == 0x00f0 && Registers.Y.W == 0x0080 && ICPU._Negative == 0xf0 && OpenBus == 0x08, 18);
    check(run(256, Emulation) && Registers.PCw == 268 && CPU.Cycles == 96 &&
          Registers.AL == 0 && Registers.XL == 0xff && Registers.YL == 0x20 &&
          ICPU._Zero == 0 && ICPU._Negative == 0 && ICPU._Carry == 1 && OpenBus == 0x20, 20);
    check(run(272, 0) && CPU.Cycles == 62 && Registers.Y.W == 0 &&
          ICPU._Carry == 0 && ICPU._Negative == 0xff && ICPU._Zero != 0 &&
          CheckDecimal() && OpenBus == 0, 21);
    Registers.A.W = 0x7fff;
    check(run(288, 0) && CPU.Cycles == 52 && Registers.A.W == 0x8000 &&
          ICPU._Carry == 0 && ICPU._Negative == 0x80 && ICPU._Zero != 0 &&
          !CheckDecimal() && OpenBus == 0x80, 22);
    Registers.X.W = 0;
    check(run(304, IndexFlag) && CPU.Cycles == 54 && Registers.A.W == 0x1234 &&
          Registers.X.W == 0x0081 && ICPU._Negative == 0x81 && OpenBus == 0x81, 23);
    for (unsigned bits : {8u, 16u})
    {
        unsigned mask = (1u << bits) - 1;
        for (unsigned input = 0; input <= mask; input += bits == 8 ? 1 : 17)
        {
            unsigned a = input;
            a = (a << 1) & mask;
            a >>= 1;
            unsigned carry = a & 1;
            a = (a >> 1) | (1u << (bits - 1)); // SEC; ROR.
            for (unsigned i = 0; i < 2; ++i)
            {
                unsigned result = ((a << 1) | carry) & mask;
                carry = a >> (bits - 1);
                a = result;
            }
            Registers.A.W = input | (bits == 8 ? 0x5500 : 0);
            check(run(336, bits == 8 ? Emulation : 0) && Registers.PCw == 342 && CPU.Cycles == 84, 24);
            check(Registers.A.W == (a | (bits == 8 ? 0x5500 : 0)) && ICPU._Carry == carry &&
                  (ICPU._Zero == 0) == (a == 0) && ICPU._Negative == (a >> (bits - 8)) && OpenBus == 0x81, 25);
        }
    }
    // A single mode's 512-byte loop should stay resident on the next pass.
    // Each pair ends at an unsupported opcode, so every entry is independent.
    for (unsigned pc = 512; pc < 1024; pc += 4)
    {
        rom[pc] = rom[pc+1] = 0xea;
        check(run(pc, 0) && Registers.PCw == pc + 2 && CPU.Cycles == 28, 26);
    }
    const int warm = cache_calls;
    for (unsigned pc = 512; pc < 1024; pc += 4)
        check(run(pc, 0) && cache_calls == warm, 27);
    cache_error = 1;
    check(!run(160, 0) && disabled && !run(0, 0), 19);
    *reinterpret_cast<volatile unsigned *>(0x100000) = 0x5555;
}
""")

elf = work / "jit-test.elf"
subprocess.run([
    args.cxx, "-march=rv32imac_zicsr_zifencei", "-mabi=ilp32", "-msmall-data-limit=0",
    "-O2", "-std=c++23", "-DHAVE_STDINT_H", "-D__BYTE_ORDER=__BYTE_ORDER__", "-fno-exceptions", "-fno-rtti",
    "-ffunction-sections", "-fdata-sections", "-nostdlib", "-Wl,--gc-sections",
    "-I", work, "-I", core, "-I", core / "upstream", "-T", work / "test.ld",
    work / "start.S", work / "test.cpp", "-o", elf,
], check=True)
subprocess.run([args.qemu, "-machine", "virt", "-bios", "none", "-nographic", "-kernel", elf],
               timeout=15, check=True)
print("Snes9x RV32 JIT passed native execution, register-width, status and timing tests")

# Compile both renderers into one image so the data and compiler flags match.
# Count only the draw loop. The host kernel test checks each output byte.
(work / "rows.cpp").write_text(r"""
#include "ppu_fast.h"
struct alignas(4) Row { uint16_t color[8]; uint8_t depth[8], index[8]; };
static Row rows[4096];
static uint16_t palette[256];
static unsigned counter()
{
    unsigned result;
    asm volatile("csrr %0, minstret" : "=r"(result) :: "memory");
    return result;
}
static void print_hex(unsigned value)
{
    auto uart = reinterpret_cast<volatile uint8_t *>(0x10000000);
    for (int shift = 28; shift >= 0; shift -= 4)
        *uart = "0123456789abcdef"[(value >> shift) & 15];
    *uart = '\n';
}
template<bool packed>
__attribute__((noinline)) static void render()
{
    for (auto &row : rows)
    {
        if constexpr (packed)
            RetroGoSnes::draw_tile_row<FLIP>(row.color, row.depth, row.index, palette,
                                             0x9f9f9f9fu, 0x20202020u);
        else
            for (unsigned x = 0; x < 8; ++x)
            {
                const unsigned index = row.index[FLIP ? 7 - x : x];
                if (row.depth[x] < 32 && index)
                {
                    row.color[x] = palette[index];
                    row.depth[x] = 32;
                }
            }
    }
}
template<bool packed> static unsigned run(unsigned kind)
{
    for (unsigned i = 0; i < 4096; ++i)
        for (unsigned x = 0; x < 8; ++x)
        {
            rows[i].color[x] = 0;
            rows[i].depth[x] = kind == 1 ? (i + 13*x) % 56 : kind == 2 ? 36 : 0;
            rows[i].index[x] = kind == 3 ? 0 : kind == 0 ? 1 + ((i+x) & 15) : (i+x) & 3;
        }
    unsigned start = counter();
    render<packed>();
    print_hex(counter() - start);
    unsigned hash = 0;
    for (auto &row : rows)
        for (unsigned x = 0; x < 8; ++x)
            hash = (hash + row.color[x] + row.depth[x]) * 16777619u;
    return hash;
}
extern "C" void test_main()
{
    for (unsigned x = 0; x < 256; ++x)
        palette[x] = x * 8191;
    for (unsigned kind = 0; kind < 4; ++kind)
    {
        const unsigned reference = run<false>(kind);
        if (run<true>(kind) != reference)
            *reinterpret_cast<volatile unsigned *>(0x100000) = 0x13333;
    }
    *reinterpret_cast<volatile unsigned *>(0x100000) = 0x5555;
}
""")
for flip in (0, 1):
    elf = work / "rows.elf"
    subprocess.run([args.cxx, "-std=c++17", "-O2", "-nostartfiles", "-msmall-data-limit=0",
                    "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", f"-DFLIP={flip}",
                    "-I", core, "-T", work / "test.ld", work / "start.S", work / "rows.cpp",
                    "-o", elf], check=True)
    output = subprocess.check_output([args.qemu, "-machine", "virt", "-bios", "none", "-nographic",
                                      "-icount", "shift=0,sleep=off", "-kernel", elf], timeout=15)
    counts = [int(n, 16) for n in output.split()]
    assert len(counts) == 8
    for i, scene in enumerate(("opaque", "mixed", "covered", "transparent")):
        before, after = counts[2*i:2*i+2]
        print(f"flip={flip} {scene}: {before:,} -> {after:,} RV32 instructions")
