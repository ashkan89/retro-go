#include "rg_system.h"
#include "rg_audio.h"

#if RG_AUDIO_USE_INT_DAC || RG_AUDIO_USE_EXT_DAC

#ifndef RG_AUDIO_USE_INT_DAC
#define RG_AUDIO_USE_INT_DAC 0
#endif
#ifndef RG_AUDIO_USE_EXT_DAC
#define RG_AUDIO_USE_EXT_DAC 0
#endif
#ifndef RG_AUDIO_I2S_DMA_REFILL
#if CONFIG_IDF_TARGET_ESP32S3 && !CONFIG_FREERTOS_UNICORE && RG_AUDIO_USE_EXT_DAC && !RG_AUDIO_USE_INT_DAC && \
    CONFIG_I2S_ISR_IRAM_SAFE && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
// Older S3 board definitions opt in through sdkconfig on current IDF.
#define RG_AUDIO_I2S_DMA_REFILL 1
#else
#define RG_AUDIO_I2S_DMA_REFILL 0
#endif
#endif

#include <stdlib.h>
#include <string.h>
#if RG_AUDIO_I2S_DMA_REFILL
#include <esp_timer.h>
#endif

#ifndef ESP_PLATFORM
#error "I2S support can only be built inside esp-idf!"
#elif !CONFIG_IDF_TARGET_ESP32 && RG_AUDIO_USE_INT_DAC
#error "Your chip has no DAC! Please set RG_AUDIO_USE_INT_DAC to 0 in your target file."
#endif

#if RG_AUDIO_USE_HEADPHONE_JACK
#if !RG_AUDIO_USE_EXT_DAC
#error "RG_AUDIO_USE_HEADPHONE_JACK requires RG_AUDIO_USE_EXT_DAC, the headphone DAC shares the I2S bus."
#elif RG_AUDIO_USE_INT_DAC
#error "RG_AUDIO_USE_HEADPHONE_JACK cannot be combined with RG_AUDIO_USE_INT_DAC (ambiguous sink names)."
#elif !defined(RG_GPIO_SND_AMP_ENABLE)
#error "RG_AUDIO_USE_HEADPHONE_JACK requires RG_GPIO_SND_AMP_ENABLE, the speaker amp must be shut down."
#endif
#endif

#include <driver/gpio.h>
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 0, 0) || \
    (RG_AUDIO_USE_INT_DAC && ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 1, 0))
// The continuous DAC driver first shipped in 5.1. A firmware image must use
// the same generation of I2S driver for both sinks.
#define RG_I2S_LEGACY 1
#include <driver/i2s.h>
#else
#define RG_I2S_LEGACY 0
#if RG_AUDIO_USE_EXT_DAC
#include <driver/i2s_std.h>
#endif
#if RG_AUDIO_USE_INT_DAC
#include <driver/dac_continuous.h>
#endif
#endif
#include <esp_intr_alloc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#if (CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S3) && !CONFIG_FREERTOS_UNICORE
#include <esp_ipc.h>
#define RG_I2S_PIN_IRQ 1
#endif
#ifndef RG_TASK_AFFINITY_AUDIO_IRQ
#if RG_AUDIO_I2S_DMA_REFILL
#define RG_TASK_AFFINITY_AUDIO_IRQ 0
#else
#define RG_TASK_AFFINITY_AUDIO_IRQ RG_TASK_AFFINITY_AUDIO
#endif
#endif

// Speaker amplifier shutdown pin (MAX98357A SD_MODE and friends). Active high unless inverted.
#ifdef RG_GPIO_SND_AMP_ENABLE_INVERT
#define AMP_ON 0
#define AMP_OFF 1
#else
#define AMP_ON 1
#define AMP_OFF 0
#endif

// Headphone path enable pin (PCM5102A XSMT or a headphone amp shutdown). Active high unless inverted.
#ifdef RG_GPIO_SND_HP_ENABLE_INVERT
#define HP_ON 0
#define HP_OFF 1
#else
#define HP_ON 1
#define HP_OFF 0
#endif

// Devices 1-3 all drive the same external I2S bus, they differ only in where the analog
// signal is allowed to leave the board. Device 0 is the ESP32's built-in DAC.
#define DEVICE_INT_DAC 0
#define DEVICE_EXT_AUTO 1
#define DEVICE_EXT_SPEAKER 2
#define DEVICE_EXT_HEADPHONES 3
#define DEVICE_IS_EXTERNAL(dev) ((dev) >= DEVICE_EXT_AUTO && (dev) <= DEVICE_EXT_HEADPHONES)

#ifndef RG_AUDIO_DMA_BUFFER_COUNT
#define RG_AUDIO_DMA_BUFFER_COUNT (RG_AUDIO_I2S_DMA_REFILL ? 8 : 4)
#endif
#ifndef RG_AUDIO_DMA_BUFFER_LENGTH
#define RG_AUDIO_DMA_BUFFER_LENGTH (RG_AUDIO_I2S_DMA_REFILL ? 192 : 180)
#endif
#ifndef RG_AUDIO_I2S_INTR_FLAGS
#define RG_AUDIO_I2S_INTR_FLAGS (RG_AUDIO_I2S_DMA_REFILL ? ESP_INTR_FLAG_LEVEL2 : 0)
#endif
#ifndef RG_AUDIO_QUEUE_LENGTH
#define RG_AUDIO_QUEUE_LENGTH (RG_AUDIO_I2S_DMA_REFILL ? 2048 : 1536)
#endif
#ifndef RG_AUDIO_VOLUME_RAMP_MS
#define RG_AUDIO_VOLUME_RAMP_MS (RG_AUDIO_I2S_DMA_REFILL ? 5 : 0)
#endif

#ifndef RG_AUDIO_TASK_STACK_SIZE
#define RG_AUDIO_TASK_STACK_SIZE (4 * 1024)
#endif

#ifndef RG_AUDIO_TASK_PRIORITY
#define RG_AUDIO_TASK_PRIORITY RG_TASK_PRIORITY_9
#endif

#ifndef RG_AUDIO_I2S_WRITE_TIMEOUT_MS
#define RG_AUDIO_I2S_WRITE_TIMEOUT_MS 100
#endif

#if CONFIG_IDF_TARGET_ESP32P4 && defined(RG_AUDIO_EMULATOR_BUFFER)
// Keep more of the queued PCM available to the refill callback while
// gpSP translates a new scene. Shorten the hardware pipeline accordingly.
#undef RG_AUDIO_QUEUE_LENGTH
#define RG_AUDIO_QUEUE_LENGTH 4096
#define DMA_BUFFER_COUNT 4
#define DMA_BUFFER_LEN 128
#else
#define DMA_BUFFER_COUNT RG_AUDIO_DMA_BUFFER_COUNT
#define DMA_BUFFER_LEN RG_AUDIO_DMA_BUFFER_LENGTH
#endif
#if RG_AUDIO_USE_INT_DAC && !RG_I2S_LEGACY
#define DAC_CHANNEL_COUNT (RG_AUDIO_USE_INT_DAC == 3 ? 2 : 1)
#endif

#if RG_AUDIO_QUEUE_LENGTH < RG_AUDIO_DMA_BUFFER_LENGTH
#error "The audio queue must hold at least one complete DMA buffer."
#endif

