"""Verify replay, fractional clocks, histograms and comparison rules on the host."""
import argparse
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

import bench
import firmware

ROOT = Path(__file__).resolve().parents[2]
HARNESS = r"""
#include <assert.h>
#include <stdlib.h>
#include "rg_frame_clock.h"
#include "rg_perf_stats.h"
#include "rg_replay.h"

static void check_clock(double rate)
{
    rg_frame_clock_t clock;
    rg_frame_clock_init(&clock, rate);
    int64_t now = 86400000000LL;
    clock.deadline = now;
    for (unsigned i = 0; i < 1000000; ++i) {
        int64_t wait = rg_frame_clock_advance(&clock, now);
        assert(wait > 0);
        now += wait + (i % 7) * 100;
    }
    double drift = clock.deadline - (86400000000LL + 1000000.0 * 1000000.0 / rate);
    assert(drift > -1.01 && drift < 0.01);
    now += 300000;
    int64_t resumed = rg_frame_clock_advance(&clock, now);
    assert(resumed == clock.whole || resumed == clock.whole + 1);
}

static bool load(rg_replay_t *replay, const char *text)
{
    FILE *file = tmpfile();
    assert(file);
    fputs(text, file);
    rewind(file);
    bool valid = rg_replay_load(replay, file);
    fclose(file);
    return valid;
}

int main(void)
{
    check_clock(60.098814);
    check_clock(50.006978);
    check_clock(4194304.0 / 70224);
    check_clock(16777216.0 / 280896);
    check_clock(50.0);
    check_clock(35.0);
    check_clock(120.0);
    rg_frame_clock_t variable;
    rg_frame_clock_init(&variable, 60);
    variable.deadline = 100000;
    for (unsigned i = 0; i < 6000; ++i) {
        rg_frame_clock_set_rate(&variable, i & 1 ? 50 : 60);
        rg_frame_clock_advance(&variable, variable.deadline);
    }
    assert(variable.deadline == 110100000);
    rg_perf_histogram_t h = {0};
    assert(rg_perf_percentile(&h, 99) == 0);
    for (unsigned i = 1; i <= 100; ++i)
        rg_perf_record(&h, i * 200, 16666);
    assert(h.count == 100 && h.max_us == 20000 && h.misses == 17);
    assert(rg_perf_percentile(&h, 50) == 10000);
    assert(rg_perf_percentile(&h, 95) == 19000);
    assert(rg_perf_percentile(&h, 99) == 19800);
    rg_perf_record(&h, 175000, 16666);
    assert(rg_perf_percentile(&h, 100) == 175000);
    rg_replay_t replay = {0};
    assert(load(&replay, "seconds 3600\nwarmup 0\nmode core\nframe 1 100 -1\nframe 3 0 -1\n"));
    assert(replay.mode == RG_REPLAY_CORE && replay.seconds == 3600 && !replay.warmup);
    assert(rg_replay_keys(&replay, 0) == 0 && rg_replay_keys(&replay, 1) == 256);
    assert(rg_replay_keys(&replay, 2) == 256 && rg_replay_keys(&replay, 4) == 0);
    const char *bad[] = {"mode bad", "seconds 0", "seconds 3601", "frame 0 40 -1", "frame 0 0 1",
                         "frame 0 0 -1\nframe 0 1 -1", "frame 0 1 -1 trailing", "frame 0 10000 -1"};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        replay = (rg_replay_t){0};
        assert(!load(&replay, bad[i]));
    }
    return 0;
}
"""


class BenchTests(unittest.TestCase):
    def test_revision_headers(self):
        image = bytearray(24)
        image[0] = 0xE9
        for revisions in ((100, 199), (301, 399)):
            struct.pack_into("<HxHH", image, 12, 0x12, *revisions)
            firmware.check_header(image, "factory", revisions)
            with self.assertRaises(ValueError):
                firmware.check_header(image, "factory", (300, 399))
            with self.assertRaises(ValueError):
                firmware.check_header(image[:23], "factory", revisions)
            image[12] = 0
            with self.assertRaises(ValueError):
                firmware.check_header(image, "factory", revisions)

    def test_device_capture(self):
        data = ["RG-PERF v=1 app=gbsp core=gba target=ESP32-P4 rev=103 mhz=400 mode=0 "
                "frames=60 elapsed_us=1000000 raster=58 completed=52 submitted=56 unchanged=3 "
                "lcd_bytes=1234 gaps=0 failed=0 p99=16600",
                "RG-STAGE name=audio calls=10 cycles=4000 max=800",
                "RG-STAGE name=guest calls=60 cycles=36000000 max=1000000"]
        row, = bench.parse_serial(data)
        self.assertEqual(row["fps"], 60)
        self.assertEqual(row["rendered_fps"], 58)
        self.assertEqual(row["lcd_fps"], 52)
        self.assertEqual(row["stages"][0]["name"], "guest")
        self.assertEqual(row["stages"][0]["cycles_per_call"], 600000)
        with self.assertRaises(ValueError):
            bench.parse_serial([data[0].replace("elapsed_us=1000000", "elapsed_us=0")])

    def test_comparison(self):
        row = dict(source="host", core="nes", mode="core", workload="rom", frames=3606,
                   pcm_hash="pcm", rgb565_hash="video", fps=60)
        comparison = bench.compare([row], [dict(row, fps=66)])
        self.assertAlmostEqual(comparison["change_percent"], 10)
        for field in ("source", "core", "mode", "workload", "pcm_hash", "rgb565_hash", "opt"):
            with self.assertRaises(ValueError):
                bench.compare([row], [dict(row, **{field: "different"})])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        src, exe = Path(temp) / "check.c", Path(temp) / "check.exe"
        src.write_text(HARNESS)
        command = [args.cc] + (["cc"] if Path(args.cc).stem == "zig" else [])
        subprocess.run(command + ["-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                                  "-I", ROOT / "components/retro-go", src, "-o", exe], check=True)
        subprocess.run([exe], check=True)
    print("PASS: fractional frame clocks, long-stall recovery, percentiles and replay validation")
    unittest.main(argv=[__file__])
