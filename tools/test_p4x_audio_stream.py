"""Run the production I2S DMA refill callback with a simulated clock."""
import argparse
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
args = parser.parse_args()
driver = Path(__file__).resolve().parents[1] / 'components/retro-go/drivers/audio'
source = (driver / 'i2s.c').read_text()
system = (driver.parents[1] / 'rg_system.c').read_text()
system_header = (driver.parents[1] / 'rg_system.h').read_text()
start = system.index('static uint32_t main_audio_wait_us;')
pace_counter = system[start:system.index('\n#endif', start)]
start = system_header.index('static inline int rg_system_get_frame_work(')
frame_work = system_header[start:system_header.index('\n}', start) + 2]
start = source.index('static bool IRAM_ATTR i2s_refill_on_sent(')
callback = source[start:source.index('\n}', start) + 2]
start = source.index('static void reset_dma_stream(')
reset_stream = source[start:source.index('\nstatic void stop_dma_stream(', start)]
start = source.index('static void reconfigure_dma_stream(')
reconfigure = source[start:source.index('\n#endif', start)]
start = source.index('static bool wait_for_queue_space(')
producer = source[start:source.index('static rg_audio_queue_stats_t driver_get_queue_stats(', start)]
start = source.index('static void driver_play_tone(')
menu_tone = source[start:source.index('\n#endif', start)]
harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rg_perf.h"
#define IRAM_ATTR
#define CONFIG_IDF_TARGET_ESP32P4 1
#define RG_MIN(a, b) ((a) < (b) ? (a) : (b))
#define RG_AUDIO_QUEUE_LENGTH 2048
#ifndef BUFFER_FRAMES
#define BUFFER_FRAMES 128
#endif
#define DMA_BUFFER_LEN BUFFER_FRAMES
#define DMA_BUFFER_COUNT 8
#define RG_AUDIO_I2S_DMA_REFILL 1
#define RG_ENABLE_MENU_SOUNDS 1
#define RG_AUDIO_I2S_WRITE_TIMEOUT_MS 100
#define RG_AUDIO_VOLUME_RAMP_MS 5
#define RG_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define RG_MAX(a, b) ((a) > (b) ? (a) : (b))
#define DEVICE_IS_EXTERNAL(device) 1
#define pdMS_TO_TICKS(ms) (ms)
#define pdFALSE 0
#define pdTRUE 1
#define ESP_OK 0
#define ESP_ERR_INVALID_SIZE 1
#define ESP_ERR_INVALID_ARG 2
typedef int BaseType_t;
typedef int esp_err_t;
typedef struct { int16_t left, right; } rg_audio_frame_t;
typedef void *i2s_chan_handle_t;
typedef struct { void *dma_buf; size_t size; } i2s_event_data_t;
typedef struct { int sample_rate; } i2s_std_clk_config_t;
typedef struct { int sample_rate; esp_err_t result; } i2s_open_request_t;
#include "i2s_dma_stream.h"
static struct {
    i2s_dma_stream_t stream;
    uint32_t dma_interval_us, last_dma_eof, dma_late_events, dma_silence_frames;
    uint32_t dma_gap_events, dma_write_us;
    void *queue_space;
    i2s_chan_handle_t i2s_tx;
    bool i2s_started;
    uint32_t producer_waits, write_errors;
    int device, sample_rate, volume, ramp_gain, ramp_target, ramp_remaining, ramp_step;
    bool muted, output_enabled;
} state;
static uint32_t time_us, wakes, clock_stage;
static int64_t esp_timer_get_time(void) { return time_us; }
static void xSemaphoreGiveFromISR(void *sem, BaseType_t *wake) {
    assert(sem == state.queue_space);
    ++wakes;
    *wake = pdTRUE;
}
static esp_err_t i2s_channel_disable(i2s_chan_handle_t tx) {
    assert(tx == state.i2s_tx && clock_stage++ == 0 && state.i2s_started);
    return ESP_OK;
}
static i2s_std_clk_config_t i2s_clock_config(int rate) {
    return (i2s_std_clk_config_t){rate};
}
static esp_err_t i2s_channel_reconfig_std_clock(i2s_chan_handle_t tx, const i2s_std_clk_config_t *clock) {
    assert(tx == state.i2s_tx && clock_stage++ == 1 && !state.i2s_started);
    return clock->sample_rate < 8000 ? ESP_ERR_INVALID_ARG : ESP_OK;
}
static void set_timing_rate(int rate) {
    state.sample_rate = rate;
    state.dma_interval_us = BUFFER_FRAMES * 1000000U / rate;
}
static esp_err_t i2s_channel_preload_data(i2s_chan_handle_t tx, const void *pcm, size_t count, size_t *loaded) {
    assert(tx == state.i2s_tx && clock_stage++ == 2);
    assert(state.stream.read == 0 && state.stream.write == 0 && state.last_dma_eof == 0);
    assert(state.stream.buffering && !state.stream.played && !state.stream.buffer_wait);
    assert(count == DMA_BUFFER_COUNT * DMA_BUFFER_LEN * sizeof(rg_audio_frame_t));
    for (size_t i = 0; i < count; ++i)
        assert(((const unsigned char *)pcm)[i] == 0);
    *loaded = count;
    return ESP_OK;
}
static esp_err_t i2s_channel_enable(i2s_chan_handle_t tx) {
    assert(tx == state.i2s_tx && clock_stage++ == 3 && !state.i2s_started);
    return ESP_OK;
}
'''
harness += r'''
#define RG_AUDIO_FRAME_PACING 1
static struct { void *handle; } tasks[] = {{(void *)1}};
static void *current_task;
static void *xTaskGetCurrentTaskHandle(void) { return current_task; }
'''
harness += '\n'.join((pace_counter, frame_work, callback, reset_stream, reconfigure)) + r'''
static rg_audio_frame_t ring[RG_AUDIO_QUEUE_LENGTH], dma[BUFFER_FRAMES];
static uint32_t produced, consumed;