#if RG_AUDIO_I2S_DMA_REFILL
#if RG_I2S_LEGACY || !RG_I2S_PIN_IRQ || !RG_AUDIO_USE_EXT_DAC || RG_AUDIO_USE_INT_DAC || !CONFIG_I2S_ISR_IRAM_SAFE
#error "DMA refill requires the dual-core cache-safe standard I2S transmitter"
#endif
#if !CONFIG_FREERTOS_IN_IRAM || !CONFIG_ESP_TIMER_IN_IRAM || !CONFIG_GDMA_ISR_HANDLER_IN_IRAM
#error "I2S DMA refill requires the FreeRTOS, timer and GDMA interrupt paths in IRAM"
#endif
_Static_assert(RG_AUDIO_QUEUE_LENGTH >= DMA_BUFFER_LEN * DMA_BUFFER_COUNT &&
               RG_AUDIO_QUEUE_LENGTH >= 2 * DMA_BUFFER_LEN, "I2S DMA queue is too small");
#include "i2s_dma_stream.h"
#endif

#if RG_AUDIO_I2S_DMA_REFILL
static DRAM_ATTR StaticSemaphore_t queue_space_storage;
#endif
static DRAM_ATTR struct {
    const char *last_error;
    int device;
    volatile int volume;
    volatile bool muted;
    volatile rg_audio_route_t route;
    bool jack_present;
    bool jack_candidate;
    int64_t jack_changed_at;
    SemaphoreHandle_t queue_space;
#if RG_AUDIO_I2S_DMA_REFILL
    i2s_dma_stream_t stream;
    bool i2s_started;
    uint32_t dma_interval_us, last_dma_eof, dma_late_events, dma_silence_frames;
#if RG_AUDIO_USE_HEADPHONE_JACK && defined(RG_GPIO_SND_HP_DETECT)
    TaskHandle_t task;
    SemaphoreHandle_t task_stopped;
#endif
#else
    rg_audio_frame_t *queue;
    size_t queue_read;
    size_t queue_write;
    size_t queue_count;
    TaskHandle_t task;
    SemaphoreHandle_t task_stopped;
    volatile bool running;
    uint32_t dma_capacity_us;
    int64_t last_dma_write;
#endif
#if !RG_I2S_LEGACY
    #if !RG_AUDIO_I2S_DMA_REFILL
    SemaphoreHandle_t dma_lock;
    #endif
    #if RG_AUDIO_USE_EXT_DAC
    i2s_chan_handle_t i2s_tx;
    #endif
    #if RG_AUDIO_USE_INT_DAC
    dac_continuous_handle_t dac;
    #endif
#endif
    uint32_t write_errors;
    uint32_t producer_waits, dma_gap_events, dma_write_us;
#ifdef RG_PERF_PROFILE
    uint32_t queue_overruns, dma_frames;
#endif
    int sample_rate;
#if RG_AUDIO_VOLUME_RAMP_MS
    int ramp_gain, ramp_target, ramp_step, ramp_remaining;
    volatile bool output_enabled;
#endif
#if !RG_AUDIO_I2S_DMA_REFILL && CONFIG_IDF_TARGET_ESP32P4 && (RG_AUDIO_TIMING_DIAGNOSTICS || defined(RG_AUDIO_TIMING_PROFILE))
    int64_t dma_deadline, diagnostic_time, maximum_gap;
    uint32_t late_writes;
#endif
} state;
#if !RG_AUDIO_I2S_DMA_REFILL
static portMUX_TYPE queue_lock = portMUX_INITIALIZER_UNLOCKED;
#endif

static bool write_frames(const rg_audio_frame_t *frames, size_t count);

#if RG_AUDIO_USE_EXT_DAC && !RG_I2S_LEGACY
#if RG_AUDIO_I2S_DMA_REFILL
static bool IRAM_ATTR i2s_refill_on_sent(i2s_chan_handle_t handle, i2s_event_data_t *event, void *context)
{
    const uint32_t now = esp_timer_get_time();
    const size_t frames = event->size / sizeof(rg_audio_frame_t);
    // The application owns refill on EOF. ESP-IDF cleans the cache after
    // this callback and the DMA engine can reuse the completed buffer.
    const size_t copied = stream_refill(&state.stream, event->dma_buf, frames);
#ifdef RG_PERF_PROFILE
    // The EOF callback is the sole writer. Count samples handed to DMA
    // separately from the silence used to pad a short refill.
    const uint32_t played = __atomic_load_n(&state.dma_frames, __ATOMIC_RELAXED);
    __atomic_store_n(&state.dma_frames, played + copied, __ATOMIC_RELAXED);
#endif
    // Only this ISR writes these counters. Relaxed loads/stores keep snapshots
    // atomic without calling the Xtensa atomic read-modify-write helpers.
    if (state.stream.played && copied < frames)
    {
        const uint32_t silence = __atomic_load_n(&state.dma_silence_frames, __ATOMIC_RELAXED);
        __atomic_store_n(&state.dma_silence_frames, silence + frames - copied, __ATOMIC_RELAXED);
        if (!state.stream.buffering)
        {
            const uint32_t gaps = __atomic_load_n(&state.dma_gap_events, __ATOMIC_RELAXED);
            __atomic_store_n(&state.dma_gap_events, gaps + 1, __ATOMIC_RELAXED);
        }
    }
    state.stream.played |= copied != 0;
    state.stream.buffering = copied < frames;
    if (state.last_dma_eof && now - state.last_dma_eof > state.dma_interval_us + state.dma_interval_us / 2)
    {
        const uint32_t late = __atomic_load_n(&state.dma_late_events, __ATOMIC_RELAXED);
        __atomic_store_n(&state.dma_late_events, late + 1, __ATOMIC_RELAXED);
    }
    state.last_dma_eof = now;
    const uint32_t elapsed = (uint32_t)esp_timer_get_time() - now;
    const uint32_t total = __atomic_load_n(&state.dma_write_us, __ATOMIC_RELAXED);
    __atomic_store_n(&state.dma_write_us, total + elapsed, __ATOMIC_RELAXED);

    BaseType_t wake = pdFALSE;
    const uint32_t needed = __atomic_load_n(&state.stream.space_needed, __ATOMIC_SEQ_CST);
    if (copied && needed && stream_space(&state.stream) >= needed)
    {
        __atomic_store_n(&state.stream.space_needed, 0, __ATOMIC_RELAXED);
        xSemaphoreGiveFromISR(state.queue_space, &wake);
    }
    return wake == pdTRUE;
}
#endif

static i2s_std_clk_config_t i2s_clock_config(int sample_rate)
{
    i2s_std_clk_config_t clock = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
#if CONFIG_IDF_TARGET_ESP32
    clock.clk_src = I2S_CLK_SRC_APLL;
#elif CONFIG_IDF_TARGET_ESP32P4 && CONFIG_ESP32P4_REV_MIN_FULL >= 300
    clock.clk_src = I2S_CLK_SRC_PLL_160M;
#endif
    return clock;
}

