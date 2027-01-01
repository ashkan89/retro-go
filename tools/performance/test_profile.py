"""Exercise the actual profiler with deterministic task, DMA and clock events."""
import argparse
from pathlib import Path
import subprocess
import tempfile

import bench

ROOT = Path(__file__).resolve().parents[2]
COMPONENT = ROOT / "components/retro-go"
STUBS = r"""
#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#define RG_PERF_PROFILE 1
#include "rg_perf.h"
#include "rg_p4.h"
#include "rg_perf_stats.h"
#include "rg_replay.h"
#define RG_TARGET_NAME "ESP32-P4-N16R32-ILI9488"
#define RG_PATH_MAX 256
#define RG_LOGI(...) ((void)0)
#define RG_ASSERT(test, msg) assert(test)
#define RG_MIN(a,b) ((a)<(b)?(a):(b))
#define RG_MAX(a,b) ((a)>(b)?(a):(b))
#define RG_COUNT(a) (sizeof(a)/sizeof((a)[0]))
#define RG_BOOT_RESUME 1
#define RG_BOOT_NORMAL 0
#define RG_APP_LAUNCHER "launcher"
#define RG_KEY_MENU 64
#define RG_TEXT_MULTILINE 1
#define C_WHITE 1
#define C_BLACK 0
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_SPIRAM 4
#define pdTRUE 1
typedef struct { const char *romPath, *name, *configNs; int frameTime, bootFlags; float speed; int frameskip, frameskipManual; } rg_app_t;
typedef struct { struct { int width, height; } viewport; } rg_display_t;
typedef struct { uint32_t queuedFrames, capacityFrames, producerWaits, writeErrors, dmaGapEvents,
                 dmaSilenceFrames, dmaLateEvents, dmaWriteUs, queueOverruns, dmaFrames; } rg_audio_queue_stats_t;
typedef struct { uint32_t drainTimeUs, ppaTimeUs, ppaTransfers, ppaFallbacks; } rg_display_transfer_stats_t;
typedef struct { uint64_t totalSamples; unsigned failedSubmissions; } rg_audio_counters_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) ((void)(p))
#define portEXIT_CRITICAL(p) ((void)(p))
typedef int TaskHandle_t;
typedef void *QueueHandle_t;
static rg_app_t app = {"test", "gbsp", "gba", 16667, 0, 1, 0, 0};
static rg_p4_caps_t hardware = {.revision=103,.cpu_hz=400000000};
static rg_audio_queue_stats_t audio = {.capacityFrames=2048};
static rg_audio_counters_t pcm;
static int64_t now = 10000000;
static uint32_t cycles, wait_time;
static int task = 1, core = 0, switches, drains;
static rg_app_t *rg_system_get_app(void) { return &app; }
const rg_p4_caps_t *rg_p4_caps(void) { return &hardware; }
static double rg_system_get_native_rate(void) { return 60; }
static int64_t rg_system_timer(void) { return now; }
static uint32_t rg_system_get_audio_wait_time(void) { return wait_time; }
static rg_audio_queue_stats_t rg_audio_get_queue_stats(void) { return audio; }
static rg_audio_counters_t rg_audio_get_counters(void) { return pcm; }
static int rg_audio_get_sample_rate(void) { return 32000; }
static const char *rg_audio_get_driver(void) { return "i2s"; }
static int rg_display_get_filter(void) { return 0; }
static int rg_display_get_scaling(void) { return 1; }
static const rg_display_t *rg_display_get_info(void) { static const rg_display_t screen = {{480,320}}; return &screen; }
static rg_display_transfer_stats_t rg_display_get_transfer_stats(void) { return (rg_display_transfer_stats_t){0}; }
static void rg_system_switch_app(const char *part, const char *name, const char *args, int flags)
{ (void)part; (void)name; (void)args; (void)flags; ++switches; }
static void rg_display_sync(bool block) { assert(block); }
static void rg_display_drain(void) { ++drains; rg_perf_lcd_reclaimed(); }
static void rg_display_force_redraw(void) {}
static int rg_display_get_width(void) { return 480; }
static void rg_gui_draw_text(int x,int y,int w,const char *s,int a,int b,int f)
{ (void)x; (void)y; (void)w; (void)s; (void)a; (void)b; (void)f; }
static unsigned heap_caps_get_free_size(int caps) { return caps * 10000; }
static unsigned heap_caps_get_total_size(int caps) { return caps * 20000; }
static unsigned uxTaskGetStackHighWaterMark(TaskHandle_t handle) { assert(handle == 1); return 1024; }
static unsigned heap_caps_get_largest_free_block(int caps) { return caps * 5000; }
static unsigned heap_caps_get_minimum_free_size(int caps) { return caps * 2500; }
static uint64_t ulTaskGetIdleRunTimeCounterForCore(int i) { return i ? now / 2 : now / 4; }
static uint32_t esp_cpu_get_cycle_count(void) { return cycles; }
static int xPortGetCoreID(void) { return core; }
static TaskHandle_t xTaskGetCurrentTaskHandle(void) { return task; }
static size_t queue_size;
static int queued;
static void *xQueueCreate(int size, size_t bytes) { assert(size == 1); queue_size = bytes; return malloc(bytes); }
static void xQueueOverwrite(void *queue, const void *value) { memcpy(queue,value,queue_size); queued=1; }
static int xQueueReceive(void *queue, void *value, int ticks)
{ (void)ticks; if (!queued) return 0; memcpy(value,queue,queue_size); queued=0; return pdTRUE; }
"""

