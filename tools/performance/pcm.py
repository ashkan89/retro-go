"""Measure the production I2S ring gain and ramp path with wrapping batches."""
import json

import rv32

STUBS = r"""
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define RG_AUDIO_I2S_DMA_REFILL 1
#define CONFIG_IDF_TARGET_ESP32P4 1
#define RG_AUDIO_VOLUME_RAMP_MS 5
#define RG_AUDIO_QUEUE_LENGTH 2048
#define DEVICE_IS_EXTERNAL(x) true
#define RG_MIN(a,b) ((a)<(b)?(a):(b))
#define RG_MAX(a,b) ((a)>(b)?(a):(b))
typedef struct { int16_t left, right; } rg_audio_frame_t;
#include "i2s_dma_stream.h"
static struct {
    bool muted;
    int volume, device, sample_rate, ramp_target, ramp_remaining, ramp_step, ramp_gain;
    i2s_dma_stream_t stream;
} state;
static rg_audio_frame_t pcm[533], ring[RG_AUDIO_QUEUE_LENGTH];
static bool write_dma(const rg_audio_frame_t *frames, size_t count) {
    return stream_enqueue(&state.stream, frames, count) == count;
}
void *memcpy(void *dest, const void *src, size_t n) {
    volatile uint8_t *p = dest;
    const uint8_t *s = src;
    while (n--) *p++ = *s++;
    return dest;
}
void *memset(void *dest, int value, size_t n) {
    volatile uint8_t *p = dest;
    while (n--) *p++ = value;
    return dest;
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
    state.stream.frames = ring;
    state.sample_rate = 32000;
    for (unsigned i = 0; i < 533; ++i) {
        pcm[i].left = i * 143 - 32768;
        pcm[i].right = 32767 - i * 481;
    }
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        state.volume = scenario == 0 ? 50 : scenario == 1 ? 83 : scenario == 2 ? 0 : 37;
        state.ramp_target = state.ramp_gain = state.volume * 256;
        state.ramp_remaining = 0;
        state.stream.write = state.stream.read = 2016;
        unsigned total = 0, hash = 2166136261u;
        for (unsigned batch = 0; batch < 24; ++batch) {
            if (scenario == 3) state.volume = (batch & 1) ? 37 : 68;
            unsigned start = instructions();
            if (!write_frames(pcm, 533)) *(volatile unsigned *)0x100000 = 0x13333;
            total += instructions() - start;
            for (unsigned i = 0; i < 533; ++i) {
                rg_audio_frame_t out = ring[(state.stream.read + i) & 2047];
                hash = (hash ^ (uint16_t)out.left) * 16777619u;
                hash = (hash ^ (uint16_t)out.right) * 16777619u;
            }
            state.stream.read = state.stream.write;
        }
        print(total);
        print(hash);
    }
    *(volatile unsigned *)0x100000 = 0x5555;
}
"""


def main():
    parser = rv32.options()
    args = parser.parse_args()
    driver = args.root / "components/retro-go/drivers/audio"
    source = (driver / "i2s.c").read_text()
    start = source.index("static bool write_frames(const rg_audio_frame_t *frames, size_t count)\n{")
    end = source.index("static bool driver_submit(", start)
    values = rv32.run(args, driver, STUBS + source[start:end] + HARNESS, "2")
    if len(values) != 8:
        raise ValueError("Incomplete I2S result")
    for i, variant in enumerate(("half", "gain", "mute", "ramp")):
        count, digest = values[2 * i:2 * i + 2]
        print(json.dumps({"source": "qemu-rv32", "kernel": "pcm_" + variant,
                          "instructions": count, "pcm_hash": f"{digest:08x}"}))


if __name__ == "__main__":
    main()
