"""Compare event timing in the upstream and optimized 65C816 WAI loops."""

import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


HARNESS = r"""
#include <cstdint>
#include <cstdio>

using uint8 = uint8_t;
using uint16 = uint16_t;
using int32 = int32_t;
using bool8 = bool;
enum { FALSE = 0, TRUE = 1, SCAN_KEYS_FLAG = 1, HALTED_FLAG = 2, IRQ_NONE = 0,
       IRQ_CLEAR_FLAG = 1, IRQ_SET_FLAG = 2, IRQ_TRIGGER_NMI = 4, IRQ = 4,
       MEMMAP_BLOCK_SIZE = 4096, MEMMAP_MASK = 4095, S9X_FATAL_ERROR = 1,
       ONE_CYCLE = 6, TWO_CYCLES = 12, ONE_DOT_CYCLE = 4 };
struct SOpcodes { void (*S9xOpcode)(); };
static SOpcodes S9xOpcodesSlow[256];
static struct {
    int32 Cycles, NextEvent, V_Counter, MemSpeed, Flags;
    uint8 *PCBase;
    bool NMIPending, WaitingForInterrupt, IRQLine, IRQExternal;
} CPU;
static struct { int32 NextIRQTimer, NMITriggerPos, V_Max, IRQFlagChanging; } Timings;
static struct { bool SA1, StopEmulation; } Settings;
static struct { unsigned PCw, PBPC, PL; } Registers;
static struct { SOpcodes *S9xOpcodes; uint8 S9xOpLengths[256]; unsigned ShiftedPB; } ICPU;
static uint8 OpenBus;
static uint8 memory[65536];
static unsigned event_number;
static unsigned sa1_steps;
static unsigned scenario;
static unsigned loop_iterations;

static void S9xDoHEventProcessing()
{
    std::printf(" h%d=%d", event_number, CPU.Cycles);
    CPU.NextEvent += 37;
    if (++event_number == 2 && (scenario & 1))
        Timings.IRQFlagChanging = IRQ_TRIGGER_NMI | IRQ_CLEAR_FLAG;
    if (event_number == 5)
        CPU.Flags |= SCAN_KEYS_FLAG;
}
static void S9xUpdateIRQPositions(bool)
{
    std::printf(" timer=%d", CPU.Cycles);
    Timings.NextIRQTimer += 55;
}
static void S9xOpcode_NMI() { std::printf(" nmi=%d:%u", CPU.Cycles, Registers.PCw); }
static void S9xOpcode_IRQ()
{
    std::printf(" irq=%d:%u", CPU.Cycles, Registers.PCw);
    CPU.IRQLine = CPU.IRQExternal = false;
}
static void S9xSA1MainLoop() { ++sa1_steps; }
static void S9xMovieUpdate() {}
static void S9xPackStatus() {}
static void S9xMessage(int, int, const char *) {}
static uint8 S9xGetByte(unsigned addr) { return memory[addr & 65535]; }
static uint8 *S9xGetBasePointer(unsigned) { return memory; }
static bool CheckFlag(unsigned flag) { return Registers.PL & flag; }
static void SetIRQ() { Registers.PL |= IRQ; }
static void ClearIRQ() { Registers.PL &= ~IRQ; }

#include "mainloop.inc"

static void wait_again()
{
    CPU.WaitingForInterrupt = true;
    --Registers.PCw;
    CPU.Cycles += ONE_CYCLE;
    while (CPU.Cycles >= CPU.NextEvent)
        S9xDoHEventProcessing();
}

int main()
{
    S9xOpcodesSlow[0].S9xOpcode = wait_again;
    ICPU.S9xOpcodes = S9xOpcodesSlow;
    for (scenario = 0; scenario < 32; ++scenario)
    {
        for (int phase = 0; phase < ONE_CYCLE; ++phase)
        {
            std::printf("%u:%d", scenario, phase);
            CPU = {phase, 31, int(scenario & 8), 8, 0, memory, bool(scenario & 2), true,
                   bool(scenario & 16), false};
            Timings = {36, 31, 8, IRQ_NONE};
            Settings = {bool(scenario & 4), false};
            Registers = {0x8000, 0, (scenario & 1) ? IRQ : 0u};
            event_number = sa1_steps = 0;
            S9xMainLoop();
            std::printf(" end=%d:%u:%d:%u\n", CPU.Cycles, Registers.PCw, CPU.WaitingForInterrupt, sa1_steps);
        }
    }
    std::printf("%u\n", loop_iterations);
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--cmake", default="cmake")
    args = parser.parse_args()
    port = Path(__file__).resolve().parents[1] / "retro-core/components/snes9x-full"
    source = (port / "upstream/cpuexec.cpp").read_text()
    source = source[source.index("void S9xMainLoop (void)\n{"):]
    source = source[:source.index("\nstatic inline void S9xReschedule (void)")]
    source = source.replace("\tfor (;;)\n\t{\n", "\tfor (;;)\n\t{\n\t\t++loop_iterations;\n", 1)

    with TemporaryDirectory() as directory:
        work = Path(directory)
        loop = work / "mainloop.inc"
        loop.write_text(source)
        fixture = work / "harness.cpp"
        fixture.write_text(HARNESS)
        patch = work / "prepare.cmake"
        patch.write_text(f'''
include("{(port / 'cpu_fast.cmake').as_posix()}")
file(READ "{loop.as_posix()}" source)
rg_snes_prepare_cpu(source)
file(WRITE "{loop.as_posix()}" "${{source}}")
''')
        command = [args.cxx] + (["c++"] if Path(args.cxx).stem == "zig" else [])
        exe = work / "wait.exe"
        outputs = []
        for optimized in (False, True):
            if optimized:
                subprocess.run([args.cmake, "-P", str(patch)], check=True)
            subprocess.run(command + ["-std=c++17", "-O2", str(fixture), "-o", str(exe)], check=True)
            outputs.append(subprocess.check_output([str(exe)], text=True, timeout=10).splitlines())
        counts = [int(output.pop()) for output in outputs]
        assert 0 < counts[1] < counts[0], counts
        assert len(outputs[0]) == len(outputs[1]) == 192
        for expected, actual in zip(*outputs):
            assert actual == expected, (expected, actual)
        print(f"PASS 192 WAI traces, including IRQ/NMI, horizontal events and SA-1 steps "
              f"({counts[0]:,} -> {counts[1]:,} main loop iterations)")


if __name__ == "__main__":
    main()
