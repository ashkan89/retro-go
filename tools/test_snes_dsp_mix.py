"""Compare the upstream and P4 DSP mixer through PCM, echo RAM and DSP state."""

import argparse
from pathlib import Path
import subprocess
import tempfile


SUPPORT = """#pragma once
struct Resampler {
    unsigned hash = 2166136261u, count = 0, nonzero = 0;
    void push_sample(int l, int r) {
        hash = (hash ^ unsigned(l)) * 16777619u;
        hash = (hash ^ unsigned(r)) * 16777619u;
        ++count;
        nonzero += l != 0 || r != 0;
    }
};
static struct { int InterpolationMethod; bool SeparateEchoBuffer, MSU1; } Settings;
static void S9xMSU1Generate(int) {}
"""

HARNESS = r"""
#include <cstdio>
#include "dsp.cpp"

#ifdef __riscv
static void put(char c)
{
    *reinterpret_cast<volatile uint8_t *>(0x10000000) = c;
}
static void hex(unsigned value)
{
    for (int shift = 28; shift >= 0; shift -= 4)
        put("0123456789abcdef"[(value >> shift) & 15]);
    put(' ');
}
static unsigned instruction_counter()
{
    unsigned value;
    asm volatile("csrr %0, minstret" : "=r"(value) :: "memory");
    return value;
}
#endif

static uint8_t ram[65536];
static SPC_DSP dsp;
static unsigned random_word(unsigned &state)
{
    state ^= state << 13;
    state ^= state >> 17;
    return state ^= state << 5;
}
static void save(unsigned char **io, void *state, size_t size)
{
    memcpy(*io, state, size);
    *io += size;
}
static unsigned hash_bytes(const uint8_t *data, size_t size)
{
    unsigned hash = 2166136261u;
    while (size--)
        hash = (hash ^ *data++) * 16777619u;
    return hash;
}

int main()
{
    for (unsigned scene = 0; scene < 6; ++scene)
    for (int interpolation = 0; interpolation <= 4; ++interpolation)
    {
        unsigned rng = 0x77294ab3;
        const unsigned active = scene == 0 ? 0 : scene == 1 ? 3 : 0xff;
        for (auto &byte : ram)
            byte = random_word(rng);
        for (unsigned voice = 0; voice < 8; ++voice)
        {
            // Each voice has a directory entry and a four-block BRR loop.
            const unsigned base = 0x1000 + 0x100 * voice;
            for (unsigned offset = 0; offset <= 2; offset += 2)
            {
                ram[0x200 + 4 * voice + offset] = uint8_t(base);
                ram[0x201 + 4 * voice + offset] = uint8_t(base >> 8);
            }
            for (unsigned block = 0; block < 4; ++block)
                ram[base + 9 * block] = ((4 + voice) << 4) | (block << 2) | (block == 3 ? 3 : 0);
        }
        uint8_t regs[128] = {};
        for (unsigned voice = 0; voice < 8; ++voice)
        {
            const unsigned offset = voice * 16;
            regs[offset + 0] = 110 - voice * 9;
            regs[offset + 1] = 50 - voice * 18;
            regs[offset + 2] = voice * 23;
            regs[offset + 3] = 0x0b + voice;
            regs[offset + 4] = voice;
            regs[offset + 7] = 0x7f - voice * 7;
            regs[offset + 15] = voice ? 2 : 114;
        }
        regs[SPC_DSP::r_mvoll] = regs[SPC_DSP::r_mvolr] = 112;
        regs[SPC_DSP::r_evoll] = regs[SPC_DSP::r_evolr] = 77;
        regs[SPC_DSP::r_dir] = 2;
        regs[SPC_DSP::r_esa] = 0x80;
        regs[SPC_DSP::r_edl] = 3;
        regs[SPC_DSP::r_efb] = 25;
        regs[SPC_DSP::r_pmon] = 0xee;
        regs[SPC_DSP::r_eon] = 0x7f;
        regs[SPC_DSP::r_non] = scene == 3 ? 0x99 : scene == 4 ? 0xff : 0;
        regs[SPC_DSP::r_flg] = 29;
        Settings.InterpolationMethod = interpolation;
        Settings.SeparateEchoBuffer = scene == 2;
        Resampler output;
        dsp.init(ram);
        dsp.load(regs);
        for (unsigned reg = 0; reg < sizeof(regs); ++reg)
            dsp.write(reg, regs[reg]);
        dsp.set_output(&output);
        dsp.set_stereo_switch(0xffff);
        dsp.write(SPC_DSP::r_kon, active);
#ifdef __riscv
        const unsigned start = instruction_counter();
#endif
        for (unsigned i = 0; i < 36000; ++i)
        {
            if (i % 2200 == 0)
            {
                dsp.write(SPC_DSP::r_koff, active & random_word(rng));
                dsp.write(SPC_DSP::r_kon, active & random_word(rng));
                dsp.set_stereo_switch(random_word(rng) & 0xffff);
            }
            dsp.run(1 + random_word(rng) % 64);
        }
#ifdef __riscv
        const unsigned instructions = instruction_counter() - start;
        if (active && !output.nonzero)
            *reinterpret_cast<volatile unsigned *>(0x100000) = 0x13333;
#else
        if (active && !output.nonzero)
            return 1;
#endif
        uint8_t state[SPC_DSP::state_size] = {};
        auto *end = state;
        dsp.copy_state(&end, save);
        const unsigned echo_hash = hash_bytes(dsp.m.separate_echo_buffer, 65536);
#ifdef __riscv
        hex(scene); hex(interpolation); hex(output.count); hex(output.hash);
        hex(hash_bytes(ram, sizeof(ram))); hex(hash_bytes(state, end - state));
        hex(echo_hash); hex(instructions); put('\n');
#else
        std::printf("%u %d %u %08x %08x %08x %08x\n", scene, interpolation, output.count,
                    output.hash, hash_bytes(ram, sizeof(ram)), hash_bytes(state, end - state), echo_hash);
#endif
    }
#ifdef __riscv
    *reinterpret_cast<volatile unsigned *>(0x100000) = 0x5555;
#endif
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--qemu", help="Also measure guest instructions using an RV32 compiler and QEMU")
    args = parser.parse_args()
    component = Path(__file__).resolve().parents[1] / "retro-core/components/snes9x-full"
    upstream = component / "upstream/apu/bapu/dsp"
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder)
        dsp = path / "dsp.cpp"
        dsp.write_text((upstream / "SPC_DSP.cpp").read_text().replace('../../../snes9x.h', 'test_support.h'))
        (path / "test_support.h").write_text(SUPPORT)
        (path / "test.cpp").write_text(HARNESS)
        script = path / "patch.cmake"
        script.write_text(f'''cmake_minimum_required(VERSION 3.18)
include("{(component / "dsp_fast.cmake").as_posix()}")
file(READ "{(upstream / "SPC_DSP.h").as_posix()}" header)
rg_snes_prepare_dsp_header(header)
file(CONFIGURE OUTPUT "{(path / "SPC_DSP.h").as_posix()}" CONTENT "@header@" @ONLY)
file(READ "{dsp.as_posix()}" source)
rg_snes_prepare_dsp(source)
file(CONFIGURE OUTPUT "{dsp.as_posix()}" CONTENT "@source@" @ONLY)
''')
        command = [args.cxx] + (["c++"] if Path(args.cxx).stem == "zig" else [])
        flags = []
        if args.qemu:
            startup = path / "start.S"
            startup.write_text("""