HARNESS = r"""
int main(void)
{
    FILE *file = fopen("test.bench", "w");
    assert(file);
    fputs("warmup 1\nseconds 1\nframe 60 100 -1\n",file);
    fclose(file);
    rg_perf_init();
    assert(rg_perf_replay());
    cycles = UINT32_MAX - 100;
    for (unsigned frame = 0; frame < 120; ++frame) {
        uint32_t id = 0, input = 0;
        uint32_t keys = rg_perf_input(0,0);
        assert(keys == (frame < 60 ? 0 : 256));
        rg_perf_mark_t mark = rg_perf_begin();
        cycles += 200;
        rg_perf_end(RG_PERF_CPU, mark);
        mark = rg_perf_begin();
        core = 1;
        rg_perf_end(RG_PERF_INPUT, mark);
        core = 0;
        if (frame % 10) {
            rg_perf_raster();
            rg_perf_submit(&id,&input);
            assert(id == frame + 1);
            task = 2;
            bool changed = frame % 5 != 0;
            rg_perf_display_done(id,input,changed,1);
            if (changed) {
                rg_perf_lcd_bytes(300);
                if (frame != 119)
                    rg_perf_lcd_reclaimed();
            }
            task = 1;
        }
        now += 16667;
        pcm.totalSamples += 533;
        wait_time += 800;
        audio.queuedFrames = 40 + frame % 20;
        audio.dmaFrames += 533;
        if (frame == 93) ++audio.queueOverruns;
        rg_perf_tick(4000, now);
    }
    assert(switches == 1 && drains == 1 && !queued);
    free(replay);
    replay = NULL;
    app.name = "retro-core";
    app.configNs = "nes";
    frame_id = 0;
    first_input = false;
    rg_perf_attach_replay(RG_REPLAY_CORE, 2, 4);
    assert(rg_perf_replay() && !rg_perf_audio_enabled() && !rg_perf_lcd_enabled());
    for (unsigned frame = 0; frame < 6; ++frame) {
        assert(rg_perf_input(0, 256) == 256);
        now += 1000;
        rg_perf_tick(1000, now);
    }
    assert(switches == 1 && queued);
    rg_perf_report();
    assert(!queued);
    external_replay = false;
    mode = RG_REPLAY_NORMAL;
    app.name = "prboom-go";
    app.configNs = "doom";
    frame_id = warmup_frames = 0;
    first_input = false;
    for (unsigned frame = 0; frame < 5; ++frame) {
        rg_perf_input(0, 0);
        if (frame == 2) rg_perf_skip_presentation();
        now += 1000000;
        rg_perf_tick(10000, now);
    }
    rg_perf_report();
    free(reports);
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    production = (COMPONENT / "rg_perf.c").read_text()
    production = "\n".join(line for line in production.splitlines() if not line.startswith("#include"))
    with tempfile.TemporaryDirectory() as temp:
        src, exe = Path(temp) / "check.c", Path(temp) / "check.exe"
        src.write_text(STUBS + production + HARNESS)
        compiler = [args.cc] + (["cc"] if Path(args.cc).stem == "zig" else [])
        subprocess.run(compiler + ["-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                                   "-I", COMPONENT, src, "-o", exe], check=True)
        result = subprocess.check_output([exe], cwd=temp, text=True)
    row, nes, doom = bench.parse_serial(result.splitlines())
    assert row["frames"] == 60 and row["raster"] == row["submitted"] == 54
    assert row["completed"] == 48 and row["unchanged"] == row["dropped"] == 6
    assert row["lcd_bytes"] == 48 * 300 and row["qmin"] == 40 and row["qmax"] == 59
    assert row["cpu0"] == 75 and row["cpu1"] == 50 and row["wait_us"] == 48000
    assert row["p99"] == 16600 and row["pcm"] == 60 * 533
    assert row["overruns"] == 1 and row["dma_frames"] == 60 * 533
    assert row["used_int"] == 30000 and row["used_ext"] == 60000 and row["stack_main"] == 1024
    assert len(row["stages"]) == 1 and row["stages"][0]["cycles_per_call"] == 200
    assert nes["mode"] == "core" and nes["frames"] == 4 and nes["dropped"] == 0
    assert nes["underruns"] is None and nes["overruns"] is None
    assert doom["frames"] == 5 and doom["dropped"] == 1 and doom["submitted"] == 0
    print("PASS: timed replay, warmup, frame ownership, DMA completion, CPU migration and cycle wrap")


if __name__ == "__main__":
    main()