static void reset(uint32_t cursor) {
    memset(&state, 0, sizeof(state));
    state.stream = (i2s_dma_stream_t){.frames=ring, .read=cursor, .write=cursor, .buffering=true};
    state.dma_interval_us = BUFFER_FRAMES * 1000000U / 32000;
    state.i2s_started = true;
    state.sample_rate = 32000;
    reset_dma_stream();
    state.stream.read = state.stream.write = cursor;
    state.volume = 100;
    state.ramp_target = state.ramp_gain = 25600;
    state.queue_space = &wakes;
    time_us = wakes = produced = consumed = 0;
}

static rg_audio_frame_t sample(uint32_t frame) {
    int16_t positive = frame % 30000 + 1;
    return (rg_audio_frame_t){positive, -positive};
}

static void submit(size_t count, size_t expected) {
    rg_audio_frame_t input[RG_AUDIO_QUEUE_LENGTH];
    assert(count <= RG_AUDIO_QUEUE_LENGTH);
    for (size_t i = 0; i < count; ++i)
        input[i] = sample(produced + i);
    assert(stream_enqueue(&state.stream, input, count) == expected);
    produced += expected;
}

static void eof(size_t expected) {
    time_us += state.dma_interval_us;
    memset(dma, 0x55, sizeof(dma));
    i2s_event_data_t event = {dma, sizeof(dma)};
    i2s_refill_on_sent(NULL, &event, NULL);
    for (size_t i = 0; i < BUFFER_FRAMES; ++i) {
        rg_audio_frame_t want = i < expected ? sample(consumed++) : (rg_audio_frame_t){0};
        if (dma[i].left != want.left || dma[i].right != want.right)
            fprintf(stderr, "EOF %u us, frame %u, expected %d, got %d, queued %u\n",
                    time_us, (unsigned)i, want.left, dma[i].left, state.stream.write - state.stream.read);
        assert(dma[i].left == want.left && dma[i].right == want.right);
    }
}

