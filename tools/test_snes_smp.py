"""Compare the upstream SPC700 interpreter and the P4 clock batching port."""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile


HARNESS = r"""
#include <cstdint>
#include <cstdio>
#include <cstring>

using uint8 = uint8_t;
using uint16 = uint16_t;
using uint64 = uint64_t;
using int8 = int8_t;
using int16 = int16_t;
using int32 = int32_t;
#define alwaysinline inline __attribute__((always_inline))
#define debugvirtual

namespace SNES {
struct Processor { unsigned frequency; int32 clock; };
#include "smp.hpp"

struct {
    unsigned clock = 0;
    uint64 timeline = 0;
    unsigned total = 0;
    uint8 read(uint8 address) {
        sync(address, 0x100);
        return uint8(timeline);
    }
    void write(uint8 address, uint8 value) { sync(address, value); }
    void sync(unsigned address, unsigned value) {
        total += clock;
        timeline = (timeline ^ total ^ (address << 16) ^ (value << 24)) * UINT64_C(1099511628211);
        clock = 0;
    }
} dsp;
struct {
    uint8 regs[4] = {};
    uint8 port_read(unsigned port) { return regs[port & 3]; }
    void port_write(unsigned port, uint8 v) { regs[port & 3] = v; }
} cpu;
}

#include "test_smp.cpp"

using namespace SNES;
static uint64 hash = UINT64_C(14695981039346656037);
static void mix(uint64 value) { hash = (hash ^ value) * UINT64_C(1099511628211); }

template<class Timer>
static void timer_state(const Timer &timer)
{
    mix(timer.enable);
    mix(timer.target);
    mix(timer.stage1_ticks);
    mix(timer.stage2_ticks);
    mix(timer.stage3_ticks);
}

int main()
{
#ifdef RV32_BENCH
    static uint8 ram[64 * 1024];
    smp.apuram = ram;
    unsigned before;
    asm volatile("csrr %0, minstret" : "=r"(before) :: "memory");
#endif
    uint32_t random = 0x92c2cb17;
    const auto next = [&]() {
        random ^= random << 13;
        random ^= random >> 17;
        return random ^= random << 5;
    };
    // Write timer targets and enable the timers, then touch every counter,
    // both CPU/DSP ports and several instructions with batched internal clocks.
    static const uint8 program[] = {
        0x8f,0,0xfa, 0x8f,7,0xfb, 0x8f,3,0xfc, 0x8f,7,0xf1,
        0xe4,0xfd, 0xc4,0xf4, 0xe4,0xfe, 0xc4,0xf3, 0xe4,0xff, 0xc4,0x10,
        0xcf, 0x9e, 0xe4,0xf3, 0x2f,0xee
    };
    unsigned elapsed = 0;
    for (unsigned run = 0; run < 64; ++run)
    {
        smp.power();
        if (run & 1)
            for (unsigned i = 0; i < 65536; ++i)
                smp.apuram[i] = next();
        else
            std::memcpy(smp.apuram + 0x200, program, sizeof(program));
        smp.regs.pc = 0x200;
        smp.status.iplrom_enable = false;

        for (unsigned step = 0; step < 1024; ++step)
        {
            if ((step & 63) == 0)
            {
                // A valid restored phase, including stage two beyond the
                // current target after a timer-target write.
                smp.timer0.stage1_ticks = next() & 127;
                smp.timer1.stage1_ticks = next() & 127;
                smp.timer2.stage1_ticks = next() & 15;
                smp.timer0.stage2_ticks = next();
                smp.timer1.stage2_ticks = next();
                smp.timer2.stage2_ticks = next();
                smp.timer0.enable = smp.timer1.enable = smp.timer2.enable = true;
                smp.timer0.target = next();
                smp.timer1.target = next() & 1;
                smp.timer2.target = next() & 7;
            }
            const unsigned clocks = step % 32 ? (next() & 63) : (next() & 4095);
            smp.clock -= clocks;
            smp.enter();
            elapsed += clocks;
            timer_state(smp.timer0);
            timer_state(smp.timer1);
            timer_state(smp.timer2);
            mix(smp.regs.ya); mix(smp.regs.pc); mix(smp.regs.x);
            mix(smp.regs.sp); mix(unsigned(smp.regs.p)); mix(smp.clock);
            mix(smp.opcode_number); mix(smp.opcode_cycle);
            mix(dsp.clock); mix(dsp.total); mix(dsp.timeline);
            if ((step & 15) == 0)
                dsp.sync(0x100, 0);
            for (uint8 value : cpu.regs)
                mix(value);
        }
        for (unsigned i = 0; i < 65536; ++i)
            mix(smp.apuram[i]);
    }
#ifdef RV32_BENCH
    unsigned after;
    asm volatile("csrr %0, minstret" : "=r"(after) :: "memory");
    const auto output = [](uint32_t value) {
        auto uart = reinterpret_cast<volatile uint8_t *>(0x10000000);
        for (int shift = 28; shift >= 0; shift -= 4)
            *uart = "0123456789abcdef"[(value >> shift) & 15];
        *uart = '\n';
    };
    output(hash >> 32);
    output(hash);
    output(elapsed);
    output(after - before);
    *reinterpret_cast<volatile unsigned *>(0x100000) = 0x5555;
#else
    // Stop every split instruction at each possible clock boundary, then
    // resume. Include DSP, CPU-port and timer-counter accesses. Keep this
    // exhaustive check outside the fixed-size RV32 benchmark.
    static const uint8 opcodes[] = { SPLIT_OPCODES };
    unsigned splits = 0;
    for (uint8 opcode : opcodes)
    for (unsigned addr = 0xf0; addr <= 0xff; ++addr)
    for (unsigned first = 1; first <= 8; ++first)
    {
        smp.power();
        smp.regs.pc = 0x200;
        smp.apuram[0x200] = opcode;
        smp.apuram[0x201] = addr;
        smp.regs.ya = 0x5731;
        smp.timer0.stage3_ticks = 13;
        for (unsigned part = 0; part < 2; ++part)
        {
            smp.clock -= part ? 10 - first : first;
            smp.enter();
            mix(smp.clock); mix(smp.opcode_number); mix(smp.opcode_cycle);
            mix(smp.regs.pc); mix(smp.regs.ya); mix(smp.regs.x); mix(unsigned(smp.regs.p));
            mix(smp.dp); mix(smp.sp); mix(smp.rd); mix(smp.bit);
            mix(dsp.clock); mix(dsp.timeline); mix(smp.apuram[addr]);
            timer_state(smp.timer0); timer_state(smp.timer1); timer_state(smp.timer2);
        }
        ++splits;
    }
    std::printf("%016llx after %u input clocks and %u deadline cases\n",
                (unsigned long long)hash, elapsed, splits);
#endif
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--qemu", help="Run the comparison on a bare-metal RV32 virt machine")
    args = parser.parse_args()
    port = Path(__file__).resolve().parents[1] / "retro-core/components/snes9x-full"
    upstream = port / "upstream/apu/bapu/smp"
    assert (upstream / "smp.cpp").is_file(), "Initialize the Snes9x submodule"
    with tempfile.TemporaryDirectory() as directory:
        temp = Path(directory)
        original = (upstream / "smp.cpp").read_text().replace('#include "../snes/snes.hpp"', '')
        (temp / "smp.cpp").write_text(original)
        opcodes = []
        for kind in ("mov", "read"):
            code = (upstream / "core" / f"oppseudo_{kind}.cpp").read_text()
            opcodes += re.findall(r"case (0x[\da-f]+): \{\s*switch\(\+\+opcode_cycle\)", code)
        assert len(set(opcodes)) == len(opcodes) == 37
        (temp / "fixture.cpp").write_text(HARNESS.replace("SPLIT_OPCODES", ", ".join(opcodes)))
        cmake = temp / "prepare.cmake"
        cmake.write_text(f"""