static esp_err_t open_i2s(int sample_rate)
{
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = DMA_BUFFER_COUNT;
    channel.dma_frame_num = DMA_BUFFER_LEN;
    channel.auto_clear = !RG_AUDIO_I2S_DMA_REFILL;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
    channel.intr_priority = __builtin_ffs((RG_AUDIO_I2S_INTR_FLAGS & ESP_INTR_FLAG_LEVELMASK) >> 1);
#endif
    i2s_chan_handle_t tx;
    esp_err_t result = i2s_new_channel(&channel, &tx, NULL);
    if (result != ESP_OK)
        return result;

    const i2s_std_config_t config = {
        .clk_cfg = i2s_clock_config(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = RG_GPIO_SND_I2S_BCK,
            .ws = RG_GPIO_SND_I2S_WS,
            .dout = RG_GPIO_SND_I2S_DATA,
            .din = I2S_GPIO_UNUSED,
        },
    };
    result = i2s_channel_init_std_mode(tx, &config);
#if RG_AUDIO_I2S_DMA_REFILL
    if (result == ESP_OK)
    {
        const i2s_event_callbacks_t callbacks = {.on_sent = i2s_refill_on_sent};
        result = i2s_channel_register_event_callback(tx, &callbacks, NULL);
    }
#else
    if (result == ESP_OK)
        result = i2s_channel_enable(tx);
#endif
    if (result == ESP_OK)
        state.i2s_tx = tx;
    else
        i2s_del_channel(tx);
    return result;
}
#endif

#if RG_AUDIO_USE_INT_DAC && !RG_I2S_LEGACY
static esp_err_t open_dac(int sample_rate)
{
    const dac_continuous_config_t config = {
        .chan_mask = RG_AUDIO_USE_INT_DAC,
        .desc_num = DMA_BUFFER_COUNT,
        .buf_size = DMA_BUFFER_LEN * DAC_CHANNEL_COUNT * sizeof(uint16_t),
        .freq_hz = sample_rate,
        // The default clock cannot reach rates below about 19.6 kHz.
        .clk_src = sample_rate < 20000 ? DAC_DIGI_CLK_SRC_APLL : DAC_DIGI_CLK_SRC_DEFAULT,
        .chan_mode = DAC_CHANNEL_COUNT == 2 ? DAC_CHANNEL_MODE_ALTER : DAC_CHANNEL_MODE_SIMUL,
    };
    dac_continuous_handle_t dac;
    esp_err_t result = dac_continuous_new_channels(&config, &dac);
    if (result != ESP_OK)
        return result;

    result = dac_continuous_enable(dac);
    if (result == ESP_OK)
        state.dac = dac;
    else
        dac_continuous_del_channels(dac);
    return result;
}

static void close_dac(void)
{
    if (state.dac)
    {
        dac_continuous_disable(state.dac);
        dac_continuous_del_channels(state.dac);
        state.dac = NULL;
    }
}
#endif

static esp_err_t open_output(int sample_rate)
{
#if RG_I2S_LEGACY
    const bool internal = state.device == DEVICE_INT_DAC;
    i2s_mode_t mode = I2S_MODE_MASTER | I2S_MODE_TX;
    #if RG_AUDIO_USE_INT_DAC
    if (internal)
        mode |= I2S_MODE_DAC_BUILT_IN;
    #endif
    esp_err_t result = i2s_driver_install(I2S_NUM_0, &(i2s_config_t){
        .mode = mode,
        .sample_rate = sample_rate,
        .bits_per_sample = 16,
        .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
        .communication_format = internal ? I2S_COMM_FORMAT_STAND_MSB : I2S_COMM_FORMAT_STAND_I2S,
        .intr_alloc_flags = RG_AUDIO_I2S_INTR_FLAGS,
        .dma_buf_count = DMA_BUFFER_COUNT,
        .dma_buf_len = DMA_BUFFER_LEN,
        .tx_desc_auto_clear = true,
#if CONFIG_IDF_TARGET_ESP32
        .use_apll = !internal,
#endif
    }, 0, NULL);
    if (result != ESP_OK)
        return result;

#if RG_AUDIO_USE_INT_DAC
    if (internal)
        result = i2s_set_dac_mode(RG_AUDIO_USE_INT_DAC);
#endif
#if RG_AUDIO_USE_EXT_DAC
    if (!internal)
        result = i2s_set_pin(I2S_NUM_0, &(i2s_pin_config_t){
            .mck_io_num = GPIO_NUM_NC,
            .bck_io_num = RG_GPIO_SND_I2S_BCK,
            .ws_io_num = RG_GPIO_SND_I2S_WS,
            .data_out_num = RG_GPIO_SND_I2S_DATA,
            .data_in_num = GPIO_NUM_NC,
        });
#endif
    if (result != ESP_OK)
        i2s_driver_uninstall(I2S_NUM_0);
    return result;
#else
    #if RG_AUDIO_USE_INT_DAC
    if (state.device == DEVICE_INT_DAC)
        return open_dac(sample_rate);
    #endif
    #if RG_AUDIO_USE_EXT_DAC
    return open_i2s(sample_rate);
    #else
    return ESP_ERR_NOT_SUPPORTED;
    #endif
#endif
}

static void close_output_on_core(void *arg)
{
#if RG_I2S_LEGACY
    i2s_driver_uninstall(I2S_NUM_0);
    #if RG_AUDIO_USE_INT_DAC
    if (state.device == DEVICE_INT_DAC)
        i2s_set_dac_mode(I2S_DAC_CHANNEL_DISABLE);
    #endif
#else
    #if RG_AUDIO_USE_INT_DAC
    close_dac();
    #endif
    #if RG_AUDIO_USE_EXT_DAC
    if (state.i2s_tx)
    {
#if RG_AUDIO_I2S_DMA_REFILL
        if (state.i2s_started)
            i2s_channel_disable(state.i2s_tx);
        state.i2s_started = false;
#else
        i2s_channel_disable(state.i2s_tx);
#endif
        i2s_del_channel(state.i2s_tx);
        state.i2s_tx = NULL;
    }
    #endif
#endif
}

#if RG_I2S_PIN_IRQ
// Allocate the I2S DMA interrupt on the configured core.
typedef struct
{
    int sample_rate;
    esp_err_t result;
} i2s_open_request_t;

static int i2s_irq_core;

static void open_output_on_core(void *arg)
{
    i2s_open_request_t *request = arg;
    i2s_irq_core = xPortGetCoreID();
    request->result = open_output(request->sample_rate);
}
#endif

static esp_err_t start_output(int sample_rate)
{
    if (sample_rate <= 0)
        return ESP_ERR_INVALID_ARG;

#if RG_I2S_PIN_IRQ
    i2s_open_request_t request = {.sample_rate = sample_rate};
    if (RG_TASK_AFFINITY_AUDIO_IRQ != tskNO_AFFINITY && RG_TASK_AFFINITY_AUDIO_IRQ != xPortGetCoreID())
    {
        const esp_err_t result = esp_ipc_call_blocking(RG_TASK_AFFINITY_AUDIO_IRQ, open_output_on_core, &request);
        if (result != ESP_OK)
            return result;
    }
    else
        open_output_on_core(&request);
    return request.result;
#else
    return open_output(sample_rate);
#endif
}

static void stop_output(void)
{
#if RG_I2S_PIN_IRQ
    if (i2s_irq_core == xPortGetCoreID() ||
        esp_ipc_call_blocking(i2s_irq_core, close_output_on_core, NULL) != ESP_OK)
#endif
        close_output_on_core(NULL);
}

static void set_timing_rate(int sampleRate)
{
#if RG_AUDIO_I2S_DMA_REFILL
    state.dma_interval_us = sampleRate > 0 ? DMA_BUFFER_LEN * 1000000U / sampleRate : 0;
#else
    const unsigned capacity = sampleRate > 0 ? DMA_BUFFER_LEN * DMA_BUFFER_COUNT * 1000000ULL / sampleRate : 0;
    __atomic_store_n(&state.dma_capacity_us, capacity, __ATOMIC_RELAXED);
#endif
    __atomic_store_n(&state.sample_rate, sampleRate, __ATOMIC_RELAXED);
}

