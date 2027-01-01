#include "rg_system.h"

#ifdef RG_PERF_PROFILE
#include "rg_p4.h"
#include "rg_perf_stats.h"
#include "rg_replay.h"
#include <esp_cpu.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

// The asynchronous producers use native-width atomic counters. Drain them
// at each frame boundary without a mutex in the audio or display task.
typedef struct
{
    uint32_t calls, cycles, maximum;
} stage_counters_t;

typedef struct
{
    uint32_t frames, raster, submitted, completed, unchanged, bytes, skipped;
    uint32_t latency_us, latency_count, latency_max_us, last_frame;
    uint32_t p50, p95, p99, max_us, misses, audio_min, audio_max;
    uint32_t idle[2], free_int, free_ext, largest_int, largest_ext;
    uint32_t min_int, min_ext, used_int, used_ext, stack_main, wait_us, failed;
    uint64_t elapsed_us, work_us, frame_us, pcm;
    uint64_t cycles[RG_PERF_COUNT], calls[RG_PERF_COUNT];
    uint32_t max_cycles[RG_PERF_COUNT];
    rg_audio_queue_stats_t audio;
    rg_display_transfer_stats_t display;
    bool final;
} report_t;

static QueueHandle_t reports;
static TaskHandle_t main_task;
static rg_replay_t *replay;
static bool external_replay;
static unsigned mode;
static rg_perf_histogram_t histogram;
static report_t window;
static stage_counters_t stages[RG_PERF_COUNT];
static uint32_t frame_id, input_us, previous_keys;
static bool first_input;
static uint32_t raster, submitted, completed, unchanged, bytes;
static uint32_t latency_us, latency_count, latency_max_us, last_frame;
static uint32_t pending_transfers, pending_frame, pending_input;
static uint32_t pending_updates;
static uint64_t previous_idle[2];
static int64_t start_us, last_us;
static unsigned warmup_frames, timed_frames;
static bool overlay;
static portMUX_TYPE overlay_lock = portMUX_INITIALIZER_UNLOCKED;
static char overlay_text[128];
static void begin_window(int64_t now);

void rg_perf_init(void)
{
    const rg_app_t *app = rg_system_get_app();
    if (!app->romPath || !*app->romPath || !strcmp(app->name, "launcher") || !strcmp(app->name, "factory"))
        return;
    main_task = xTaskGetCurrentTaskHandle();
    reports = xQueueCreate(1, sizeof(report_t));
    RG_ASSERT(reports, "Cannot allocate performance report queue");
    // Nestopia already owns its ROM-adjacent manifest and save isolation.
#if CONFIG_RG_NES_EMULATOR_NESTOPIA
    if (!strcmp(app->configNs, "nes"))
        return;
#endif
    char path[RG_PATH_MAX + 8];
    int length = snprintf(path, sizeof(path), "%s.bench", app->romPath);
    if (length < 0 || (size_t)length >= sizeof(path))
        return;
    FILE *file = fopen(path, "r");
    if (!file)
        return;
    replay = calloc(1, sizeof(*replay));
    bool valid = replay && rg_replay_load(replay, file);
    fclose(file);
    RG_ASSERT(valid, "Invalid benchmark manifest");
    RG_ASSERT(!(app->bootFlags & RG_BOOT_RESUME), "Start a replay from a fresh game");
    mode = replay->mode;
    RG_LOGI("Replay %s mode %u warmup %u seconds %u", path, (unsigned)replay->mode,
            replay->warmup, replay->seconds);
}

// Nestopia owns its input, disk changes, CSV and return to the launcher.
// Share its exact frame window without replaying the NES mask as RG keys.
void rg_perf_attach_replay(unsigned replay_mode, unsigned warmup, unsigned frames)
{
    external_replay = true;
    mode = replay_mode;
    warmup_frames = warmup;
    timed_frames = frames;
}

bool rg_perf_replay(void) { return replay || external_replay; }
bool rg_perf_audio_enabled(void) { return mode != RG_REPLAY_CORE && mode != RG_REPLAY_NO_AUDIO; }
bool rg_perf_lcd_enabled(void) { return mode != RG_REPLAY_CORE && mode != RG_REPLAY_NO_LCD; }
bool rg_perf_unpaced(void) { return !rg_perf_audio_enabled(); }

