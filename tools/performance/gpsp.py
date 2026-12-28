"""Verify gpSP's RV32 encoder and execute its generated blocks on QEMU virt."""
import json

import rv32

HARNESS = r"""
#include "rv32_codegen.h"
static uint8_t bytes[65536] __attribute__((aligned(64)));

static void check(bool valid)
{
    if (!valid)
        *(volatile unsigned *)0x100000 = 0x13333;
}

static unsigned instructions(void)
{
    unsigned n;
    asm volatile("csrr %0, minstret" : "=r"(n) :: "memory");
    return n;
}

static void print(unsigned n)
{
    volatile uint8_t *uart = (volatile uint8_t *)0x10000000;
    for (int shift = 28; shift >= 0; shift -= 4)
        *uart = "0123456789abcdef"[(n >> shift) & 15];
    *uart = '\n';
}

static unsigned run(bool compressed, bool fixed, unsigned offset)
{
    gpsp_rv32_code code;
    gpsp_rv32_code_init(&code, bytes + offset, sizeof(bytes) - offset);
    code.compress = compressed;
    if (fixed)
        check(gpsp_rv32_fixed_begin(&code));
    const unsigned start = instructions();
    for (unsigned i = 0; i < 2048; ++i) {
        check(gpsp_rv32_addi(&code, 10, 10, 1));
        check(gpsp_rv32_xor(&code, 10, 10, 11));
        check(gpsp_rv32_add(&code, 10, 10, 12));
        check(gpsp_rv32_andi(&code, 10, 10, 511));
    }
    check(gpsp_rv32_jalr(&code, 0, 1, 0));
    unsigned count = instructions() - start;
    asm volatile("fence.i" ::: "memory");
    unsigned expected = 77;
    for (unsigned i = 0; i < 2048; ++i)
        expected = (((expected + 1) ^ 43) + 99) & 511;
    typedef unsigned (*block_t)(unsigned, unsigned, unsigned);
    check(((block_t)(bytes + offset))(77, 43, 99) == expected);
    print(count);
    print(code.ptr - code.start);
    unsigned hash = 2166136261u;
    for (const uint8_t *p = code.start; p < code.ptr; ++p)
        hash = (hash ^ *p) * 16777619u;
    print(hash);
    return count;
}

void test_main(void)
{
    run(false, false, 0);
    run(true, false, 0);
    run(true, true, 0);
    run(true, false, 2);
    *(volatile unsigned *)0x100000 = 0x5555;
}
"""


def main():
    parser = rv32.options()
    args = parser.parse_args()
    core = args.root / "gbsp/components/gpsp/core/riscv"
    values = rv32.run(args, core, HARNESS, "2", "-DGPSP_RV32_USE_RVC=1", core / "rv32_codegen.c")
    if len(values) != 12:
        raise ValueError("Incomplete gpSP encoder result")
    for i, variant in enumerate(("rv32", "rvc", "fixed", "rvc_offset")):
        count, size, digest = values[3 * i:3 * i + 3]
        print(json.dumps({"source": "qemu-rv32", "kernel": "gpsp_" + variant,
                          "instructions": count, "size": size, "code_hash": f"{digest:08x}"}))


if __name__ == "__main__":
    main()