// Drive the two analog output stages from the current route and mute state. Exactly one of
// them is ever enabled, so the speaker can't keep playing into the room while someone is
// wearing headphones, and the headphone amp isn't left running into an empty jack.
static void apply_route(void)
{
    // A board with no enable pins at all (amplifier hardwired on) has nothing to do here
    bool headphones = state.route == RG_AUDIO_ROUTE_HEADPHONES;
    bool audible = !state.muted;
#if RG_AUDIO_VOLUME_RAMP_MS
    // Software mute keeps the selected amplifier powered. Repeated SD_MODE /
    // XSMT transitions at menu entry/exit produce clicks on external DACs.
    audible = state.output_enabled;
#endif
    (void)headphones, (void)audible;

    #ifdef RG_GPIO_SND_AMP_ENABLE
    gpio_set_level(RG_GPIO_SND_AMP_ENABLE, (audible && !headphones) ? AMP_ON : AMP_OFF);
    #endif
    #ifdef RG_GPIO_SND_HP_ENABLE
    gpio_set_level(RG_GPIO_SND_HP_ENABLE, (audible && headphones) ? HP_ON : HP_OFF);
    #endif
}

static void resolve_route(void)
{
    if (state.device == DEVICE_EXT_HEADPHONES)
        state.route = RG_AUDIO_ROUTE_HEADPHONES;
    else if (state.device == DEVICE_EXT_AUTO && state.jack_present)
        state.route = RG_AUDIO_ROUTE_HEADPHONES;
    else
        state.route = RG_AUDIO_ROUTE_SPEAKER;
}

#if RG_AUDIO_USE_HEADPHONE_JACK
static bool read_jack(void)
{
#ifdef RG_GPIO_SND_HP_DETECT
    return gpio_get_level(RG_GPIO_SND_HP_DETECT) == RG_GPIO_SND_HP_DETECT_LEVEL;
#else
    return false; // Manual headphone selection; Auto stays on the speaker.
#endif
}

// The detect line is a mechanical contact, it chatters for tens of milliseconds while a plug
// slides in. Acting on the first edge would flap the amplifiers audibly, so a new state has to
// hold for the full debounce window. Timestamps rather than sample counts because this is
// called from the writer task, whose wake-up rate follows the audio load.
static void poll_jack(void)
{
    bool inserted = read_jack();
    int64_t now = rg_system_timer();

    if (inserted != state.jack_candidate)
    {
        state.jack_candidate = inserted;
        state.jack_changed_at = now;
        return;
    }

    if (inserted == state.jack_present)
        return;
    if (now - state.jack_changed_at < RG_AUDIO_HP_DEBOUNCE_MS * 1000)
        return;

    state.jack_present = inserted;
    RG_LOGI("Headphone jack %s\n", inserted ? "connected" : "disconnected");

    if (state.device == DEVICE_EXT_AUTO)
    {
        resolve_route();
        apply_route();
    }
}
#endif

#if !RG_AUDIO_I2S_DMA_REFILL
static void audio_task(void *arg)
{
    rg_audio_frame_t frames[DMA_BUFFER_LEN];

    while (true)
    {
        // A timed wait so the jack is still sampled while nothing is being played, otherwise
        // plugging in during a quiet moment wouldn't be noticed until audio resumed.
        #if RG_AUDIO_USE_HEADPHONE_JACK
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RG_AUDIO_HP_POLL_INTERVAL_MS));
        poll_jack();
        #else
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        #endif

        while (true)
        {
            size_t count = 0;
            bool running;
            bool wake_producer = false;

            portENTER_CRITICAL(&queue_lock);
            running = state.running;
            // Commit complete DMA buffers so auto-clear cannot interrupt a
            // partially written block when producers submit small chunks.
            if (running && state.queue_count >= RG_COUNT(frames))
            {
                wake_producer = state.queue_count == RG_AUDIO_QUEUE_LENGTH;
                count = RG_COUNT(frames);
                size_t first = RG_MIN(count, RG_AUDIO_QUEUE_LENGTH - state.queue_read);
                memcpy(frames, &state.queue[state.queue_read], first * sizeof(*frames));
                if (first < count)
                    memcpy(frames + first, state.queue, (count - first) * sizeof(*frames));
                state.queue_read = (state.queue_read + count) % RG_AUDIO_QUEUE_LENGTH;
                state.queue_count -= count;
            }
            else if (!running)
            {
                state.queue_count = 0;
            }
            portEXIT_CRITICAL(&queue_lock);

            if (!running)
                goto stopped;
            if (!count)
                break;

            // rg_audio_submit serializes producers with the device mutex, so
            // only a full queue can leave a submitter waiting for space.
            // The writer itself remains the only task
            // allowed to block on I2S DMA.
            if (wake_producer)
                xSemaphoreGive(state.queue_space);
            if (!write_frames(frames, count))
                __atomic_fetch_add(&state.write_errors, 1, __ATOMIC_RELAXED);
        }
    }

stopped:
    xSemaphoreGive(state.queue_space);
    xSemaphoreGive(state.task_stopped);
    vTaskDelete(NULL);
}

static bool start_audio_task(void)
{
    state.queue = heap_caps_malloc(RG_AUDIO_QUEUE_LENGTH * sizeof(*state.queue),
                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    state.queue_space = xSemaphoreCreateBinary();
    state.task_stopped = xSemaphoreCreateBinary();
    if (!state.queue || !state.queue_space || !state.task_stopped)
    {
        state.last_error = "Unable to allocate the real-time audio queue";
        goto fail;
    }

    state.queue_read = 0;
    state.queue_write = 0;
    state.queue_count = 0;
    state.write_errors = 0;
    state.producer_waits = state.dma_gap_events = state.dma_write_us = 0;
    state.last_dma_write = 0;
    state.running = true;

    BaseType_t result = xTaskCreatePinnedToCore(
        audio_task, "rg_audio", RG_AUDIO_TASK_STACK_SIZE, NULL,
        RG_AUDIO_TASK_PRIORITY, &state.task, RG_TASK_AFFINITY_AUDIO);
    if (result != pdPASS)
    {
        state.last_error = "Unable to create the real-time audio task";
        state.running = false;
        goto fail;
    }

    RG_LOGI("I2S queue ready. frames=%d, task_priority=%d, core=%d\n",
            RG_AUDIO_QUEUE_LENGTH, RG_AUDIO_TASK_PRIORITY, RG_TASK_AFFINITY_AUDIO);
    return true;

fail:
    if (state.queue)
        free(state.queue);
    if (state.queue_space)
        vSemaphoreDelete(state.queue_space);
    if (state.task_stopped)
        vSemaphoreDelete(state.task_stopped);
    state.queue = NULL;
    state.queue_space = NULL;
    state.task_stopped = NULL;
    state.task = NULL;
    return false;
}

static void stop_audio_task(void)
{
    if (!state.task)
        return;

    portENTER_CRITICAL(&queue_lock);
    state.running = false;
    portEXIT_CRITICAL(&queue_lock);

    xTaskNotifyGive(state.task);
    xSemaphoreGive(state.queue_space);
    xSemaphoreTake(state.task_stopped, portMAX_DELAY);

    if (state.write_errors)
        RG_LOGW("I2S writer stopped with %lu submission error(s).\n",
                (unsigned long)state.write_errors);

    state.task = NULL;
    vSemaphoreDelete(state.queue_space);
    vSemaphoreDelete(state.task_stopped);
    free(state.queue);
    state.queue = NULL;
    state.queue_space = NULL;
    state.task_stopped = NULL;
}
#else
#if RG_AUDIO_USE_HEADPHONE_JACK && defined(RG_GPIO_SND_HP_DETECT)
static void jack_task(void *arg)
{
    while (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RG_AUDIO_HP_POLL_INTERVAL_MS)))
        poll_jack();
    xSemaphoreGive(state.task_stopped);
    vTaskDelete(NULL);
}
#endif