static int64_t rg_system_timer(void) { return time_us; }
static bool timeout;
static int xSemaphoreTake(void *sem, int ticks) {
    assert(sem == state.queue_space && ticks == RG_AUDIO_I2S_WRITE_TIMEOUT_MS);
    if (timeout) return pdFALSE;
    unsigned before = wakes;
    while (wakes == before) {
        assert(stream_space(&state.stream) < state.stream.space_needed);
        eof(BUFFER_FRAMES);
    }
    assert(stream_space(&state.stream) >= state.stream.space_needed);
    return pdTRUE;
}
''' + producer + menu_tone + r'''
static void test_menu_tone(void) {
    reset(UINT32_MAX - 60);
    state.output_enabled = true;
    state.muted = true;
    state.volume = 0;
    driver_play_tone(740, 18);
    assert(state.stream.write == state.stream.read);
    state.volume = 50;
    driver_play_tone(740, 18);
    assert(state.muted && state.stream.write - state.stream.read == state.stream.prebuffer_frames);
    assert(state.producer_waits == 0);
    i2s_event_data_t event = {dma, sizeof(dma)};
    unsigned peak = 0, frame = 0;
    while (state.stream.read != state.stream.write) {
        assert(frame < RG_AUDIO_QUEUE_LENGTH);
        time_us += state.dma_interval_us;
        i2s_refill_on_sent(NULL, &event, NULL);
        for (unsigned i = 0; i < BUFFER_FRAMES; ++i, ++frame) {
            int value = dma[i].left;
            assert(value == dma[i].right);
            if (!frame || frame >= 575) assert(value == 0);
            unsigned magnitude = value < 0 ? -value : value;
            peak = RG_MAX(peak, magnitude);
        }
    }
    assert(peak > 3000 && peak <= 4250);
    reset(0);
    state.output_enabled = true;
    submit(RG_AUDIO_QUEUE_LENGTH, RG_AUDIO_QUEUE_LENGTH);
    driver_play_tone(1060, 32);
    assert(state.stream.write == RG_AUDIO_QUEUE_LENGTH && state.producer_waits == 0);
    eof(BUFFER_FRAMES);
    puts("PASS: menu tone while muted, zero volume, wrap and full queue");
}

