#include "rg_system.h"
#include "rg_audio.h"

#if RG_AUDIO_USE_INT_DAC || RG_AUDIO_USE_EXT_DAC

#include <stdlib.h>
#include <string.h>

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
#include <esp_idf_version.h>
#include <esp_intr_alloc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

// ESP-IDF 5.1 added the standalone continuous driver for the built-in DAC.
#define RG_I2S_CHANNEL_DRIVER (ESP_IDF_VERSION_MAJOR >= 5 && \
    (!RG_AUDIO_USE_INT_DAC || ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 1, 0)))

#if RG_I2S_CHANNEL_DRIVER
#include <driver/i2s_std.h>
#if RG_AUDIO_USE_INT_DAC
#include <driver/dac_continuous.h>
#endif
#else
#include <driver/i2s.h>
#endif

#if (CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S3) && !CONFIG_FREERTOS_UNICORE
#include <esp_ipc.h>
#define RG_I2S_PIN_IRQ 1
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

// We can safely assume that no application will submit more than 640 audio frames per call to
// driver_submit (32000/50). Using a single large buffer risks blocking the call needlessly because
// some apps submit more than once per cycle or there could be occasional jitter (early submission).
#ifndef RG_AUDIO_DMA_BUFFER_COUNT
#define RG_AUDIO_DMA_BUFFER_COUNT 4
#endif

#ifndef RG_AUDIO_DMA_BUFFER_LENGTH
#define RG_AUDIO_DMA_BUFFER_LENGTH 180
#endif

#ifndef RG_AUDIO_I2S_INTR_FLAGS
#define RG_AUDIO_I2S_INTR_FLAGS 0
#endif

#ifndef RG_AUDIO_QUEUE_LENGTH
// This queue decouples emulator/render timing from the blocking I2S DMA writer.
// 1536 stereo frames are 48 ms at 32 kHz, enough to bridge several render
// spikes without building excessive steady-state latency.
#define RG_AUDIO_QUEUE_LENGTH 1536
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

#define DMA_BUFFER_COUNT RG_AUDIO_DMA_BUFFER_COUNT
#define DMA_BUFFER_LEN RG_AUDIO_DMA_BUFFER_LENGTH

#if RG_AUDIO_QUEUE_LENGTH < RG_AUDIO_DMA_BUFFER_LENGTH
#error "The audio queue must hold at least one complete DMA buffer."
#endif

static struct {
    const char *last_error;
    int device;
    volatile int volume;
    volatile bool muted;
    volatile rg_audio_route_t route;
    bool jack_present;
    bool jack_candidate;
    int64_t jack_changed_at;
    rg_audio_frame_t *queue;
    size_t queue_read;
    size_t queue_write;
    size_t queue_count;
    TaskHandle_t task;
    SemaphoreHandle_t queue_space;
    SemaphoreHandle_t task_stopped;
    volatile bool running;
    uint32_t write_errors;
    uint32_t producer_waits, dma_gap_events, dma_write_us;
    uint32_t dma_capacity_us;
    int64_t last_dma_write;
    int sample_rate;
#if RG_AUDIO_VOLUME_RAMP_MS
    int ramp_gain, ramp_target, ramp_step, ramp_remaining;
    volatile bool output_enabled;
#endif
#if CONFIG_IDF_TARGET_ESP32P4 && (RG_AUDIO_TIMING_DIAGNOSTICS || defined(RG_AUDIO_TIMING_PROFILE))
    int64_t dma_deadline, diagnostic_time, maximum_gap;
    uint32_t late_writes;
#endif
} state;
static portMUX_TYPE queue_lock = portMUX_INITIALIZER_UNLOCKED;

static bool write_frames(const rg_audio_frame_t *frames, size_t count);

#if RG_I2S_CHANNEL_DRIVER
static SemaphoreHandle_t dma_lock;
#if RG_AUDIO_USE_EXT_DAC
static i2s_chan_handle_t i2s_tx;