static void reset_dma_stream(void)
{
    // Called before enable or with the channel stopped on its interrupt core.
    __atomic_store_n(&state.stream.read, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&state.stream.write, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&state.stream.space_needed, 0, __ATOMIC_RELAXED);
    state.stream.buffering = true;
    state.stream.played = false;
    // Cover two 60 Hz frames at startup and after a gap. Cap the reserve
    // so even high playback speeds leave space for the next submission.
    state.stream.prebuffer_frames = RG_MIN(RG_AUDIO_QUEUE_LENGTH / 2,
                                           RG_MAX(2 * DMA_BUFFER_LEN, state.sample_rate / 30));
#if CONFIG_IDF_TARGET_ESP32P4 && defined(RG_AUDIO_EMULATOR_BUFFER)
    state.stream.prebuffer_frames = RG_AUDIO_QUEUE_LENGTH / 2;
#endif
    state.stream.buffer_wait = 0;
    state.last_dma_eof = 0;
}

static void stop_dma_stream(void)
{
#if RG_AUDIO_USE_HEADPHONE_JACK && defined(RG_GPIO_SND_HP_DETECT)
    if (state.task)
    {
        xTaskNotifyGive(state.task);
        xSemaphoreTake(state.task_stopped, portMAX_DELAY);
        state.task = NULL;
    }
    if (state.task_stopped)
        vSemaphoreDelete(state.task_stopped);
    state.task_stopped = NULL;
#endif
    if (state.queue_space)
        vSemaphoreDelete(state.queue_space);
    free(state.stream.frames);
    state.queue_space = NULL;
    state.stream.frames = NULL;
}

