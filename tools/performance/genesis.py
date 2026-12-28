"""Compare the production YM2612/PSG downsampler across uneven checkpoints."""
import json

import rv32

STUBS = r"""
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rg_perf.h"
#define RG_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define RG_MIN(a,b) ((a)<(b)?(a):(b))
#define RG_MAX(a,b) ((a)>(b)?(a):(b))
#define AUDIO_FREQ_DIVISOR 1009
typedef struct { int16_t left, right; } rg_audio_frame_t;
static int16_t gwenesis_ym2612_buffer[1200], gwenesis_sn76489_buffer[1200];
static unsigned hash, samples;
static void ym2612_run(int target) { (void)target; }
static void gwenesis_SN76489_run(int target) { (void)target; }
static void rg_audio_submit(const rg_audio_frame_t *pcm, size_t count) {
    for (unsigned i = 0; i < count; ++i) {
        hash = (hash ^ (uint16_t)pcm[i].left) * 16777619u;
        hash = (hash ^ (uint16_t)pcm[i].right) * 16777619u;
    }
    samples += count;
}
"""

HARNESS = r"""
static unsigned instructions(void) {
    unsigned n;
    asm volatile("csrr %0, minstret" : "=r"(n) :: "memory");
    return n;
}
static void print(unsigned n) {
    volatile uint8_t *uart = (volatile uint8_t *)0x10000000;
    for (int shift = 28; shift >= 0; shift -= 4)
        *uart = "0123456789abcdef"[(n >> shift) & 15];
    *uart = '\n';
}
void test_main(void) {
    unsigned seed = 41;
    for (unsigned i = 0; i < 1200; ++i) {
        seed = seed * 1664525u + 1013904223u;
        gwenesis_ym2612_buffer[i] = seed >> 16;
        seed = seed * 1664525u + 1013904223u;
        gwenesis_sn76489_buffer[i] = seed >> 16;
    }
    for (unsigned mode = 0; mode < 4; ++mode) {
        yfm_enabled = mode & 1;
        sn76489_enabled = mode & 2;
        unsigned total = 0, inputs = 0;
        hash = 2166136261u;
        samples = 0;
        for (int frame = 0; frame < 32; ++frame) {
            audio_flushed = 0;
            const int end = frame & 1 ? 1061 : 889;
            const int step = frame & 2 ? 267 : 563;
            for (int i = 0; i < end; i += step) {
                int target = RG_MIN(i + step, end) * AUDIO_FREQ_DIVISOR;
                unsigned start = instructions();
                flush_audio(target);
                total += instructions() - start;
                flush_audio(target);
            }
            inputs += end;
        }
        if (samples != inputs / 2) *(volatile unsigned *)0x100000 = 0x13333;
        print(total);
        print(hash);
    }
    *(volatile unsigned *)0x100000 = 0x5555;
}
"""


def main():
    args = rv32.options().parse_args()
    source = (args.root / "gwenesis/main/main.c").read_text()
    mixer = source[source.index("static bool yfm_enabled"):source.index("static rg_surface_t")]
    values = rv32.run(args, rv32.ROOT / "components/retro-go", STUBS + mixer + HARNESS, "2")
    if len(values) != 8:
        raise ValueError("Incomplete Genesis audio result")
    for i, variant in enumerate(("silent", "fm", "psg", "both")):
        count, digest = values[2 * i:2 * i + 2]
        print(json.dumps({"source": "qemu-rv32", "kernel": "genesis_" + variant,
                          "instructions": count, "pcm_hash": f"{digest:08x}"}))


if __name__ == "__main__":
    main()