static i2s_std_clk_config_t i2s_clock_config(int sample_rate)
{
    i2s_std_clk_config_t clock = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
#if CONFIG_IDF_TARGET_ESP32
    clock.clk_src = I2S_CLK_SRC_APLL;
#endif
    return clock;
}
#endif

#if RG_AUDIO_USE_INT_DAC
static dac_continuous_handle_t dac_tx;

static esp_err_t open_dac(int sample_rate)
{
    const dac_continuous_config_t config = {
        .chan_mask = RG_AUDIO_USE_INT_DAC, // Bit 0 is GPIO25, bit 1 is GPIO26.
        .desc_num = DMA_BUFFER_COUNT,
        .buf_size = DMA_BUFFER_LEN * sizeof(uint16_t) * (RG_AUDIO_USE_INT_DAC == 3 ? 2 : 1),
        .freq_hz = sample_rate,
        .clk_src = DAC_DIGI_CLK_SRC_APLL,
        .chan_mode = RG_AUDIO_USE_INT_DAC == 3 ? DAC_CHANNEL_MODE_ALTER : DAC_CHANNEL_MODE_SIMUL,
    };
    esp_err_t ret = dac_continuous_new_channels(&config, &dac_tx);
    if (ret == ESP_OK)
    {
        ret = dac_continuous_enable(dac_tx);
        if (ret != ESP_OK)
        {
            dac_continuous_del_channels(dac_tx);
            dac_tx = NULL;
        }
    }
    return ret;
}

static void close_dac(void)
{
    if (dac_tx)
    {
        dac_continuous_disable(dac_tx);
        dac_continuous_del_channels(dac_tx);
        dac_tx = NULL;
    }
}
#endif
#endif

static esp_err_t open_output(int sample_rate)
{
#if RG_I2S_CHANNEL_DRIVER
#if RG_AUDIO_USE_INT_DAC
    if (state.device == DEVICE_INT_DAC)
        return open_dac(sample_rate);
#endif
#if RG_AUDIO_USE_EXT_DAC
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = DMA_BUFFER_COUNT;
    channel.dma_frame_num = DMA_BUFFER_LEN;
    channel.auto_clear = true;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
    unsigned levels = RG_AUDIO_I2S_INTR_FLAGS & ESP_INTR_FLAG_LOWMED;
    channel.intr_priority = levels ? __builtin_ctz(levels) : 0;
#endif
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
    esp_err_t ret = i2s_new_channel(&channel, &i2s_tx, NULL);
    if (ret == ESP_OK)
    {
        ret = i2s_channel_init_std_mode(i2s_tx, &config);
        if (ret == ESP_OK)
            ret = i2s_channel_enable(i2s_tx);
        if (ret != ESP_OK)
        {
            i2s_del_channel(i2s_tx);
            i2s_tx = NULL;
        }
    }
    return ret;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
#else
    bool internal = state.device == DEVICE_INT_DAC;
    const i2s_config_t config = {
        .mode = I2S_MODE_MASTER | I2S_MODE_TX | (internal ? I2S_MODE_DAC_BUILT_IN : 0),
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
    };
    esp_err_t ret = i2s_driver_install(I2S_NUM_0, &config, 0, NULL);
    if (ret != ESP_OK)
        return ret;
#if RG_AUDIO_USE_INT_DAC
    if (internal)
        ret = i2s_set_dac_mode(RG_AUDIO_USE_INT_DAC);
#endif
#if RG_AUDIO_USE_EXT_DAC
    if (!internal)
        ret = i2s_set_pin(I2S_NUM_0, &(i2s_pin_config_t){
            .mck_io_num = GPIO_NUM_NC,
            .bck_io_num = RG_GPIO_SND_I2S_BCK,
            .ws_io_num = RG_GPIO_SND_I2S_WS,
            .data_out_num = RG_GPIO_SND_I2S_DATA,
            .data_in_num = GPIO_NUM_NC,
        });
#endif
    if (ret != ESP_OK)
        i2s_driver_uninstall(I2S_NUM_0);
    return ret;
#endif
}

