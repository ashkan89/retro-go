"""Run the PCE PSG at fixed sample counts and verify PCM and channel state."""
import json

import rv32

HARNESS = r"""
#include "psg.c"
PCE_t PCE;
void *memset(void *dest, int value, size_t count) {
    volatile uint8_t *p = dest;
    while (count--) *p++ = value;
    return dest;
}
static int16_t samples[256];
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
static unsigned hash(unsigned value, const void *data, size_t size) {
    const uint8_t *p = data;
    while (size--) value = (value ^ *p++) * 16777619u;
    return value;
}
void test_main(void) {
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        memset(&PCE.PSG, 0, sizeof(PCE.PSG));
        psg_init(32000, true);
        PCE.PSG.volume = 0xed;
        for (unsigned i = 0; i < 6; ++i) {
            psg_chan_t *chan = &PCE.PSG.chan[i];
            chan->balance = 0xef;
            chan->control = (scenario || i == 0) ? PSG_CHAN_ENABLE | 31 : 0;
            chan->freq_lsb = 31 + 17 * i;
            chan->freq_msb = i;
            chan->noise_ctrl = scenario == 2 ? PSG_NOISE_ENABLE | 31 : 0;
            chan->wave_index = i;
            for (unsigned j = 0; j < 32; ++j) chan->wave_data[j] = (j * 17 + i) & 31;
            if (scenario == 3 && i < 3) {
                chan->dda_count = 180;
                chan->dda_index = 12;
                for (unsigned j = 0; j < 256; ++j) chan->dda_data[j] = j & 31;
            }
        }
        unsigned total = 0, digest = 2166136261u;
        for (unsigned i = 0; i < 128; ++i) {
            unsigned count = 87 + (i % 5);
            unsigned start = instructions();
            psg_update(samples, count, 0x3f);
            total += instructions() - start;
            digest = hash(digest, samples, count * 2 * sizeof(*samples));
        }
        print(total);
        print(hash(digest, &PCE.PSG, sizeof(PCE.PSG)));
    }
    *(volatile unsigned *)0x100000 = 0x5555;
}
"""


def main():
    parser = rv32.options()
    args = parser.parse_args()
    core = args.root / "retro-core/components/pce-go"
    values = rv32.run(args, core, HARNESS, "3", "-lgcc")
    if len(values) != 8:
        raise ValueError("Incomplete PSG result")
    for i, variant in enumerate(("one_wave", "six_waves", "noise", "dda")):
        count, digest = values[2 * i:2 * i + 2]
        print(json.dumps({"source": "qemu-rv32", "kernel": "pce_" + variant,
                          "instructions": count, "state_hash": f"{digest:08x}"}))


if __name__ == "__main__":
    main()
