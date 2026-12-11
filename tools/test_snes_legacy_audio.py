"""Compare legacy SNES scanline audio batches with the original scheduler."""

import argparse
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    port = (root / "retro-core/main/main_snes.c").read_text()
    batch_start = port.index("void S9xAudioTick(int v_counter, int v_counter_max)")
    batch = port[batch_start:port.index("\n#endif\n\nstatic void options_handler", batch_start)]
    harness = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define AUDIO_SAMPLE_RATE 32000
#define AUDIO_LOW_PASS_RANGE 60
static struct { unsigned ROMFramesPerSecond; } Memory;
static bool apu_enabled = true, lowpass_filter;
static int16_t audioBuffer[640 * 2];
static int samples_mixed, samples_submitted;
static void S9xMixSamples(void *out, int count) { samples_mixed += count / 2; }
static void S9xMixSamplesLowPass(void *out, int count, int range) { S9xMixSamples(out, count); }
static void rg_audio_submit(void *out, int count) { samples_submitted += count; }
""" + batch + r"""

int main(void)
{
    for (unsigned rate = 50; rate <= 60; rate += 10)
    {
        unsigned remainder = 0, total = 0;
        const unsigned lines = rate == 50 ? 312 : 262;
        Memory.ROMFramesPerSecond = rate;
        for (unsigned frame = 0; frame < rate * 5; ++frame)
        {
            lowpass_filter = frame & 1;
            remainder += AUDIO_SAMPLE_RATE;
            const unsigned frame_samples = remainder / rate;
            remainder %= rate;
            unsigned done = 0;
            for (unsigned l = 1; l <= lines; ++l)
            {
                const unsigned target = frame_samples * l / lines;
                const unsigned pending = target - done;
                const unsigned expected = (pending >= frame_samples / 4 || l == lines) ? pending : 0;
                samples_mixed = samples_submitted = 0;
                S9xAudioTick(l % lines, lines);
                assert(samples_mixed == expected && samples_submitted == expected);
                done += expected;
            }
            total += done;
        }
        assert(total == 5 * AUDIO_SAMPLE_RATE);
    }
    puts("PASS: exact audio batches at every PAL and NTSC scanline");
}
"""
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "audio.c"
        exe = source.with_suffix(".exe")
        source.write_text(harness)
        cc = [args.cc] + (["cc"] if Path(args.cc).stem == "zig" else [])
        subprocess.run(cc + ["-std=c99", "-O2", str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