static void close_output(void)
{
#if RG_I2S_CHANNEL_DRIVER
#if RG_AUDIO_USE_INT_DAC
    close_dac();
#endif
#if RG_AUDIO_USE_EXT_DAC
    if (i2s_tx)
    {
        i2s_channel_disable(i2s_tx);
        i2s_del_channel(i2s_tx);
        i2s_tx = NULL;
    }
#endif
#else
    i2s_driver_uninstall(I2S_NUM_0);
#if RG_AUDIO_USE_INT_DAC
    if (state.device == DEVICE_INT_DAC)
        i2s_set_dac_mode(I2S_DAC_CHANNEL_DISABLE);
#endif
#endif
}

#if RG_I2S_PIN_IRQ
// I2S/GDMA allocates its interrupt on the installing core. Keep it
// with its writer so DMA completions can wake the worker on the same core
// without interrupting the emulator on core 0.
typedef struct
{
    int sample_rate;
    esp_err_t result;
} i2s_install_request_t;

static int i2s_irq_core;

static void install_i2s_on_core(void *arg)
{
    i2s_install_request_t *request = arg;
    i2s_irq_core = xPortGetCoreID();
    request->result = open_output(request->sample_rate);
}

static void uninstall_i2s_on_core(void *arg)
{
    (void)arg;
    close_output();
}
#endif

static esp_err_t install_i2s(int sample_rate)
{
#if RG_I2S_PIN_IRQ
    i2s_install_request_t request = {.sample_rate = sample_rate};
    if (RG_TASK_AFFINITY_AUDIO != tskNO_AFFINITY && RG_TASK_AFFINITY_AUDIO != xPortGetCoreID())
    {
        esp_err_t error = esp_ipc_call_blocking(RG_TASK_AFFINITY_AUDIO, install_i2s_on_core, &request);
        if (error == ESP_OK)
            return request.result;
    }
    install_i2s_on_core(&request);
    return request.result;
#else
    return open_output(sample_rate);
#endif
}

static void uninstall_i2s(void)
{
#if RG_I2S_PIN_IRQ
    if (i2s_irq_core != xPortGetCoreID() &&
        esp_ipc_call_blocking(i2s_irq_core, uninstall_i2s_on_core, NULL) == ESP_OK)
        return;
#endif
    close_output();
}

