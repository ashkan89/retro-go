"""Shared freestanding RV32 harness, using QEMU's instruction counter."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]

START = """
.section .text.start,"ax"
.global _start
_start:
    la sp, stack_top
    call test_main
1:  j 1b
"""

LINKER = """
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
"""

def options():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="riscv32-esp-elf-gcc")
    parser.add_argument("--qemu", default="qemu-system-riscv32")
    parser.add_argument("--root", type=Path, default=ROOT)
    return parser


def run(args, include, harness, opt, *extra):
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "start.S").write_text(START)
        (work / "test.ld").write_text(LINKER)
        (work / "test.c").write_text(harness)
        elf = work / "test.elf"
        subprocess.run([args.cc, "-O" + opt, "-march=rv32imafc_zicsr_zifencei", "-mabi=ilp32f",
                        "-nostdlib", "-msmall-data-limit=0", "-ffunction-sections", "-fdata-sections",
                        "-Wl,--gc-sections", "-I", include, "-T", work / "test.ld",
                        work / "start.S", work / "test.c", *extra, "-o", elf], check=True)
        result = subprocess.check_output([args.qemu, "-machine", "virt", "-bios", "none", "-nographic",
                                          "-icount", "shift=0,sleep=off", "-kernel", elf], timeout=30)
    return [int(value, 16) for value in result.split()]
