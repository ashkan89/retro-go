"""Compare scalar and production kernels on QEMU virt with identical input."""
import json

import rv32

HARNESS = r"""
#include <stdint.h>
#include <stdbool.h>
#include "rg_pixels.h"

typedef struct { uint16_t *data; } rg_surface_t;
static struct { uint8_t mem[65536], ula_outport; } z80_proc;
static unsigned frame;
static uint16_t palette[256];
static uint16_t before[320 * 240 + 4], after[320 * 240 + 4];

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

__attribute__((noinline)) static void scalar(uint16_t *out, const uint8_t *src, unsigned length)
{
    for (unsigned i = 0; i < length; ++i)
        out[i] = palette[src[i]];
}

__attribute__((noinline)) static void packed(uint16_t *out, const uint8_t *src, unsigned length)
{
    rg_expand_rgb565(out, src, length, palette);
}

static void reference(rg_surface_t *surface)
{
    uint16_t *dest = surface->data;
    uint16_t border = palette[z80_proc.ula_outport & 7];
    for (int i = 0; i < 320 * 240; i++) dest[i] = border;
    for (int y = 0; y < 192; y++) {
        int address = 0x4000 | ((y & 0xC0) << 5) | ((y & 7) << 8) | ((y & 0x38) << 2);
        for (int x = 0; x < 32; x++) {
            uint8_t attr = z80_proc.mem[0x5800 + (y / 8) * 32 + x];
            int bright = (attr & 0x40) >> 3;
            int ink = (attr & 7) | bright, paper = ((attr >> 3) & 7) | bright;
            if ((attr & 0x80) && ((frame / 16) & 1)) { int swap = ink; ink = paper; paper = swap; }
            uint8_t pixels = z80_proc.mem[address + x];
            for (int bit = 0; bit < 8; bit++)
                dest[(y + 24) * 320 + 32 + x * 8 + bit] = palette[(pixels & (0x80 >> bit)) ? ink : paper];
        }
    }
}

@SPECTRUM@

void test_main(void)
{
    unsigned seed = 41;
    for (unsigned i = 0; i < sizeof(z80_proc.mem); ++i) {
        seed = seed * 1664525u + 1013904223u;
        z80_proc.mem[i] = seed >> 24;
    }
    for (unsigned i = 0; i < 256; ++i)
        palette[i] = i * 251u + 0x79ab;
    for (unsigned align = 0; align < 2; ++align) {
        for (unsigned n = 0; n <= 513; ++n) {
            before[align + n] = after[align + n] = 0xabcd;
            scalar(before + align, z80_proc.mem + 1, n);
            packed(after + align, z80_proc.mem + 1, n);
            for (unsigned i = 0; i <= n; ++i)
                check(before[align + i] == after[align + i]);
            check(after[align + n] == 0xabcd);
        }
        unsigned start = instructions();
        scalar(before + align, z80_proc.mem, 65536);
        unsigned old = instructions() - start;
        start = instructions();
        packed(after + align, z80_proc.mem, 65536);
        unsigned updated = instructions() - start;
        for (unsigned i = 0; i < 65536; ++i)
            check(before[align + i] == after[align + i]);
        print(old);
        print(updated);
    }
    rg_surface_t a = {before}, b = {after};
    for (frame = 0; frame <= 16; frame += 16) {
        z80_proc.ula_outport = frame ? 7 : 3;
        unsigned start = instructions();
        reference(&a);
        unsigned old = instructions() - start;
        start = instructions();
        render(&b);
        unsigned updated = instructions() - start;
        for (unsigned i = 0; i < 320 * 240; ++i)
            check(before[i] == after[i]);
        print(old);
        print(updated);
    }
    *(volatile unsigned *)0x100000 = 0x5555;
}
"""


def main():
    parser = rv32.options()
    parser.add_argument("--opt", choices=["s", "2", "3"], default="2")
    args = parser.parse_args()
    spectrum = (args.root / "retro-legacy/main/spectrum.c").read_text()
    render = spectrum[spectrum.index("static void render("):spectrum.index("static bool read_snapshot(")]
    counts = rv32.run(args, args.root / "components/retro-go", HARNESS.replace("@SPECTRUM@", render), args.opt)
    names = ("palette_aligned", "palette_offset", "spectrum_normal", "spectrum_flash")
    if len(counts) != 2 * len(names):
        raise ValueError("Incomplete RV32 result")
    for i, name in enumerate(names):
        old, new = counts[2 * i:2 * i + 2]
        print(json.dumps({"source": "qemu-rv32", "kernel": name, "opt": args.opt,
                          "reference_instructions": old, "instructions": new, "pixels_equal": True}))


if __name__ == "__main__":
    main()