static bool start_dma_stream(void)
{
    state.stream.frames = heap_caps_malloc(RG_AUDIO_QUEUE_LENGTH * sizeof(rg_audio_frame_t),
                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    state.queue_space = xSemaphoreCreateBinaryStatic(&queue_space_storage);
    if (!state.stream.frames || !state.queue_space)
    {
        state.last_error = "Unable to allocate the I2S DMA stream queue";
        return false;
    }
#if RG_AUDIO_USE_HEADPHONE_JACK && defined(RG_GPIO_SND_HP_DETECT)
    state.task_stopped = xSemaphoreCreateBinary();
    if (!state.task_stopped || xTaskCreatePinnedToCore(jack_task, "rg_audio_jack", 3072, NULL,
        RG_TASK_PRIORITY_5, &state.task, RG_TASK_AFFINITY_AUDIO) != pdPASS)
    {
        state.last_error = "Unable to start headphone detection";
        return false;
    }
#endif

    reset_dma_stream();
    state.write_errors = state.producer_waits = state.dma_gap_events = state.dma_write_us = 0;
    state.dma_late_events = state.dma_silence_frames = 0;
    const esp_err_t result = i2s_channel_enable(state.i2s_tx);
    state.i2s_started = result == ESP_OK;
    if (!state.i2s_started)
        state.last_error = esp_err_to_name(result);
    else
        RG_LOGI("I2S DMA refill on core %d, %d x %d frames, %d queued frames\n",
                i2s_irq_core, DMA_BUFFER_COUNT, DMA_BUFFER_LEN, RG_AUDIO_QUEUE_LENGTH);
    return state.i2s_started;
}
#endif

static bool driver_init(int device, int sample_rate)
{
    state.last_error = NULL;
    state.device = device;
    set_timing_rate(sample_rate);
#if RG_AUDIO_VOLUME_RAMP_MS
    state.ramp_gain = state.ramp_target = state.ramp_step = state.ramp_remaining = 0;
    state.output_enabled = true;
#endif
#if !RG_AUDIO_I2S_DMA_REFILL && CONFIG_IDF_TARGET_ESP32P4 && (RG_AUDIO_TIMING_DIAGNOSTICS || defined(RG_AUDIO_TIMING_PROFILE))
    state.dma_deadline = state.diagnostic_time = state.maximum_gap = 0;
    state.late_writes = 0;
#endif

    // Hold the output stages in shutdown until the I2S bus is initialized.
    #ifdef RG_GPIO_SND_AMP_ENABLE
    gpio_reset_pin(RG_GPIO_SND_AMP_ENABLE);
    gpio_set_level(RG_GPIO_SND_AMP_ENABLE, AMP_OFF);
    gpio_set_direction(RG_GPIO_SND_AMP_ENABLE, GPIO_MODE_OUTPUT);
    #endif
    #ifdef RG_GPIO_SND_HP_ENABLE
    gpio_reset_pin(RG_GPIO_SND_HP_ENABLE);
    gpio_set_level(RG_GPIO_SND_HP_ENABLE, HP_OFF);
    gpio_set_direction(RG_GPIO_SND_HP_ENABLE, GPIO_MODE_OUTPUT);
    #endif

    #if RG_AUDIO_USE_HEADPHONE_JACK
    // Pulled up and active low, so an unmodified board (nothing wired to the detect pin) reads
    // "no headphones" and keeps using its speaker.
    #ifdef RG_GPIO_SND_HP_DETECT
    gpio_reset_pin(RG_GPIO_SND_HP_DETECT);
    gpio_set_direction(RG_GPIO_SND_HP_DETECT, GPIO_MODE_INPUT);
    gpio_set_pull_mode(RG_GPIO_SND_HP_DETECT, GPIO_PULLUP_ONLY);
    rg_task_delay(20); // Let the pull-up charge the line (and any debounce capacitor) before sampling
    #endif
    state.jack_present = state.jack_candidate = read_jack();
    state.jack_changed_at = rg_system_timer();
    #endif

    resolve_route();

    if (!(RG_AUDIO_USE_INT_DAC && device == DEVICE_INT_DAC) &&
        !(RG_AUDIO_USE_EXT_DAC && DEVICE_IS_EXTERNAL(device)))
    {
        state.last_error = "This device does not support the selected DAC mode!";
        return false;
    }

    esp_err_t result = start_output(sample_rate);
    if (result != ESP_OK)
    {
        state.last_error = esp_err_to_name(result);
        return false;
    }
#if RG_AUDIO_I2S_DMA_REFILL
    if (!start_dma_stream())
    {
        stop_output();
        stop_dma_stream();
    }
#else
#if !RG_I2S_LEGACY
    state.dma_lock = xSemaphoreCreateMutex();
    if (!state.dma_lock)
    {
        state.last_error = "Unable to allocate the audio DMA lock";
        stop_output();
        return false;
    }
#endif
    if (!start_audio_task())
    {
        stop_output();
    #if !RG_I2S_LEGACY
        vSemaphoreDelete(state.dma_lock);
        state.dma_lock = NULL;
    #endif
    }
#endif

    // rg_audio_init() applies the route and mute state after startup succeeds.
    return state.last_error == NULL;
}

#if RG_AUDIO_I2S_DMA_REFILL
static void reconfigure_dma_stream(void *arg)
{
    i2s_open_request_t *request = arg;
    if (state.i2s_started)
    {
        request->result = i2s_channel_disable(state.i2s_tx);
        if (request->result != ESP_OK)
            return;
        state.i2s_started = false;
    }

    const i2s_std_clk_config_t clock = i2s_clock_config(request->sample_rate);
    request->result = i2s_channel_reconfig_std_clock(state.i2s_tx, &clock);
    if (request->result == ESP_OK)
        set_timing_rate(request->sample_rate);

    // Flush samples prepared for the previous clock and clear descriptors
    // before restart. The public audio mutex excludes the sole producer.
    reset_dma_stream();
    const size_t bytes = DMA_BUFFER_COUNT * DMA_BUFFER_LEN * sizeof(rg_audio_frame_t);
    memset(state.stream.frames, 0, bytes);
    size_t loaded = 0;
    esp_err_t restart = i2s_channel_preload_data(state.i2s_tx, state.stream.frames, bytes, &loaded);
    if (restart == ESP_OK)
        restart = loaded == bytes ? i2s_channel_enable(state.i2s_tx) : ESP_ERR_INVALID_SIZE;
    state.i2s_started = restart == ESP_OK;
    if (request->result == ESP_OK)
        request->result = restart;
}
#endif

static bool driver_set_sample_rates(int sampleRate)
{
    if (sampleRate <= 0)
        return false;

#if RG_AUDIO_I2S_DMA_REFILL
    i2s_open_request_t request = {.sample_rate = sampleRate};
    if (i2s_irq_core == xPortGetCoreID())
        reconfigure_dma_stream(&request);
    else if (esp_ipc_call_blocking(i2s_irq_core, reconfigure_dma_stream, &request) != ESP_OK)
        return false;
    return request.result == ESP_OK;
#else
#if RG_I2S_LEGACY
    esp_err_t result = i2s_set_sample_rates(I2S_NUM_0, sampleRate);
#else
    // Serialize the stop/reconfigure/start sequence with the DMA writer.
    xSemaphoreTake(state.dma_lock, portMAX_DELAY);
    esp_err_t result = ESP_ERR_NOT_SUPPORTED;
    #if RG_AUDIO_USE_INT_DAC
    if (state.device == DEVICE_INT_DAC)
    {
        const int previous_rate = __atomic_load_n(&state.sample_rate, __ATOMIC_RELAXED);
        close_dac();
        result = open_dac(sampleRate);
        if (result != ESP_OK && open_dac(previous_rate) != ESP_OK)
            RG_LOGE("Unable to restore the DAC at %d Hz\n", previous_rate);
    }
    #endif
    #if RG_AUDIO_USE_EXT_DAC
    if (DEVICE_IS_EXTERNAL(state.device))
    {
        const i2s_std_clk_config_t clock = i2s_clock_config(sampleRate);
        result = i2s_channel_disable(state.i2s_tx);
        if (result == ESP_OK)
        {
            result = i2s_channel_reconfig_std_clock(state.i2s_tx, &clock);
            esp_err_t enable_result = i2s_channel_enable(state.i2s_tx);
            if (result == ESP_OK)
                result = enable_result;
        }
    }
    #endif
#endif
    if (result == ESP_OK)
        set_timing_rate(sampleRate);
#if !RG_I2S_LEGACY
    xSemaphoreGive(state.dma_lock);
#endif
    return result == ESP_OK;
#endif
}

static bool driver_deinit(void)
{
#if RG_AUDIO_VOLUME_RAMP_MS
    state.output_enabled = false;
    apply_route();
#endif
#if RG_AUDIO_I2S_DMA_REFILL
    stop_output();
    stop_dma_stream();
#else
    stop_audio_task();
    stop_output();
#if !RG_I2S_LEGACY
    vSemaphoreDelete(state.dma_lock);
    state.dma_lock = NULL;
#endif
#endif
#if RG_AUDIO_USE_EXT_DAC
    if (DEVICE_IS_EXTERNAL(state.device))
    {
        gpio_reset_pin(RG_GPIO_SND_I2S_BCK);
        gpio_reset_pin(RG_GPIO_SND_I2S_DATA);
        gpio_reset_pin(RG_GPIO_SND_I2S_WS);
    }
#endif
    #ifdef RG_GPIO_SND_AMP_ENABLE
    gpio_reset_pin(RG_GPIO_SND_AMP_ENABLE);
    #endif
    #ifdef RG_GPIO_SND_HP_ENABLE
    gpio_reset_pin(RG_GPIO_SND_HP_ENABLE);
    #endif
    #if RG_AUDIO_USE_HEADPHONE_JACK && defined(RG_GPIO_SND_HP_DETECT)
    gpio_reset_pin(RG_GPIO_SND_HP_DETECT);
    #endif
    state.route = RG_AUDIO_ROUTE_UNKNOWN;
    return true;
}

// Retarget the analog output without touching the I2S peripheral. Only valid between the
// external-DAC devices, they share an identical bus configuration.
static bool driver_set_device(int device)
{
    if (device == state.device)
        return true;
    if (!DEVICE_IS_EXTERNAL(device) || !DEVICE_IS_EXTERNAL(state.device))
        return false;

    state.device = device;
    resolve_route();
    apply_route();
    return true;
}

static rg_audio_route_t driver_get_route(void)
{
    return state.route;
}

#if RG_AUDIO_USE_INT_DAC && !RG_I2S_LEGACY
static esp_err_t write_dac(const rg_audio_frame_t *frames, size_t count, size_t *written)
{
    if (!state.dac)
        return ESP_ERR_INVALID_STATE;

    // The volume path has already converted these samples to unsigned DAC
    // levels. ESP32 uses only the upper byte of each 16-bit DMA slot.
#if CONFIG_DAC_DMA_AUTO_16BIT_ALIGN
    uint8_t samples[DMA_BUFFER_LEN * DAC_CHANNEL_COUNT];
    const unsigned shift = 8;
#else
    uint16_t samples[DMA_BUFFER_LEN * DAC_CHANNEL_COUNT];
    const unsigned shift = 0;
#endif
    for (size_t i = 0; i < count; i++)
    {
    #if RG_AUDIO_USE_INT_DAC == 1
        samples[i] = (uint16_t)frames[i].left >> shift;
    #elif RG_AUDIO_USE_INT_DAC == 2
        samples[i] = (uint16_t)frames[i].right >> shift;
    #else
        samples[2 * i] = (uint16_t)frames[i].left >> shift;
        samples[2 * i + 1] = (uint16_t)frames[i].right >> shift;
    #endif
    }
    const size_t sample_frame_size = DAC_CHANNEL_COUNT * sizeof(samples[0]);
    size_t loaded = 0;
    esp_err_t result = dac_continuous_write(state.dac, (uint8_t *)samples,
        count * sample_frame_size, &loaded, RG_AUDIO_I2S_WRITE_TIMEOUT_MS);
    *written = loaded / sample_frame_size * sizeof(*frames);
    return result;
}
#endif

static bool wait_for_queue_space(void)
{
    __atomic_fetch_add(&state.producer_waits, 1, __ATOMIC_RELAXED);
#if RG_AUDIO_FRAME_PACING
    const uint32_t start = rg_system_timer();
#endif
    RG_PERF_BEGIN(wait);
    const bool ready = xSemaphoreTake(state.queue_space, pdMS_TO_TICKS(RG_AUDIO_I2S_WRITE_TIMEOUT_MS)) == pdTRUE;
    RG_PERF_END(WAIT, wait);
#ifdef RG_PERF_PROFILE
    if (!ready)
        __atomic_fetch_add(&state.queue_overruns, 1, __ATOMIC_RELAXED);
#endif
#if RG_AUDIO_FRAME_PACING
    rg_system_record_audio_wait((uint32_t)rg_system_timer() - start);
#endif
    return ready;
}

#if RG_AUDIO_I2S_DMA_REFILL
static bool reserve_stream_space(size_t count)
{
    while (stream_space(&state.stream) < count)
    {
        // Publish the request before rechecking the read cursor. An EOF
        // racing this check either frees enough space or sees the request.
        __atomic_store_n(&state.stream.space_needed, count, __ATOMIC_SEQ_CST);
        const bool ready = stream_space(&state.stream) >= count || wait_for_queue_space();
        __atomic_store_n(&state.stream.space_needed, 0, __ATOMIC_SEQ_CST);
        if (!ready)
            return false;
    }
    return true;
}
#endif

static bool write_dma(const rg_audio_frame_t *frames, size_t count)
{
#if RG_AUDIO_I2S_DMA_REFILL
    // The sole producer already reserved space for this entire submission.
    return stream_enqueue(&state.stream, frames, count) == count;
#else
    const int64_t start = rg_system_timer();
#if CONFIG_IDF_TARGET_ESP32P4 && (RG_AUDIO_TIMING_DIAGNOSTICS || defined(RG_AUDIO_TIMING_PROFILE))
    int64_t now = rg_system_timer();
    const int rate = __atomic_load_n(&state.sample_rate, __ATOMIC_RELAXED);
    if (state.dma_deadline && now > state.dma_deadline + 1000)
    {
        state.late_writes++;
        state.maximum_gap = RG_MAX(state.maximum_gap, now - state.dma_deadline);
    }
    state.dma_deadline = RG_MAX(now, state.dma_deadline) + count * 1000000LL / rate;
    if (now - state.diagnostic_time >= 5000000)
    {
        portENTER_CRITICAL(&queue_lock);
        unsigned queued = state.queue_count;
        portEXIT_CRITICAL(&queue_lock);
        RG_LOGI("I2S timing: late=%lu max_gap=%lld us queue=%u errors=%lu\n",
                (unsigned long)state.late_writes, (long long)state.maximum_gap,
                queued, (unsigned long)__atomic_load_n(&state.write_errors, __ATOMIC_RELAXED));
        state.diagnostic_time = now;
        state.late_writes = 0;
        state.maximum_gap = 0;
    }
#endif
    const size_t requested = count * sizeof(*frames);
    size_t written = 0;
#if RG_I2S_LEGACY
    esp_err_t result = i2s_write(I2S_NUM_0, frames, requested, &written,
                                pdMS_TO_TICKS(RG_AUDIO_I2S_WRITE_TIMEOUT_MS));
#else
    xSemaphoreTake(state.dma_lock, portMAX_DELAY);
    esp_err_t result = ESP_ERR_INVALID_STATE;
    #if RG_AUDIO_USE_INT_DAC
    if (state.device == DEVICE_INT_DAC)
        result = write_dac(frames, count, &written);
    #endif
    #if RG_AUDIO_USE_EXT_DAC
    if (state.i2s_tx)
        result = i2s_channel_write(state.i2s_tx, frames, requested, &written, RG_AUDIO_I2S_WRITE_TIMEOUT_MS);
    #endif
    xSemaphoreGive(state.dma_lock);
#endif
    const int64_t end = rg_system_timer();
    // A gap beyond the entire DMA capacity implies that some PCM was missing.
    // Shorter gaps can go undetected by the write interface.
    const unsigned capacity = __atomic_load_n(&state.dma_capacity_us, __ATOMIC_RELAXED);
    if (capacity && state.last_dma_write && start - state.last_dma_write > capacity)
        __atomic_fetch_add(&state.dma_gap_events, 1, __ATOMIC_RELAXED);
    state.last_dma_write = end;
    __atomic_fetch_add(&state.dma_write_us, end - start, __ATOMIC_RELAXED);
    if (result != ESP_OK || written != requested)
    {
        RG_LOGW("I2S submission error: %s, written=%d/%d\n",
                esp_err_to_name(result), (int)written, (int)requested);
        return false;
    }
    return true;
#endif
}

static bool write_frames(const rg_audio_frame_t *frames, size_t count)
{
    int volume = state.muted ? 0 : state.volume;
#if RG_AUDIO_VOLUME_RAMP_MS
    int target = volume * 256;
    if (target != state.ramp_target)
    {
        state.ramp_target = target;
        state.ramp_remaining = RG_MAX(1, __atomic_load_n(&state.sample_rate, __ATOMIC_RELAXED) * RG_AUDIO_VOLUME_RAMP_MS / 1000);
        state.ramp_step = (target - state.ramp_gain) / state.ramp_remaining;
    }
#endif
    // External DAC samples need no conversion at unity gain.
    if (volume == 100 && DEVICE_IS_EXTERNAL(state.device)
#if RG_AUDIO_VOLUME_RAMP_MS
        && !state.ramp_remaining && state.ramp_gain == target
#endif
    )
        return write_dma(frames, count);

#if RG_AUDIO_I2S_DMA_REFILL
    // driver_submit reserved this entire batch. Write directly to the ring
    // and publish once, so an EOF can never see a partially scaled batch.
    const uint32_t write = __atomic_load_n(&state.stream.write, __ATOMIC_RELAXED);
#if RG_AUDIO_VOLUME_RAMP_MS && !RG_AUDIO_USE_INT_DAC && CONFIG_IDF_TARGET_ESP32P4
    // At steady gain, gain/25600 is exactly volume/100. Split at the
    // ring boundary once and keep the ramp and wrap checks out of the loop.
    if (!state.ramp_remaining && state.ramp_gain == target)
    {
        const size_t offset = write & (RG_AUDIO_QUEUE_LENGTH - 1);
        const size_t first = RG_MIN(count, RG_AUDIO_QUEUE_LENGTH - offset);
        for (unsigned span = 0; span < 2; ++span)
        {
            const size_t length = span ? count - first : first;
            rg_audio_frame_t *out = state.stream.frames + (span ? 0 : offset);
            const rg_audio_frame_t *in = frames + (span ? first : 0);
            if (!volume)
                memset(out, 0, length * sizeof(*out));
            else
                for (size_t i = 0; i < length; ++i)
                {
                    out[i].left = (int32_t)in[i].left * volume / 100;
                    out[i].right = (int32_t)in[i].right * volume / 100;
                }
        }
        __atomic_store_n(&state.stream.write, write + count, __ATOMIC_RELEASE);
        return true;
    }
#endif
#else
    rg_audio_frame_t buffer[DMA_BUFFER_LEN];
    size_t pos = 0;
#endif

    #if RG_AUDIO_USE_INT_DAC
    bool use_internal_dac = state.device == DEVICE_INT_DAC;
    #endif

    for (size_t i = 0; i < count; ++i)
    {
#if RG_AUDIO_VOLUME_RAMP_MS
        if (state.ramp_remaining)
        {
            state.ramp_gain = --state.ramp_remaining ? state.ramp_gain + state.ramp_step : target;
        }
        int left = (int32_t)frames[i].left * state.ramp_gain / 25600;
        int right = (int32_t)frames[i].right * state.ramp_gain / 25600;
#else
        int left = (int32_t)frames[i].left * volume / 100;
        int right = (int32_t)frames[i].right * volume / 100;
#endif

    #if RG_AUDIO_USE_INT_DAC
        if (use_internal_dac)
        {
            int mono = (left + right) >> 1;
        #if RG_AUDIO_USE_INT_DAC == 1
            left = mono + 0x8000; // the internal DAC expects unsigned data
            right = 0;
        #elif RG_AUDIO_USE_INT_DAC == 2
            left = 0;
            right = mono + 0x8000; // the internal DAC expects unsigned data
        #elif RG_AUDIO_USE_INT_DAC == 3
            // In two channel mode we use left and right as a differential mono output to increase resolution.
            int sample = mono;
            if (sample > 0x7F00)
            {
                left = 0x8000 + (sample - 0x7F00);
                right = -0x8000 + 0x7F00;
            }
            else if (sample < -0x7F00)
            {
                left = 0x8000 + (sample + 0x7F00);
                right = -0x8000 + -0x7F00;
            }
            else
            {
                left = 0x8000;
                right = -0x8000 + sample;
            }
        #endif
        }
    #endif

        // Clipping   (not necessary, we have (int16 * vol) and volume is never more than 1.0)
        // if (left > 32767) left = 32767; else if (left < -32768) left = -32767;
        // if (right > 32767) right = 32767; else if (right < -32768) right = -32767;

#if RG_AUDIO_I2S_DMA_REFILL
        const size_t offset = (write + i) & (RG_AUDIO_QUEUE_LENGTH - 1);
        state.stream.frames[offset] = (rg_audio_frame_t){left, right};
#else
        buffer[pos].left = left;
        buffer[pos].right = right;
        pos++;

        if (pos == RG_COUNT(buffer) || i == count - 1)
        {
            if (!write_dma(buffer, pos))
                return false;
            pos = 0;
        }
#endif
    }
#if RG_AUDIO_I2S_DMA_REFILL
    __atomic_store_n(&state.stream.write, write + count, __ATOMIC_RELEASE);
#endif
    return true;
}

static bool driver_submit(const rg_audio_frame_t *frames, size_t count)
{
#if RG_AUDIO_I2S_DMA_REFILL
    // Pace once per submission. Leave room for the next EOF on large writes.
    if (!state.i2s_started)
        return false;
    while (count)
    {
        const size_t batch = RG_MIN(count, RG_AUDIO_QUEUE_LENGTH - DMA_BUFFER_LEN);
        if (!reserve_stream_space(batch) || !write_frames(frames, batch))
            break;
        frames += batch;
        count -= batch;
    }
    if (!count)
        return true;
    __atomic_fetch_add(&state.write_errors, 1, __ATOMIC_RELAXED);
    return false;
#else
    size_t submitted = 0;

    while (submitted < count)
    {
        portENTER_CRITICAL(&queue_lock);
        TaskHandle_t task = state.task;
        const bool running = state.running;
        const size_t write = state.queue_write;
        const size_t copied = RG_MIN(count - submitted, RG_AUDIO_QUEUE_LENGTH - state.queue_count);
        portEXIT_CRITICAL(&queue_lock);

        if (!task || !running)
            return false;

        if (copied)
        {
            // rg_audio_submit serializes producers and holds the device open.
            // The consumer cannot read this region until the count is published.
            const size_t first = RG_MIN(copied, RG_AUDIO_QUEUE_LENGTH - write);
            memcpy(state.queue + write, frames + submitted, first * sizeof(*frames));
            if (first < copied)
                memcpy(state.queue, frames + submitted + first, (copied - first) * sizeof(*frames));

            portENTER_CRITICAL(&queue_lock);
            // The reader can drain old data during the copy. Check its current
            // count so a newly completed block always wakes a sleeping writer.
            const bool notify = state.queue_count < DMA_BUFFER_LEN &&
                                state.queue_count + copied >= DMA_BUFFER_LEN;
            state.queue_write = (write + copied) % RG_AUDIO_QUEUE_LENGTH;
            state.queue_count += copied;
            portEXIT_CRITICAL(&queue_lock);

            submitted += copied;
            if (notify)
                xTaskNotifyGive(task);
        }
        else
        {
            // The hardware sample clock is the ultimate pacing source. This
            // wait only happens when software is already a full queue ahead;
            // it prevents sample loss while normal submissions stay async.
            if (!wait_for_queue_space())
                return false;
        }
    }

    return true;
#endif
}

static rg_audio_queue_stats_t driver_get_queue_stats(void)
{
#if RG_AUDIO_I2S_DMA_REFILL
    const uint32_t read = __atomic_load_n(&state.stream.read, __ATOMIC_ACQUIRE);
    const uint32_t write = __atomic_load_n(&state.stream.write, __ATOMIC_ACQUIRE);
    const unsigned queued = RG_MIN(write - read, RG_AUDIO_QUEUE_LENGTH);
#else
    portENTER_CRITICAL(&queue_lock);
    unsigned queued = state.queue_count;
    portEXIT_CRITICAL(&queue_lock);
#endif
    return (rg_audio_queue_stats_t){
        .queuedFrames = queued,
#ifdef RG_PERF_PROFILE
        .queueOverruns = __atomic_load_n(&state.queue_overruns, __ATOMIC_RELAXED),
        .dmaFrames = __atomic_load_n(&state.dma_frames, __ATOMIC_RELAXED),
#endif
        .capacityFrames = RG_AUDIO_QUEUE_LENGTH,
        .producerWaits = __atomic_load_n(&state.producer_waits, __ATOMIC_RELAXED),
        .writeErrors = __atomic_load_n(&state.write_errors, __ATOMIC_RELAXED),
        .dmaGapEvents = __atomic_load_n(&state.dma_gap_events, __ATOMIC_RELAXED),
        .dmaWriteUs = __atomic_load_n(&state.dma_write_us, __ATOMIC_RELAXED),
#if RG_AUDIO_I2S_DMA_REFILL
        .dmaLateEvents = __atomic_load_n(&state.dma_late_events, __ATOMIC_RELAXED),
        .dmaSilenceFrames = __atomic_load_n(&state.dma_silence_frames, __ATOMIC_RELAXED),
#endif
    };
}

#if defined(RG_ENABLE_MENU_SOUNDS) && RG_AUDIO_I2S_DMA_REFILL
static void driver_play_tone(unsigned hz, unsigned duration_ms)
{
    if (state.i2s_started && state.output_enabled)
        stream_menu_tone(&state.stream, state.sample_rate, state.volume, hz, duration_ms);
}
#endif

static bool driver_set_mute(bool mute)
{
#if RG_I2S_LEGACY && !RG_AUDIO_VOLUME_RAMP_MS
    i2s_zero_dma_buffer(I2S_NUM_0);
#endif
    state.muted = mute;
    apply_route();
    return true;
}

static bool driver_set_volume(int volume)
{
    state.volume = volume;
    return true;
}

static const char *driver_get_error(void)
{
    return state.last_error;
}

const rg_audio_driver_t rg_audio_driver_i2s = {
    .name = "i2s",
    .init = driver_init,
    .deinit = driver_deinit,
    .submit = driver_submit,
#if defined(RG_ENABLE_MENU_SOUNDS) && RG_AUDIO_I2S_DMA_REFILL
    .play_tone = driver_play_tone,
#endif
    .get_queue_stats = driver_get_queue_stats,
    .set_mute = driver_set_mute,
    .set_volume = driver_set_volume,
    .set_sample_rate = driver_set_sample_rates,
    .set_device = driver_set_device,
    .get_route = driver_get_route,
    .get_error = driver_get_error,
};

#endif // RG_AUDIO_USE_INT_DAC || RG_AUDIO_USE_EXT_DAC