include("{(port / 'smp_clock.cmake').as_posix()}")
file(READ "{(temp / 'smp.cpp').as_posix()}" smp_source)
file(READ "{(upstream / 'core.cpp').as_posix()}" smp_core)
rg_snes_batch_smp(smp_source smp_core "{upstream.as_posix()}")
file(WRITE "{(temp / 'batched.cpp').as_posix()}" "${{smp_source}}")
file(WRITE "{(temp / 'rg_smp_core.inc').as_posix()}" "${{smp_core}}")
""")
        subprocess.run([args.cmake, "-P", str(cmake)], check=True)

        flags = []
        if args.qemu:
            startup = temp / "start.S"
            startup.write_text('''
.section .text.start,"ax"
.global _start
_start:
    la sp, stack_top
    call main
1:  j 1b
''')
            linker = temp / "test.ld"
            linker.write_text('''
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
''')
            flags = ["-DRV32_BENCH", "-nostartfiles", "-ffunction-sections", "-fdata-sections",
                     "-msmall-data-limit=0", "-Wl,--gc-sections", "-T", str(linker), str(startup)]
            # Avoid the C runtime heap in the freestanding comparison.
            for source in ("smp.cpp", "batched.cpp"):
                path = temp / source
                path.write_text(path.read_text().replace("apuram = new uint8[64 * 1024];",
                    "").replace("delete[] apuram;", ""))

        results = []
        counts = []
        for source in ("smp.cpp", "batched.cpp"):
            (temp / "test_smp.cpp").write_bytes((temp / source).read_bytes())
            exe = temp / (Path(source).stem + ".exe")
            command = [args.cxx] + (["c++"] if Path(args.cxx).stem == "zig" else [])
            subprocess.run(command + ["-std=c++17", "-O2", "-I", str(upstream), "-I", str(port),
                                      str(temp / "fixture.cpp"), *flags, "-o", str(exe)], check=True)
            run = [args.qemu, "-machine", "virt", "-bios", "none", "-nographic", "-icount", "shift=0,sleep=off",
                   "-kernel", str(exe)] if args.qemu else [str(exe)]
            output = subprocess.check_output(run, text=True, timeout=120).strip()
            if args.qemu:
                high, low, elapsed, count = output.splitlines()
                output = f"{high}{low} after {int(elapsed, 16)} input clocks"
                counts.append(int(count, 16))
            results.append(output)
        assert len(set(results)) == 1, results
        if counts:
            print("RV32 instructions, upstream / batched: " + " / ".join(f"{n:,}" for n in counts))
        print(f"PASS SPC700 registers, RAM, timers, CPU ports and DSP access timing match upstream ({results[0]})")


if __name__ == "__main__":
    main()