.section .text.start,"ax"
.global _start
_start:
    la sp, stack_top
    call main
1:  j 1b
""")
            linker = path / "test.ld"
            linker.write_text("""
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
            flags = ["-nostartfiles", "-ffunction-sections", "-fdata-sections", "-msmall-data-limit=0",
                     "-Wl,--gc-sections", "-T", str(linker), str(startup)]
        outputs = []
        for optimized in (False, True):
            if optimized:
                subprocess.run([args.cmake, "-P", str(script)], check=True)
            exe = path / "test.exe"
            # Inspect the private echo RAM in both builds, including bytes
            # outside the range serialized by copy_state.
            subprocess.run(command + ["-std=c++17", "-O3", "-DHAVE_STDINT_H", "-fno-access-control",
                                      "-I", str(path), "-I", str(upstream), str(path / "test.cpp"),
                                      *flags, "-o", str(exe)], check=True)
            run = [args.qemu, "-machine", "virt", "-bios", "none", "-nographic", "-icount", "shift=0,sleep=off",
                   "-kernel", str(exe)] if args.qemu else [str(exe)]
            outputs.append(subprocess.check_output(run, text=True, timeout=120).splitlines())
        if args.qemu:
            cases = ["silent", "three voices", "eight voices (separate echo)", "mixed noise", "all noise", "eight voices"]
            for old, new in zip(*outputs):
                a, b = old.split(), new.split()
                assert len(a) == len(b) == 8
                assert a[:-1] == b[:-1], f"DSP output differs: {old} versus {new}"
                if int(a[1], 16) == 2:
                    before, after = int(a[-1], 16), int(b[-1], 16)
                    print(f"{cases[int(a[0], 16)]}: {before:,} -> {after:,} RV32 instructions")
            assert len(outputs[0]) == len(outputs[1]) == 30
            outputs = [[line.split()[:-1] for line in lines] for lines in outputs]
        assert outputs[0] == outputs[1], "DSP PCM, state, or echo RAM differs"
        print("PASS: DSP PCM, state and echo RAM match across 30 voice, noise and interpolation cases")


if __name__ == "__main__":
    main()