static void set_timing_rate(int sampleRate)
{
    const unsigned capacity = sampleRate > 0 ? DMA_BUFFER_LEN * DMA_BUFFER_COUNT * 1000000ULL / sampleRate : 0;
    __atomic_store_n(&state.dma_capacity_us, capacity, __ATOMIC_RELAXED);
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
            // Commit complete DMA buffers, even when cores submit tiny chunks.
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

static bool driver_init(int device, int sample_rate)
{
    state.last_error = NULL;
    state.device = device;
    set_timing_rate(sample_rate);
#if RG_AUDIO_VOLUME_RAMP_MS
    state.ramp_gain = state.ramp_target = state.ramp_step = state.ramp_remaining = 0;
    state.output_enabled = true;
#endif
#if CONFIG_IDF_TARGET_ESP32P4 && (RG_AUDIO_TIMING_DIAGNOSTICS || defined(RG_AUDIO_TIMING_PROFILE))
    state.dma_deadline = state.diagnostic_time = state.maximum_gap = 0;
    state.late_writes = 0;
#endif

    // Bring the outputs up shut down: the I2S bus is silent until the writer task runs, and an
    // enabled amplifier would turn that undefined state into a pop.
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

    if ((!RG_AUDIO_USE_INT_DAC || device != DEVICE_INT_DAC) &&
        (!RG_AUDIO_USE_EXT_DAC || !DEVICE_IS_EXTERNAL(device)))
    {
        state.last_error = "Unsupported audio output";
        return false;
    }

#if RG_I2S_CHANNEL_DRIVER
    dma_lock = xSemaphoreCreateMutex();
    if (!dma_lock)
    {
        state.last_error = "Unable to allocate the audio DMA mutex";
        return false;
    }
#endif

    esp_err_t ret = install_i2s(sample_rate);
    if (ret != ESP_OK)
        state.last_error = esp_err_to_name(ret);
    else if (start_audio_task())
        return true; // rg_audio_init() applies the output route once the writer is up.
    else
        uninstall_i2s();
#if RG_I2S_CHANNEL_DRIVER
    vSemaphoreDelete(dma_lock);
    dma_lock = NULL;
#endif
    return false;
}

static bool driver_set_sample_rates(int sampleRate)
{
#if RG_I2S_CHANNEL_DRIVER
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    xSemaphoreTake(dma_lock, portMAX_DELAY);
#if RG_AUDIO_USE_INT_DAC
    if (state.device == DEVICE_INT_DAC)
    {
        close_dac();
        ret = open_dac(sampleRate);
        if (ret != ESP_OK)
        {
            esp_err_t restore = open_dac(state.sample_rate);
            if (restore != ESP_OK)
                RG_LOGE("Unable to restore DAC sample rate: %s\n", esp_err_to_name(restore));
        }
    }
#endif
#if RG_AUDIO_USE_EXT_DAC
    if (i2s_tx && (ret = i2s_channel_disable(i2s_tx)) == ESP_OK)
    {
        i2s_std_clk_config_t clock = i2s_clock_config(sampleRate);
        ret = i2s_channel_reconfig_std_clock(i2s_tx, &clock);
        esp_err_t resume = i2s_channel_enable(i2s_tx);
        if (ret == ESP_OK)
            ret = resume;
    }
#endif
    if (ret == ESP_OK)
        set_timing_rate(sampleRate);
    xSemaphoreGive(dma_lock);
    return ret == ESP_OK;
#else
    if (i2s_set_sample_rates(I2S_NUM_0, sampleRate) != ESP_OK)
        return false;
    set_timing_rate(sampleRate);
    return true;
#endif
}

static bool driver_deinit(void)
{
#if RG_AUDIO_VOLUME_RAMP_MS
    state.output_enabled = false;
    apply_route();
#endif
    stop_audio_task();
    uninstall_i2s();
#if RG_I2S_CHANNEL_DRIVER
    vSemaphoreDelete(dma_lock);
    dma_lock = NULL;
#endif
    if (DEVICE_IS_EXTERNAL(state.device))
    {
    #if RG_AUDIO_USE_EXT_DAC
        gpio_reset_pin(RG_GPIO_SND_I2S_BCK);
        gpio_reset_pin(RG_GPIO_SND_I2S_DATA);
        gpio_reset_pin(RG_GPIO_SND_I2S_WS);
    #endif
    }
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

#if RG_I2S_CHANNEL_DRIVER && RG_AUDIO_USE_INT_DAC
static esp_err_t write_dac(const rg_audio_frame_t *frames, size_t count, size_t *written)
{
    if (!dac_tx)
        return ESP_ERR_INVALID_STATE;

    // The DAC uses only the high byte of each unsigned sample. ESP-IDF can
    // expand that byte into a 16-bit DMA slot, or accept the slot as supplied.
#if CONFIG_DAC_DMA_AUTO_16BIT_ALIGN
    uint8_t samples[DMA_BUFFER_LEN * (RG_AUDIO_USE_INT_DAC == 3 ? 2 : 1)];
    const unsigned shift = 8;
#else
    uint16_t samples[DMA_BUFFER_LEN * (RG_AUDIO_USE_INT_DAC == 3 ? 2 : 1)];
    const unsigned shift = 0;
#endif
    size_t pos = 0;
    for (size_t i = 0; i < count; ++i)
    {
#if RG_AUDIO_USE_INT_DAC & 1
        samples[pos++] = (frames ? (uint16_t)frames[i].left : 0x8000) >> shift;
#endif
#if RG_AUDIO_USE_INT_DAC & 2
        samples[pos++] = (frames ? (uint16_t)frames[i].right : 0x8000) >> shift;
#endif
    }
    size_t loaded = 0;
    esp_err_t ret = dac_continuous_write(dac_tx, (uint8_t *)samples, pos * sizeof(*samples),
                                         &loaded, RG_AUDIO_I2S_WRITE_TIMEOUT_MS);
    *written = loaded / (sizeof(*samples) * (RG_AUDIO_USE_INT_DAC == 3 ? 2 : 1)) * sizeof(*frames);
    return ret;
}
#endif

static bool write_dma(const rg_audio_frame_t *frames, size_t count)
{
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
#if RG_I2S_CHANNEL_DRIVER
    esp_err_t result = ESP_ERR_INVALID_STATE;
    xSemaphoreTake(dma_lock, portMAX_DELAY);
#if RG_AUDIO_USE_INT_DAC
    if (state.device == DEVICE_INT_DAC)
        result = write_dac(frames, count, &written);
#endif
#if RG_AUDIO_USE_EXT_DAC
    if (i2s_tx)
        result = i2s_channel_write(i2s_tx, frames, requested, &written, RG_AUDIO_I2S_WRITE_TIMEOUT_MS);
#endif
    xSemaphoreGive(dma_lock);
#else
    esp_err_t result = i2s_write(I2S_NUM_0, frames, requested, &written,
                                pdMS_TO_TICKS(RG_AUDIO_I2S_WRITE_TIMEOUT_MS));
#endif
    const int64_t end = rg_system_timer();
    // A gap beyond the entire DMA capacity implies that some PCM was missing.
    // Shorter gaps can go undetected by the driver's write interface.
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
    // External DAC samples need no conversion at unity gain. The consumer owns
    // this buffer until the blocking write copies it into the DMA ring.
    if (volume == 100 && DEVICE_IS_EXTERNAL(state.device)
#if RG_AUDIO_VOLUME_RAMP_MS
        && !state.ramp_remaining && state.ramp_gain == target
#endif
    )
        return write_dma(frames, count);

    rg_audio_frame_t buffer[DMA_BUFFER_LEN];
    size_t pos = 0;

    #if RG_AUDIO_USE_INT_DAC
    bool use_internal_dac = state.device == DEVICE_INT_DAC;
    #endif

    for (size_t i = 0; i < count; ++i)
    {
        int left = ((int32_t)frames[i].left * volume) / 100;
        int right = ((int32_t)frames[i].right * volume) / 100;
#if RG_AUDIO_VOLUME_RAMP_MS
        if (state.ramp_remaining && !--state.ramp_remaining)
            state.ramp_gain = state.ramp_target;
        else if (state.ramp_remaining)
            state.ramp_gain += state.ramp_step;
        left = (int32_t)frames[i].left * state.ramp_gain / 25600;
        right = (int32_t)frames[i].right * state.ramp_gain / 25600;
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

        // Queue
        buffer[pos].left = left;
        buffer[pos].right = right;
        pos++;

        if (pos == RG_COUNT(buffer) || i == count - 1)
        {
            if (!write_dma(buffer, pos))
                return false;
            pos = 0;
        }
    }
    return true;
}

static bool driver_submit(const rg_audio_frame_t *frames, size_t count)
{
    size_t submitted = 0;

    while (submitted < count)
    {
        size_t copied = 0;
        bool notify = false;
        TaskHandle_t task;

        portENTER_CRITICAL(&queue_lock);
        task = state.task;
        if (state.running && state.queue_count < RG_AUDIO_QUEUE_LENGTH)
        {
            copied = RG_MIN(count - submitted, RG_AUDIO_QUEUE_LENGTH - state.queue_count);
            copied = RG_MIN(copied, RG_AUDIO_QUEUE_LENGTH - state.queue_write);
            // The consumer only writes complete DMA blocks. Wake it when
            // this append makes one available; it drains any further blocks
            // itself. Tiny scanline submissions otherwise cause needless
            // cross-core interrupts and high-priority task switches.
            notify = state.queue_count < DMA_BUFFER_LEN &&
                     state.queue_count + copied >= DMA_BUFFER_LEN;
            memcpy(&state.queue[state.queue_write], &frames[submitted], copied * sizeof(*frames));
            state.queue_write = (state.queue_write + copied) % RG_AUDIO_QUEUE_LENGTH;
            state.queue_count += copied;
        }
        portEXIT_CRITICAL(&queue_lock);

        if (!task || !state.running)
            return false;

        if (copied)
        {
            submitted += copied;
            if (notify)
                xTaskNotifyGive(task);
        }
        else
        {
            // The hardware sample clock is the ultimate pacing source. This
            // wait only happens when software is already a full queue ahead;
            // it prevents sample loss while normal submissions stay async.
            __atomic_fetch_add(&state.producer_waits, 1, __ATOMIC_RELAXED);
            if (xSemaphoreTake(state.queue_space, pdMS_TO_TICKS(RG_AUDIO_I2S_WRITE_TIMEOUT_MS)) != pdTRUE)
                return false;
        }
    }

    return true;
}

static rg_audio_queue_stats_t driver_get_queue_stats(void)
{
    portENTER_CRITICAL(&queue_lock);
    unsigned queued = state.queue_count;
    portEXIT_CRITICAL(&queue_lock);
    return (rg_audio_queue_stats_t){
        .queuedFrames = queued,
        .capacityFrames = RG_AUDIO_QUEUE_LENGTH,
        .producerWaits = __atomic_load_n(&state.producer_waits, __ATOMIC_RELAXED),
        .writeErrors = __atomic_load_n(&state.write_errors, __ATOMIC_RELAXED),
        .dmaGapEvents = __atomic_load_n(&state.dma_gap_events, __ATOMIC_RELAXED),
        .dmaWriteUs = __atomic_load_n(&state.dma_write_us, __ATOMIC_RELAXED),
    };
}

static bool driver_set_mute(bool mute)
{
    state.muted = mute;
#if !RG_AUDIO_VOLUME_RAMP_MS
#if RG_I2S_CHANNEL_DRIVER
    xSemaphoreTake(dma_lock, portMAX_DELAY);
#if RG_AUDIO_USE_EXT_DAC
    if (i2s_tx && i2s_channel_disable(i2s_tx) == ESP_OK)
    {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 1, 0)
        static const rg_audio_frame_t silence[DMA_BUFFER_LEN];
        for (int i = 0; i < DMA_BUFFER_COUNT; ++i)
        {
            size_t loaded;
            if (i2s_channel_preload_data(i2s_tx, silence, sizeof(silence), &loaded) != ESP_OK)
                break;
        }
#endif
        i2s_channel_enable(i2s_tx);
    }
#endif
#if RG_AUDIO_USE_INT_DAC
    // The continuous DAC holds the last sample when its DMA runs dry.
    if (dac_tx && mute)
    {
        size_t written;
        write_dac(NULL, DMA_BUFFER_LEN, &written);
    }
#endif
    xSemaphoreGive(dma_lock);
#else
    i2s_zero_dma_buffer(I2S_NUM_0);
#endif
#endif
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
    .get_queue_stats = driver_get_queue_stats,
    .set_mute = driver_set_mute,
    .set_volume = driver_set_volume,
    .set_sample_rate = driver_set_sample_rates,
    .set_device = driver_set_device,
    .get_route = driver_get_route,
    .get_error = driver_get_error,
};

#endif // RG_AUDIO_USE_INT_DAC || RG_AUDIO_USE_EXT_DAC