int main(void) {
    test_menu_tone();
    // At 32 kHz the two board profiles have 4 ms and 6 ms EOF intervals.
    // Alternate long/short game frames starting with only a quarter frame.
    reset(UINT32_MAX - 255);
    submit(133, 133);
    unsigned game_frame = 1;
    const unsigned warmup = (state.stream.prebuffer_frames - 1) / BUFFER_FRAMES;
    for (unsigned block = 1; block <= 3000000 / state.dma_interval_us; ++block) {
        while (game_frame * 1000000 / 60 + (game_frame > 1 && game_frame % 2 ? 12000 : 0)
               <= block * state.dma_interval_us) {
            unsigned samples = game_frame * 32000 / 60 - (game_frame - 1) * 32000 / 60;
            submit(samples, samples);
            ++game_frame;
        }
        eof(block <= warmup ? 0 : BUFFER_FRAMES);
    }
    assert(state.dma_gap_events == 0 && state.dma_silence_frames == 0 && state.dma_late_events == 0);
    if (BUFFER_FRAMES == 192) {
        puts("PASS: 192-frame DMA, cold start and alternating producer delays");
        return 0;
    }

    reset(UINT32_MAX - 99);
    eof(0);
    submit(200, 200);
    eof(0);
    submit(824, 824);
    for (unsigned block = 0; block < 8; ++block) eof(128);
    eof(0);
    assert(state.dma_gap_events == 1 && state.dma_late_events == 0);
    assert(state.dma_silence_frames == 128);
    submit(126, 126);
    eof(0);
    submit(898, 898);
    time_us += 7000;
    for (unsigned block = 0; block < 8; ++block) eof(128);
    assert(consumed == produced && wakes == 0 && state.dma_late_events == 1);

    // A single NTSC frame can arrive well before the next one. Rebuild
    // enough headroom to avoid another gap on a late second frame.
    reset(0);
    submit(1024, 1024);
    for (unsigned block = 0; block < 8; ++block) eof(128);
    eof(0);
    assert(state.dma_gap_events == 1);
    submit(533, 533);
    for (unsigned block = 0; block < 4; ++block) eof(0);
    submit(534, 534);
    for (unsigned block = 0; block < 8; ++block) eof(128);
    eof(43);
    eof(0);
    assert(state.dma_gap_events == 2 && state.dma_silence_frames == 853);

    reset(0);
    submit(240, 240);
    for (unsigned block = 0; block < 7; ++block) eof(0);
    eof(128);
    eof(112);
    assert(consumed == produced);

    reset(2016);
    submit(RG_AUDIO_QUEUE_LENGTH, RG_AUDIO_QUEUE_LENGTH);
    submit(1, 0);
    eof(128);
    submit(300, 128);
    eof(128);
    assert(state.stream.write - state.stream.read == RG_AUDIO_QUEUE_LENGTH - 128);

    // Exercise the real producer with one game frame per submission. A
    // 40 ms rendering stall must drain the reserve without losing PCM.
    reset(UINT32_MAX - 255);
    submit(RG_AUDIO_QUEUE_LENGTH, RG_AUDIO_QUEUE_LENGTH);
    current_task = tasks[0].handle;
    for (unsigned frame = 1; frame <= 180; ++frame) {
        unsigned count = frame * 32000 / 60 - (frame - 1) * 32000 / 60;
        rg_audio_frame_t input[534];
        for (unsigned i = 0; i < count; ++i)
            input[i] = sample(produced + i);
        if (frame == 90)
            for (unsigned block = 0; block < 10; ++block) eof(128);
        unsigned before = wakes, start = time_us;
        assert(driver_submit(input, count));
        produced += count;
        assert(wakes - before <= 1 && state.stream.space_needed == 0);
        if (frame < 90 || frame > 93)
            assert(time_us - start == 16000 || time_us - start == 20000);
        assert(state.stream.write - state.stream.read == produced - consumed);
    }
    assert(time_us == 3000000 && main_audio_wait_us == 2960000);
    assert(wakes == state.producer_waits && state.dma_silence_frames == 0 && state.dma_gap_events == 0);
    timeout = true;
    assert(!driver_submit(ring, 1) && state.write_errors == 1 && state.stream.space_needed == 0);
    timeout = false;
    eof(128);
    assert(wakes == state.producer_waits - 1);

    // A non-unity submission crosses the ring boundary and requires several
    // gain blocks. The producer should still sleep only once.
    reset(2016);
    submit(RG_AUDIO_QUEUE_LENGTH, RG_AUDIO_QUEUE_LENGTH);
    rg_audio_frame_t input[640];
    for (unsigned i = 0; i < 640; ++i)
        input[i] = (rg_audio_frame_t){1000, -1000};
    state.volume = 50;
    state.ramp_gain = state.ramp_target = 12800;
    assert(driver_submit(input, 640));
    assert(wakes == 1 && state.producer_waits == 1 && consumed == 640);
    for (unsigned i = 0; i < 640; ++i) {
        const rg_audio_frame_t out = ring[(2016 + i) % RG_AUDIO_QUEUE_LENGTH];
        assert(out.left == 500 && out.right == -500);
    }

    state.i2s_tx = &state;
    state.i2s_started = true;
    i2s_open_request_t request = {.sample_rate=44100};
    reconfigure_dma_stream(&request);
    assert(request.result == ESP_OK && state.i2s_started && state.dma_interval_us == 2902 && clock_stage == 4);
    assert(state.stream.prebuffer_frames == 1024);
    request.sample_rate = 1000;
    clock_stage = 0;
    reconfigure_dma_stream(&request);
    assert(request.result == ESP_ERR_INVALID_ARG && state.i2s_started && state.dma_interval_us == 2902 && clock_stage == 4);

    main_audio_wait_us = UINT32_MAX - 7999;
    const uint32_t frame_start = rg_system_get_audio_wait_time();
    current_task = (void *)2;
    rg_system_record_audio_wait(4000);
    assert(rg_system_get_frame_work(18000, frame_start) == 18000);
    current_task = tasks[0].handle;
    rg_system_record_audio_wait(13000);
    assert(rg_system_get_audio_wait_time() == 5000);
    assert(rg_system_get_frame_work(18000, frame_start) == 5000);
    assert(rg_system_get_frame_work(1000, frame_start) == 0);
    puts("PASS: P4X FIFO, 60 FPS pacing, 40 ms stall, starvation recovery, short sounds and clock restart");
}
'''

with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    src, exe = path / 'p4x-audio.c', path / 'p4x-audio.exe'
    src.write_text(harness)
    compiler = [args.cc, 'cc'] if Path(args.cc).stem.lower() == 'zig' else [args.cc]
    for frames in (128, 192):
        subprocess.run([*compiler, '-std=c11', '-O2', '-UNDEBUG', f'-DBUFFER_FRAMES={frames}',
                        '-I', str(driver), '-I', str(driver.parents[1]), str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
