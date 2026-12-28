"""Check all LR35902 CB opcodes and mapped bus accesses on RV32 QEMU."""
import json

import rv32

HARNESS = r"""
#include "cpu.c"

gb_t GB;
static uint8_t ram[65536];
static unsigned reads, writes;
byte gb_hw_read(unsigned a) { ++reads; return ram[(uint16_t)a]; }
void gb_hw_write(unsigned a, byte b) { ++writes; ram[(uint16_t)a] = b; }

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

__attribute__((noinline)) static unsigned run(unsigned mask, unsigned value)
{
    AF = (value << 8) | mask;
    BC = 0x1234;
    DE = 0x5678;
    HL = 0x2345;
    ram[HL] = value;
    PC = 0;
    return exec_cb();
}

void test_main(void)
{
    for (int i = 0; i < 16; ++i)
        GB.rmap[i] = GB.wmap[i] = ram;
    unsigned hash = 2166136261u;
    for (unsigned mapped = 0; mapped < 2; ++mapped) {
        GB.rmap[2] = GB.wmap[2] = mapped ? ram : NULL;
        unsigned start = instructions();
        for (unsigned op = 0; op < 256; ++op) {
            ram[0] = op;
            for (unsigned value = 0; value < 256; ++value) {
                unsigned cost = run((value & 1) << 4, value);
                bool memory = (op & 7) == 6;
                bool test = (op >> 6) == 1;
                check(cost == 2 + memory * (test ? 1 : 2));
                hash = (hash ^ AF ^ (BC << 16)) * 16777619u;
                hash = (hash ^ DE ^ (HL << 16)) * 16777619u;
                hash = (hash ^ ram[0x2345]) * 16777619u;
            }
        }
        print(instructions() - start);
        print(hash);
    }
    check(reads == 32 * 256 && writes == 24 * 256);
#ifndef CB_ONLY
    for (unsigned addr = 0; addr <= 65535; ++addr) {
        writew(addr, addr ^ 0xdead);
        check(readw(addr) == (addr ^ 0xdead));
        check(ram[addr] == (uint8_t)(addr ^ 0xdead));
        check(ram[(uint16_t)(addr + 1)] == (uint8_t)((addr ^ 0xdead) >> 8));
    }
#endif
    *(volatile unsigned *)0x100000 = 0x5555;
}
"""


def main():
    parser = rv32.options()
    parser.add_argument("--cb-only", action="store_true", help="Compare CB opcodes on the old bus implementation")
    args = parser.parse_args()
    core = args.root / "retro-core/components/gnuboy"
    values = rv32.run(args, core, HARNESS, "3", *(["-DCB_ONLY"] if args.cb_only else []))
    if len(values) != 4:
        raise ValueError("Incomplete Gnuboy result")
    for i, variant in enumerate(("slow", "mapped")):
        count, digest = values[2 * i:2 * i + 2]
        print(json.dumps({"source": "qemu-rv32", "kernel": "gnuboy_cb_" + variant,
                          "instructions": count, "state_hash": f"{digest:08x}"}))


if __name__ == "__main__":
    main()