uint32_t rg_perf_input(unsigned player, uint32_t keys)
{
    if (!reports || xTaskGetCurrentTaskHandle() != main_task)
        return keys;
    if (!first_input)
    {
        first_input = true;
        if (replay)
        {
            const double fps = rg_system_get_native_rate();
            warmup_frames = (unsigned)(replay->warmup * fps + 0.5);
            timed_frames = (unsigned)(replay->seconds * fps + 0.5);
        }
        if (!warmup_frames)
            begin_window(rg_system_timer());
    }
    if (replay && !(keys & RG_KEY_MENU))
        keys = player ? 0 : rg_replay_keys(replay, frame_id);
    if (!player && keys != previous_keys)
    {
        previous_keys = keys;
        input_us = rg_system_timer();
    }
    return keys;
}

rg_perf_mark_t rg_perf_begin(void)
{
    if (!reports || mode == RG_REPLAY_UNPROFILED)
        return (rg_perf_mark_t){.core = -1};
    return (rg_perf_mark_t){esp_cpu_get_cycle_count(), xPortGetCoreID()};
}

static void record_max(uint32_t *maximum, uint32_t value)
{
    uint32_t old = __atomic_load_n(maximum, __ATOMIC_RELAXED);
    while (old < value && !__atomic_compare_exchange_n(maximum, &old, value, true,
                                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
}

void rg_perf_end(rg_perf_stage_t stage, rg_perf_mark_t mark)
{
    if (mark.core < 0 || mark.core != xPortGetCoreID())
        return;
    const uint32_t elapsed = esp_cpu_get_cycle_count() - mark.cycles;
    __atomic_fetch_add(&stages[stage].cycles, elapsed, __ATOMIC_RELAXED);
    __atomic_fetch_add(&stages[stage].calls, 1, __ATOMIC_RELAXED);
    record_max(&stages[stage].maximum, elapsed);
}

void rg_perf_accumulate(rg_perf_stage_t stage, uint32_t cycles, uint32_t calls)
{
    if (!reports || !calls || mode == RG_REPLAY_UNPROFILED)
        return;
    __atomic_fetch_add(&stages[stage].cycles, cycles, __ATOMIC_RELAXED);
    __atomic_fetch_add(&stages[stage].calls, calls, __ATOMIC_RELAXED);
    record_max(&stages[stage].maximum, cycles);
}

void rg_perf_raster(void)
{
    if (reports)
        __atomic_fetch_add(&raster, 1, __ATOMIC_RELAXED);
}

void rg_perf_skip_presentation(void)
{
    if (reports && first_input)
        ++window.skipped;
}

void rg_perf_submit(uint32_t *frame, uint32_t *input)
{
    if (!reports || !first_input || xTaskGetCurrentTaskHandle() != main_task)
        return;
    *frame = frame_id + 1;
    *input = input_us;
    input_us = 0;
    __atomic_fetch_add(&submitted, 1, __ATOMIC_RELAXED);
}

void rg_perf_lcd_bytes(unsigned size)
{
    __atomic_fetch_add(&bytes, size, __ATOMIC_RELAXED);
}

// Called with the panel lock held. A source may be released long before
// the final DMA transaction is reclaimed. Track the latter independently.
void rg_perf_lcd_reclaimed(void)
{
    if (!pending_transfers || --pending_transfers || !pending_frame)
        return;
    __atomic_fetch_add(&completed, pending_updates, __ATOMIC_RELAXED);
    pending_updates = 0;
    __atomic_store_n(&last_frame, pending_frame, __ATOMIC_RELAXED);
    if (pending_input)
    {
        const uint32_t elapsed = (uint32_t)rg_system_timer() - pending_input;
        __atomic_fetch_add(&latency_us, elapsed, __ATOMIC_RELAXED);
        __atomic_fetch_add(&latency_count, 1, __ATOMIC_RELAXED);
        record_max(&latency_max_us, elapsed);
    }
    pending_frame = 0;
}

void rg_perf_display_done(uint32_t frame, uint32_t input, bool changed, unsigned pending)
{
    if (!frame)
        return;
    if (!changed)
    {
        __atomic_fetch_add(&unchanged, 1, __ATOMIC_RELAXED);
        return;
    }
    // A renderer can finish a new update before reclaiming the previous
    // one. The queue is ordered, so the last boundary completes the group.
    ++pending_updates;
    pending_frame = frame;
    if (input)
        pending_input = input;
    pending_transfers = pending ? pending : 1;
    if (!pending)
        rg_perf_lcd_reclaimed();
}

static void collect_counters(void)
{
    for (unsigned i = 0; i < RG_PERF_COUNT; ++i)
    {
        window.cycles[i] += __atomic_exchange_n(&stages[i].cycles, 0, __ATOMIC_RELAXED);
        window.calls[i] += __atomic_exchange_n(&stages[i].calls, 0, __ATOMIC_RELAXED);
        uint32_t maximum = __atomic_exchange_n(&stages[i].maximum, 0, __ATOMIC_RELAXED);
        window.max_cycles[i] = RG_MAX(maximum, window.max_cycles[i]);
    }
}

static void begin_window(int64_t now)
{
    memset(&histogram, 0, sizeof(histogram));
    memset(&window, 0, sizeof(window));
    start_us = last_us = now;
    window.audio_min = UINT32_MAX;
    window.audio = rg_audio_get_queue_stats();
    window.display = rg_display_get_transfer_stats();
    window.wait_us = rg_system_get_audio_wait_time();
    const rg_audio_counters_t counters = rg_audio_get_counters();
    window.failed = counters.failedSubmissions;
    window.pcm = counters.totalSamples;
    for (int i = 0; i < 2; ++i)
        previous_idle[i] = ulTaskGetIdleRunTimeCounterForCore(i);
    collect_counters();
    memset(window.cycles, 0, sizeof(window.cycles));
    memset(window.calls, 0, sizeof(window.calls));
    memset(window.max_cycles, 0, sizeof(window.max_cycles));
    window.raster = __atomic_load_n(&raster, __ATOMIC_RELAXED);
    window.submitted = __atomic_load_n(&submitted, __ATOMIC_RELAXED);
    window.completed = __atomic_load_n(&completed, __ATOMIC_RELAXED);
    window.unchanged = __atomic_load_n(&unchanged, __ATOMIC_RELAXED);
    window.bytes = __atomic_load_n(&bytes, __ATOMIC_RELAXED);
    window.latency_us = __atomic_load_n(&latency_us, __ATOMIC_RELAXED);
    window.latency_count = __atomic_load_n(&latency_count, __ATOMIC_RELAXED);
    __atomic_store_n(&latency_max_us, 0, __ATOMIC_RELAXED);
}

static void finish_window(int64_t now, bool final)
{
    const rg_audio_queue_stats_t audio = rg_audio_get_queue_stats();
    const rg_display_transfer_stats_t display = rg_display_get_transfer_stats();
    const rg_audio_counters_t counters = rg_audio_get_counters();
    window.elapsed_us = now - start_us;
    window.final = final;
    window.p50 = rg_perf_percentile(&histogram, 50);
    window.p95 = rg_perf_percentile(&histogram, 95);
    window.p99 = rg_perf_percentile(&histogram, 99);
    window.max_us = histogram.max_us;
    window.misses = histogram.misses;
    window.frame_us = histogram.sum_us;
    window.wait_us = rg_system_get_audio_wait_time() - window.wait_us;
    window.failed = counters.failedSubmissions - window.failed;
    window.pcm = counters.totalSamples - window.pcm;
    window.audio.dmaGapEvents = audio.dmaGapEvents - window.audio.dmaGapEvents;
    window.audio.dmaSilenceFrames = audio.dmaSilenceFrames - window.audio.dmaSilenceFrames;
    window.audio.dmaLateEvents = audio.dmaLateEvents - window.audio.dmaLateEvents;
    window.audio.writeErrors = audio.writeErrors - window.audio.writeErrors;
    window.audio.producerWaits = audio.producerWaits - window.audio.producerWaits;
    window.audio.dmaWriteUs = audio.dmaWriteUs - window.audio.dmaWriteUs;
    window.audio.queueOverruns = audio.queueOverruns - window.audio.queueOverruns;
    window.audio.dmaFrames = audio.dmaFrames - window.audio.dmaFrames;
    window.display.ppaTimeUs = display.ppaTimeUs - window.display.ppaTimeUs;
    window.display.ppaTransfers = display.ppaTransfers - window.display.ppaTransfers;
    window.display.ppaFallbacks = display.ppaFallbacks - window.display.ppaFallbacks;
    window.display.drainTimeUs = display.drainTimeUs - window.display.drainTimeUs;
    for (int i = 0; i < 2; ++i)
        window.idle[i] = ulTaskGetIdleRunTimeCounterForCore(i) - previous_idle[i];
    const int internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const int external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    window.free_int = heap_caps_get_free_size(internal);
    window.free_ext = heap_caps_get_free_size(external);
    window.used_int = heap_caps_get_total_size(internal) - window.free_int;
    window.used_ext = heap_caps_get_total_size(external) - window.free_ext;
    window.stack_main = uxTaskGetStackHighWaterMark(main_task);
    window.largest_int = heap_caps_get_largest_free_block(internal);
    window.largest_ext = heap_caps_get_largest_free_block(external);
    window.min_int = heap_caps_get_minimum_free_size(internal);
    window.min_ext = heap_caps_get_minimum_free_size(external);
    window.raster = __atomic_load_n(&raster, __ATOMIC_RELAXED) - window.raster;
    window.submitted = __atomic_load_n(&submitted, __ATOMIC_RELAXED) - window.submitted;
    window.completed = __atomic_load_n(&completed, __ATOMIC_RELAXED) - window.completed;
    window.unchanged = __atomic_load_n(&unchanged, __ATOMIC_RELAXED) - window.unchanged;
    window.bytes = __atomic_load_n(&bytes, __ATOMIC_RELAXED) - window.bytes;
    window.latency_us = __atomic_load_n(&latency_us, __ATOMIC_RELAXED) - window.latency_us;
    window.latency_count = __atomic_load_n(&latency_count, __ATOMIC_RELAXED) - window.latency_count;
    window.latency_max_us = __atomic_load_n(&latency_max_us, __ATOMIC_RELAXED);
    window.last_frame = __atomic_load_n(&last_frame, __ATOMIC_RELAXED);
    if (window.audio_min == UINT32_MAX)
        window.audio_min = 0;
    xQueueOverwrite(reports, &window);
}

void rg_perf_tick(int work_us, int64_t now)
{
    if (!reports || !first_input || xTaskGetCurrentTaskHandle() != main_task)
        return;
    ++frame_id;
    if (frame_id <= warmup_frames)
    {
        if (frame_id == warmup_frames)
            begin_window(now);
        return;
    }
    ++window.frames;
    window.work_us += RG_MAX(0, work_us);
    if (mode != RG_REPLAY_UNPROFILED)
    {
        rg_perf_record(&histogram, now - last_us, rg_system_get_app()->frameTime);
        collect_counters();
        const uint32_t queued = rg_audio_get_queue_stats().queuedFrames;
        window.audio_min = RG_MIN(window.audio_min, queued);
        window.audio_max = RG_MAX(window.audio_max, queued);
    }
    last_us = now;
    const bool final = rg_perf_replay() && window.frames >= timed_frames;
    if (final || (!rg_perf_replay() && now - start_us >= 5000000))
    {
        if (final)
        {
            rg_display_sync(true);
            rg_display_drain();
            now = rg_system_timer();
        }
        finish_window(now, final);
        if (final)
        {
            if (external_replay)
                return;
            rg_perf_report();
            rg_system_switch_app(RG_APP_LAUNCHER, NULL, NULL, RG_BOOT_NORMAL);
        }
        begin_window(now);
    }
}

void rg_perf_report(void)
{
    static report_t report;
    if (!reports || xQueueReceive(reports, &report, 0) != pdTRUE || !report.elapsed_us)
        return;
    const rg_app_t *app = rg_system_get_app();
    const rg_p4_caps_t *hw = rg_p4_caps();
    const double seconds = report.elapsed_us / 1000000.0;
    // Doom may draw several times per simulation tick, or run several ticks
    // per draw. Only its explicit display skips represent missed renders.
    unsigned dropped = 0;
    if (rg_perf_lcd_enabled())
        dropped = !strcmp(app->name, "prboom-go") ? report.skipped :
                  report.frames > report.submitted ? report.frames - report.submitted : 0;
    const rg_display_t *screen = rg_display_get_info();
    const char *sink = rg_audio_get_driver();
    const double cpu0 = 100.0 - 100.0 * report.idle[0] / report.elapsed_us;
    const double cpu1 = 100.0 - 100.0 * report.idle[1] / report.elapsed_us;
    printf("RG-PERF v=1 app=%s core=%s target=%s rev=%u mhz=%u mode=%u final=%u "
           "native=%.6f speed=%.3f elapsed_us=%" PRIu64 " frames=%" PRIu32 " raster=%" PRIu32 " submitted=%" PRIu32 " "
           "sink=%s scaling=%d filter=%d viewport_w=%d viewport_h=%d frameskip=%d manual=%d "
           "completed=%" PRIu32 " unchanged=%" PRIu32 " dropped=%u last_frame=%" PRIu32 " work_us=%" PRIu64 " frame_us=%" PRIu64 " "
           "p50=%" PRIu32 " p95=%" PRIu32 " p99=%" PRIu32 " max=%" PRIu32 " misses=%" PRIu32 " cpu0=%.2f cpu1=%.2f "
           "pcm=%" PRIu64 " rate=%d wait_us=%" PRIu32 " qmin=%" PRIu32 " qmax=%" PRIu32 " qcap=%" PRIu32 " waits=%" PRIu32 " "
           "gaps=%" PRIu32 " overruns=%" PRIu32 " dma_frames=%" PRIu32 " silence=%" PRIu32 " "
           "late=%" PRIu32 " errors=%" PRIu32 " failed=%" PRIu32 " dma_us=%" PRIu32 " "
           "lcd_bytes=%" PRIu32 " drain_us=%" PRIu32 " ppa_us=%" PRIu32 " ppa_transfers=%" PRIu32 " ppa_fallbacks=%" PRIu32 " "
           "input_count=%" PRIu32 " input_us=%" PRIu32 " input_max=%" PRIu32 " "
           "free_int=%" PRIu32 " free_ext=%" PRIu32 " largest_int=%" PRIu32 " largest_ext=%" PRIu32 " min_int=%" PRIu32 " min_ext=%" PRIu32 " "
           "used_int=%" PRIu32 " used_ext=%" PRIu32 " stack_main=%" PRIu32 "\n",
           app->name, app->configNs, RG_TARGET_NAME, (unsigned)hw->revision, (unsigned)(hw->cpu_hz / 1000000),
           mode, report.final, rg_system_get_native_rate(), app->speed,
           report.elapsed_us, report.frames, report.raster, report.submitted,
           sink ? sink : "none", rg_display_get_scaling(), rg_display_get_filter(),
           screen->viewport.width, screen->viewport.height, app->frameskip, app->frameskipManual,
           report.completed, report.unchanged,
           dropped, report.last_frame, report.work_us, report.frame_us, report.p50, report.p95, report.p99,
           report.max_us, report.misses, cpu0, cpu1, report.pcm, rg_audio_get_sample_rate(), report.wait_us,
           report.audio_min, report.audio_max, report.audio.capacityFrames, report.audio.producerWaits,
           report.audio.dmaGapEvents, report.audio.queueOverruns, report.audio.dmaFrames,
           report.audio.dmaSilenceFrames, report.audio.dmaLateEvents,
           report.audio.writeErrors, report.failed, report.audio.dmaWriteUs, report.bytes,
           report.display.drainTimeUs, report.display.ppaTimeUs, report.display.ppaTransfers,
           report.display.ppaFallbacks, report.latency_count, report.latency_us,
           report.latency_max_us, report.free_int, report.free_ext, report.largest_int, report.largest_ext,
           report.min_int, report.min_ext, report.used_int, report.used_ext, report.stack_main);
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING)
    rg_bt_perf_report();
#endif
    static const char *names[] = {"guest", "video", "audio", "input", "storage", "display", "wait",
                                  "ppu", "apu", "dsp", "spc", "jit", "paging"};
    for (unsigned i = 0; i < RG_PERF_COUNT; ++i)
        if (report.calls[i])
            printf("RG-STAGE name=%s calls=%" PRIu64 " cycles=%" PRIu64 " max=%" PRIu32 "\n",
                   names[i], report.calls[i], report.cycles[i], report.max_cycles[i]);
    if (__atomic_load_n(&overlay, __ATOMIC_RELAXED))
    {
        char text[sizeof(overlay_text)] = {0};
        snprintf(text, sizeof(text), "%s %uMHz %.2f/%.2f fps\nP99 %.1fms CPU %.0f/%.0f%%\nGaps %" PRIu32 " Drops %u",
                 app->configNs, (unsigned)(hw->cpu_hz / 1000000), report.frames / seconds, report.completed / seconds,
                 report.p99 / 1000.0, cpu0, cpu1, report.audio.dmaGapEvents, dropped);
        portENTER_CRITICAL(&overlay_lock);
        memcpy(overlay_text, text, sizeof(text));
        portEXIT_CRITICAL(&overlay_lock);
    }
}

void rg_perf_toggle_overlay(void)
{
    __atomic_store_n(&overlay, !__atomic_load_n(&overlay, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
    rg_display_force_redraw();
}

void rg_perf_draw_overlay(void)
{
    if (!__atomic_load_n(&overlay, __ATOMIC_RELAXED))
        return;
    char text[sizeof(overlay_text)];
    portENTER_CRITICAL(&overlay_lock);
    memcpy(text, overlay_text, sizeof(text));
    portEXIT_CRITICAL(&overlay_lock);
    if (*text)
        rg_gui_draw_text(0, 0, rg_display_get_width(), text, C_WHITE, C_BLACK, RG_TEXT_MULTILINE);
}
#endif
