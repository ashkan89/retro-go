#include "rg_system.h"

#include <sys/time.h>
#include <stdarg.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "rg_update.h"
#include "rg_usb_hid.h"
#include "rg_usb_xinput.h"
#include "rg_usb_msc.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "rg_p4.h"
#include "rg_frame_clock.h"
#include "rg_hosted_sdio.h"
#endif

#ifdef ESP_PLATFORM
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_sleep.h>
#include <esp_rom_sys.h>
#include <driver/gpio.h>
#if defined(RG_GPIO_LED) && defined(RG_GPIO_LED_WS2812)
    #if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0)
        #include <driver/rmt_encoder.h>
        #include <driver/rmt_tx.h>
    #else
        #include <driver/rmt.h>
    #endif
#endif
#else
#include <SDL2/SDL.h>
#include <SDL2/SDL_mutex.h>
#endif

#define RG_STRUCT_MAGIC 0x12345678
#define RG_LOGBUF_SIZE 2048
typedef struct
{
    uint32_t magicWord;
    char message[256];
    char context[128];
    char configNs[16];
    char console[RG_LOGBUF_SIZE];
    size_t cursor;
    rg_stats_t statistics;
} panic_trace_t;

typedef struct
{
    uint32_t magicWord;
} boot_config_t;

typedef struct
{
    int32_t totalFrames, fullFrames, partFrames, ticks;
    int64_t busyTime, updateTime;
} counters_t;

struct rg_task_s
{
    void (*func)(void *arg);
    void *arg;
    // bool blocked;
#ifdef ESP_PLATFORM
    QueueHandle_t queue;
    TaskHandle_t handle;
#else
    rg_task_msg_t msg;
    int msgWaiting;
    SDL_threadID handle;
#endif
    char name[16];
};

#ifdef RG_ENABLE_PROFILING
typedef struct
{
    void *func_ptr, *caller_ptr;
    int32_t num_calls, run_time;
    int64_t enter_time;
} profile_frame_t;

static struct
{
    int64_t time_started;
    int32_t total_frames;
    rg_mutex_t *lock;
    profile_frame_t frames[512];
} *profile;
#endif

// The trace will survive a software reset
#if CONFIG_IDF_TARGET_ESP32P4
// Keep the retained layout identical across launcher, factory and game apps.
RTC_NOINIT_ATTR rg_sdio_session_t rg_sdio_session;
#endif
static RTC_NOINIT_ATTR panic_trace_t panicTrace;
// static RTC_NOINIT_ATTR boot_config_t bootConfig;
static RTC_NOINIT_ATTR time_t rtcValue;
static bool panicTraceCleared = false;
static bool exitCalled = false;
static int overclockLevel, overclockMhz;
static int requestedOverclockLevel;
static uint32_t indicators;
static rg_color_t ledColor = -1;
static rg_color_t ledOverride = C_NONE;
static rg_mutex_t *ledLock;
static bool hapticEnabled = true;
static int hapticStrength = 100;
static rg_stats_t statistics;
static rg_app_t app;
// Slot 0 is reserved, so this is one more than the number of concurrent rg_task_create()
// tasks. Continuous playback adds a next-track worker/source and reactive lighting.
#if RG_MEDIA_DUAL_CORE || (defined(RG_SEPARATE_DISPLAY_AUDIO) && RG_SEPARATE_DISPLAY_AUDIO)
static rg_task_t tasks[20];
#else
static rg_task_t tasks[16];
#endif
#if defined(ESP_PLATFORM) && defined(RG_GPIO_VIBRATOR)
static esp_timer_handle_t hapticTimer;
#endif

static const char *SETTING_BOOT_NAME = "BootName";
static const char *SETTING_BOOT_ARGS = "BootArgs";
static const char *SETTING_BOOT_FLAGS = "BootFlags";
static const char *SETTING_TIMEZONE = "Timezone";
static const char *SETTING_INDICATOR_MASK = "Indicators";
static const char *SETTING_HAPTIC_ENABLE = "HapticEnable";
static const char *SETTING_HAPTIC_STRENGTH = "HapticStrength";
static const char *SETTING_SCREEN_DIM = "ScreenDimTimeout";
static const char *SETTING_SCREEN_OFF = "ScreenOffTimeout";
static const char *SETTING_OVERCLOCK = "OverclockLevel";

typedef enum
{
    SCREEN_TIMEOUT_STATE_AWAKE,
    SCREEN_TIMEOUT_STATE_DIMMED,
    SCREEN_TIMEOUT_STATE_OFF,
} screen_timeout_state_t;

static screen_timeout_state_t screen_timeout_state = SCREEN_TIMEOUT_STATE_AWAKE;
static int screen_saved_backlight = -1;
// rg_task_delay() is called from every task in the firmware, and screen_timeout_tick()
// hangs off it. Waking the screen dispatches RG_EVENT_REDRAW, which makes the application
// redraw its entire UI -- on whichever stack happened to call rg_task_delay() first. That
// overflowed rg_sysmon's 3 KB stack. The tick also polls input and reads settings, neither
// of which is safe to do from several tasks at once. Both problems go away by pinning the
// whole thing to the task that called rg_system_init(), which is the task that owns the UI.
#if defined(ESP_PLATFORM)
static TaskHandle_t screen_timeout_owner;
#endif
static int64_t screen_last_activity = 0;
static bool screen_timeout_wait_release = false;
// Set while something long and uninterruptible is on screen (a firmware update, say). Those loops
// draw progress but never read the gamepad, so the timeout would dim and then blank the screen
// mid-operation with no way for the user to bring it back.
static bool screen_timeout_inhibited = false;

static void screen_timeout_tick(void);

static void load_haptic_settings(void)
{
    hapticEnabled = rg_settings_get_boolean(NS_GLOBAL, SETTING_HAPTIC_ENABLE, true);
    hapticStrength = RG_MIN(100, RG_MAX(10, (int)rg_settings_get_number(NS_GLOBAL, SETTING_HAPTIC_STRENGTH, 100)));
}

#if defined(ESP_PLATFORM) && defined(RG_GPIO_VIBRATOR)
static int get_haptic_level(bool on)
{
    int level = on ? 1 : 0;
#if defined(RG_GPIO_VIBRATOR_INVERT)
    level = !level;
#endif
    return level;
}

static void haptic_timer_cb(void *arg)
{
    (void)arg;
    gpio_set_level(RG_GPIO_VIBRATOR, get_haptic_level(false));
}

static bool haptic_timer_init(void)
{
    if (hapticTimer || RG_GPIO_VIBRATOR == GPIO_NUM_NC)
        return hapticTimer != NULL;

    const esp_timer_create_args_t timer_args = {
        .callback = haptic_timer_cb,
        .name = "haptic",
    };
    return esp_timer_create(&timer_args, &hapticTimer) == ESP_OK;
}
#endif

#if defined(ESP_PLATFORM) && defined(RG_GPIO_LED) && defined(RG_GPIO_LED_WS2812)
#ifndef RG_GPIO_LED_RMT_CHANNEL
#define RG_GPIO_LED_RMT_CHANNEL RMT_CHANNEL_0
#endif

#define WS2812_RESOLUTION_HZ 20000000
#define WS2812_T0H_TICKS     8
#define WS2812_T0L_TICKS     17
#define WS2812_T1H_TICKS     16
#define WS2812_T1L_TICKS     9

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0)
static rmt_channel_handle_t led_rmt_channel;
static rmt_encoder_handle_t led_rmt_encoder;
#else
static rmt_channel_t led_rmt_channel = RG_GPIO_LED_RMT_CHANNEL;
#endif
static bool led_rmt_initialized;
// Consecutive transmit failures, and the latch that stops us retrying a dead LED forever.
static int led_rmt_failures;
static bool led_rmt_disabled;
static uint8_t brightness = 150;

static inline uint8_t scale(uint8_t v, uint8_t amount)
{
    return ((uint16_t)v * amount + 127) / 255;
}

static inline uint8_t gamma8(uint8_t x)
{
    return powf(x / 255.0f, 2.2f) * 255.0f;
}

static void led_rgb565_to_pixel(rg_color_t color, uint8_t data[3])
{
    uint16_t rgb565 = color > 0 ? color : 0;
    uint8_t r5 = (rgb565 >> 11) & 0x1F;
    uint8_t g6 = (rgb565 >> 5) & 0x3F;
    uint8_t b5 = rgb565 & 0x1F;
    // Gamma converts the perceptual 8bit value to the LED's linear duty cycle, brightness is then
    // a plain linear dimmer. Scaling before the gamma would apply (brightness/255)^2.2 instead,
    // which dims a lot more than asked for.
    uint8_t r8 = scale(gamma8((r5 << 3) | (r5 >> 2)), brightness);
    uint8_t g8 = scale(gamma8((g6 << 2) | (g6 >> 4)), brightness);
    uint8_t b8 = scale(gamma8((b5 << 3) | (b5 >> 2)), brightness);

#if defined(RG_GPIO_LED_WS2812_RGB)
    // Some SK6812/WS2812C variants expect plain RGB byte order instead.
    data[0] = r8;
    data[1] = g8;
    data[2] = b8;
#else
    // WS2812/WS2812B use GRB byte order.
    data[0] = g8;
    data[1] = r8;
    data[2] = b8;
#endif
}

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0)
/** Destroy the channel so its internal transaction bookkeeping starts clean. */
static void led_rmt_teardown(void)
{
    if (led_rmt_channel)
    {
        rmt_disable(led_rmt_channel);
        if (rmt_del_channel(led_rmt_channel) != ESP_OK)
        {
            // Dropping the handle would leak the channel and its RMT memory blocks for good.
            // Keep it and stop using the LED instead.
            RG_LOGE("Could not release the RMT channel, disabling the status LED");
            led_rmt_disabled = true;
            return;
        }
        led_rmt_channel = NULL;
    }

    if (led_rmt_encoder)
    {
        rmt_del_encoder(led_rmt_encoder);
        led_rmt_encoder = NULL;
    }

    led_rmt_initialized = false;
}
#endif

static bool led_rmt_init(void)
{
    if (led_rmt_disabled)
        return false;
    if (led_rmt_initialized || RG_GPIO_LED == GPIO_NUM_NC)
        return led_rmt_initialized;

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0)
    rmt_tx_channel_config_t channel_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .gpio_num = RG_GPIO_LED,
        // A single pixel is 24 symbols, and the ESP32-S3 allocates these in blocks of 48 out of
        // a pool shared by all 4 TX channels. Asking for 128 rounds up to 3 blocks for nothing.
        .mem_block_symbols = 64,
        .resolution_hz = WS2812_RESOLUTION_HZ,
        .trans_queue_depth = 1,
    };
    rmt_bytes_encoder_config_t encoder_config = {
        .bit0 = {
            .level0 = 1,
            .duration0 = WS2812_T0H_TICKS,
            .level1 = 0,
            .duration1 = WS2812_T0L_TICKS,
        },
        .bit1 = {
            .level0 = 1,
            .duration0 = WS2812_T1H_TICKS,
            .level1 = 0,
            .duration1 = WS2812_T1L_TICKS,
        },
        .flags.msb_first = 1,
    };

    if (rmt_new_tx_channel(&channel_config, &led_rmt_channel) != ESP_OK)
        return false;
    if (rmt_new_bytes_encoder(&encoder_config, &led_rmt_encoder) != ESP_OK)
        return false;
    if (rmt_enable(led_rmt_channel) != ESP_OK)
        return false;
#else
    rmt_config_t config = RMT_DEFAULT_CONFIG_TX(RG_GPIO_LED, RG_GPIO_LED_RMT_CHANNEL);
    config.clk_div = 4;
    config.mem_block_num = 1;

    if (rmt_config(&config) != ESP_OK)
        return false;
    if (rmt_driver_install(config.channel, 0, 0) != ESP_OK)
        return false;
#endif

    led_rmt_initialized = true;
    return true;
}

static bool led_rmt_set_color(rg_color_t color)
{
    uint8_t data[3];

    if (!led_rmt_init())
        return false;

    led_rgb565_to_pixel(color, data);

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0)
    rmt_transmit_config_t tx_config = {
        .loop_count = 0,
    };

    if (rmt_transmit(led_rmt_channel, led_rmt_encoder, data, sizeof(data), &tx_config) != ESP_OK)
        return false;

    // rmt_tx_wait_all_done() takes milliseconds and applies pdMS_TO_TICKS() itself. Passing
    // pdMS_TO_TICKS() in was a double conversion: with the 100 Hz tick rate this firmware
    // uses, pdMS_TO_TICKS(5) is 0, so the wait expired before the transfer could possibly
    // finish -- every single time. A 24-bit frame needs about 30 us; 50 ms is only ever
    // reached when something has genuinely gone wrong.
    if (rmt_tx_wait_all_done(led_rmt_channel, 50) != ESP_OK)
    {
        // esp_driver_rmt returns from a timed-out wait *before* decrementing its
        // num_trans_inflight counter, so from then on every wait needs one more completion
        // than will ever arrive: a single timeout wedges the channel permanently. That
        // counter lives inside the channel object, so disabling and re-enabling cannot clear
        // it -- the channel has to be destroyed and rebuilt.
        led_rmt_failures++;
        if (led_rmt_failures <= 3)
            RG_LOGW("RMT transmit did not complete, rebuilding the LED channel (%d)",
                    led_rmt_failures);

        led_rmt_teardown();

        if (led_rmt_failures >= 8)
        {
            // Something is wrong with the pin or the part. Rebuilding the channel once a
            // second forever is just noise, so stop driving it.
            RG_LOGE("Giving up on the status LED after %d failures", led_rmt_failures);
            led_rmt_disabled = true;
        }
        return false;
    }

    led_rmt_failures = 0;
#else
    rmt_item32_t items[24];
    int item = 0;

    for (int byte = 0; byte < 3; byte++)
    {
        for (int bit = 7; bit >= 0; bit--)
        {
            bool value = data[byte] & (1 << bit);
            items[item].level0 = 1;
            items[item].duration0 = value ? WS2812_T1H_TICKS : WS2812_T0H_TICKS;
            items[item].level1 = 0;
            items[item].duration1 = value ? WS2812_T1L_TICKS : WS2812_T0L_TICKS;
            item++;
        }
    }

    if (rmt_write_items(led_rmt_channel, items, RG_COUNT(items), true) != ESP_OK)
        return false;
    if (rmt_wait_tx_done(led_rmt_channel, pdMS_TO_TICKS(100)) != ESP_OK)
        return false;
#endif

    // Reset/latch. The original WS2812B only needs 50us, but the WS2812B-V5 and 2020 parts found
    // on current ESP32-S3 boards need 280us. Latch too early and the chip treats the next frame as
    // a continuation of this one, so the bytes land in the wrong channels and the color is wrong.
    esp_rom_delay_us(300);
    return true;
}
#endif

static int get_default_cpu_mhz(void)
{
#if defined(CONFIG_ESP32_DEFAULT_CPU_FREQ_MHZ)
    return CONFIG_ESP32_DEFAULT_CPU_FREQ_MHZ;
#elif defined(CONFIG_ESP32S3_DEFAULT_CPU_FREQ_MHZ)
    return CONFIG_ESP32S3_DEFAULT_CPU_FREQ_MHZ;
#elif defined(CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ)
    return CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
#else
    return 240;
#endif
}

static float get_audio_clock_correction(void)
{
    float correction = 1.f;

#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3
    if (overclockMhz > 0)
    {
        bool use_independent_clock = false;

    #if CONFIG_IDF_TARGET_ESP32
        const rg_audio_sink_t *sink = rg_audio_get_sink();
        // ESP32 external I2S uses APLL, which does not follow the CPU overclock.
        use_independent_clock = sink && strcmp(sink->name, "Ext DAC") == 0;
    #endif

        if (!use_independent_clock)
            correction = (float)get_default_cpu_mhz() / overclockMhz;
    }
#endif

    return correction;
}

static void update_audio_sample_rate(void)
{
    int sampleRate = roundf(app.sampleRate * app.speed * get_audio_clock_correction());
    rg_audio_set_sample_rate(RG_MAX(1, sampleRate));
}

#define logbuf_putc(buf, c) (buf)->console[(buf)->cursor++] = c, (buf)->cursor %= RG_LOGBUF_SIZE;
#define logbuf_puts(buf, str) for (const char *ptr = str; *ptr; ptr++) logbuf_putc(buf, *ptr);


static inline void begin_panic_trace(const char *context, const char *message)
{
    panicTrace.magicWord = RG_STRUCT_MAGIC;
    panicTrace.statistics = statistics;
    strncpy(panicTrace.configNs, app.configNs ?: "(none)", sizeof(panicTrace.configNs) - 1);
    strncpy(panicTrace.message, message ?: "(none)", sizeof(panicTrace.message) - 1);
    strncpy(panicTrace.context, context ?: "(none)", sizeof(panicTrace.context) - 1);
    panicTrace.configNs[sizeof(panicTrace.configNs) - 1] = 0;
    panicTrace.message[sizeof(panicTrace.message) - 1] = 0;
    panicTrace.context[sizeof(panicTrace.context) - 1] = 0;
    logbuf_puts(&panicTrace, "\n\n*** PANIC TRACE: ***\n\n");
}

IRAM_ATTR void esp_panic_putchar_hook(char c)
{
    if (panicTrace.magicWord != RG_STRUCT_MAGIC)
        begin_panic_trace("esp_panic", NULL);
    logbuf_putc(&panicTrace, c);
}

static bool update_boot_config(const char *partition, const char *name, const char *args, uint32_t flags)
{
    if (app.initialized)
    {
        rg_settings_set_string(NS_BOOT, SETTING_BOOT_NAME, name);
        rg_settings_set_string(NS_BOOT, SETTING_BOOT_ARGS, args);
        rg_settings_set_number(NS_BOOT, SETTING_BOOT_FLAGS, flags);
        rg_settings_commit();
    }
    else
    {
        rg_storage_delete(RG_BASE_PATH_CONFIG "/boot.json");
    }
#if defined(ESP_PLATFORM)
    // Check if the OTA settings are already correct, and if so do not call esp_ota_set_boot_partition
    // This is simply to avoid an unecessary flash write...
    const esp_partition_t *current = esp_ota_get_boot_partition();
    const esp_partition_t *target = partition ? esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, partition) : NULL;
    if (partition && !target)
    {
        RG_LOGE("Could not find app partition '%s'!", partition);
        return false;
    }
    if (target && (!current || current->address != target->address))
    {
        esp_err_t err = esp_ota_set_boot_partition(target);
        if (err != ESP_OK)
        {
            RG_LOGE("esp_ota_set_boot_partition returned 0x%02X!", err);
            return false;
        }
    }
#endif
    return true;
}

static const char *resolve_switch_partition(const char *partition)
{
#if defined(ESP_PLATFORM)
    if (!partition)
    {
        const esp_partition_t *factory = esp_partition_find_first(
                ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
        if (!factory)
        {
            RG_LOGE("Could not find factory app partition!");
            return NULL;
        }
        return factory->label;
    }
#endif
    return partition;
}

static void update_memory_statistics(void)
{
#ifdef ESP_PLATFORM
    multi_heap_info_t heap_info;
    heap_caps_get_info(&heap_info, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    statistics.freeMemoryInt = heap_info.total_free_bytes;
    statistics.freeBlockInt = heap_info.largest_free_block;
    statistics.totalMemoryInt = heap_info.total_free_bytes + heap_info.total_allocated_bytes;
    heap_caps_get_info(&heap_info, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    statistics.freeMemoryExt = heap_info.total_free_bytes;
    statistics.freeBlockExt = heap_info.largest_free_block;
    statistics.totalMemoryExt = heap_info.total_free_bytes + heap_info.total_allocated_bytes;

    statistics.freeStackMain = uxTaskGetStackHighWaterMark(tasks[0].handle);
#else
    statistics.freeMemoryInt = statistics.freeBlockInt = statistics.totalMemoryInt = (1 << 28);
    statistics.freeMemoryExt = statistics.freeBlockExt = statistics.totalMemoryExt = (1 << 28);
#endif
}

static void update_statistics(void)
{
    static counters_t counters = {0};
    const counters_t previous = counters;

    rg_display_counters_t display = rg_display_get_counters();
    // rg_audio_counters_t audio = rg_audio_get_counters();

    counters.totalFrames = display.totalFrames;
    counters.fullFrames = display.fullFrames;
    counters.partFrames = display.partFrames;
    counters.busyTime = statistics.busyTime;
    counters.ticks = statistics.ticks;
    counters.updateTime = statistics.lastTick;

    // We prefer to use the tick time for more accurate FPS
    // but if we're not ticking, we need to use current time
    if (counters.ticks == previous.ticks)
        counters.updateTime = rg_system_timer();

    if (counters.ticks && previous.ticks)
    {
        /* ESP32-S3 esp_timer uses the XTAL-backed systimer and remains real
         * microseconds when the experimental BBPLL value changes. */
#if CONFIG_IDF_TARGET_ESP32S3
        const float usPerSecond = 1000000.f;
#else
        const float usPerSecond = 1000000.f * (overclockMhz ? overclockMhz / (float)get_default_cpu_mhz() : 1.f);
#endif
        float totalTime = counters.updateTime - previous.updateTime;
        float totalTimeSecs = totalTime / usPerSecond;
        float busyTime = counters.busyTime - previous.busyTime;
        float ticks = counters.ticks - previous.ticks;
        float fullFrames = counters.fullFrames - previous.fullFrames;
        float partFrames = counters.partFrames - previous.partFrames;
        float frames = counters.totalFrames - previous.totalFrames;

        // A submission may cross a sampling boundary or be a UI redraw.
        // Only emulator ticks count toward guest speed.
        statistics.totalFPS = ticks / totalTimeSecs;
        statistics.skippedFPS = RG_MAX(0.f, ticks - frames) / totalTimeSecs;
        statistics.fullFPS = fullFrames / totalTimeSecs;
        statistics.partialFPS = partFrames / totalTimeSecs;
        statistics.busyPercent = busyTime / totalTime * 100.f;
        statistics.speedPercent = app.tickRate > 0 ? (statistics.totalFPS / rg_system_get_native_rate() * 100.f) : 100.f;
    }
    statistics.uptime = rg_system_timer() / 1000000;

    update_memory_statistics();
}

static void update_indicators(void)
{
    const uint32_t active = __atomic_load_n(&indicators, __ATOMIC_RELAXED);
    const uint32_t mask = __atomic_load_n(&app.indicatorsMask, __ATOMIC_RELAXED);
    const uint32_t visibleIndicators = active & mask;
    const bool disk_visible = mask & (1u << RG_INDICATOR_ACTIVITY_DISK);
    rg_color_t newColor = 0; // LED off
    // Disk hooks and audio-reactive updates can arrive many times a second. Warning
    // cadence follows time, rather than accelerating with I/O or restarting every read.
    int64_t now = rg_system_timer();

    if (active & (3u << RG_INDICATOR_CRITICAL))
        newColor = (now / 250000 & 1) ? 0 : C_RED;
    else if (visibleIndicators & (1 << RG_INDICATOR_POWER_LOW))
        newColor = (now / 500000 & 1) ? 0 : C_RED;
    else if (__atomic_load_n(&ledOverride, __ATOMIC_ACQUIRE) >= 0)
        newColor = __atomic_load_n(&ledOverride, __ATOMIC_RELAXED);
    else if (disk_visible && (active & (1u << RG_INDICATOR_ACTIVITY_DISK_WRITE)))
        newColor = C_RED;
    else if (disk_visible && (active & (1u << RG_INDICATOR_ACTIVITY_DISK_READ)))
        newColor = C_GREEN;
    else if (visibleIndicators)
        newColor = C_BLUE;

    if (newColor != ledColor)
        rg_system_set_led_color(newColor);
}

static bool battery_is_low(rg_battery_t battery, bool was_low)
{
    // Allow a small recovery margin so voltage fluctuations under load
    // don't repeatedly clear and reassert the warning.
    return battery.present && !battery.charging &&
           battery.level <= RG_BATTERY_LOW_PERCENT + (was_low ? 2.f : 0.f);
}

static void wait_for_monitor_tick(int64_t deadline)
{
    // The normal one-second monitor interval is exactly one full battery
    // blink. Wake on the half-cycle boundaries while a warning is visible
    // so the LED changes even with no disk or media activity.
    while (!exitCalled)
    {
        int64_t now = rg_system_timer();
        if (now >= deadline)
            break;

        int64_t wake = deadline;
#ifdef RG_GPIO_LED
        if (rg_system_get_indicator(RG_INDICATOR_POWER_LOW) &&
            rg_system_get_indicator_mask(RG_INDICATOR_POWER_LOW))
            wake = RG_MIN(wake, (now / 500000 + 1) * 500000);
        if (rg_system_get_indicator(RG_INDICATOR_CRITICAL))
            wake = RG_MIN(wake, (now / 250000 + 1) * 250000);
#endif
        rg_task_delay((wake - now) / 1000 + 1);
        if (wake < deadline && !exitCalled)
            update_indicators();
    }
}

static void system_monitor_task(void *arg)
{
    int64_t nextLoopTime = 0;
    time_t prevTime = time(NULL);

    rg_task_delay(2000);

    while (!exitCalled)
    {
        nextLoopTime = rg_system_timer() + 1000000;
        rtcValue = time(NULL);

        update_statistics();
#ifdef RG_PERF_PROFILE
        if (!rg_perf_replay())
            rg_perf_report();
#endif

        rg_battery_t battery = rg_input_read_battery();
        rg_system_set_indicator(RG_INDICATOR_POWER_LOW,
                                battery_is_low(battery, rg_system_get_indicator(RG_INDICATOR_POWER_LOW)));
        update_indicators();

        // Try to avoid complex conversions that could allocate, prefer rounding/ceiling if necessary.
        rg_system_log(RG_LOG_DEBUG, NULL, "STACK:%d, HEAP:%d+%d (%d+%d), BUSY:%d%%, FPS:%d (S:%d R:%d+%d), BATT:%d",
            statistics.freeStackMain,
            statistics.freeMemoryInt / 1024,
            statistics.freeMemoryExt / 1024,
            statistics.freeBlockInt / 1024,
            statistics.freeBlockExt / 1024,
            (int)roundf(statistics.busyPercent),
            (int)roundf(statistics.totalFPS),
            (int)roundf(statistics.skippedFPS),
            (int)roundf(statistics.partialFPS),
            (int)roundf(statistics.fullFPS),
            (int)roundf((battery.volts * 1000) ?: battery.level));

        // Auto frameskip
        if (!app.frameskipManual && !app.frameskipDisplayOnly && !app.frameskipManaged &&
            statistics.ticks > app.tickRate * 2)
        {
            float speed = statistics.speedPercent / app.speed;
            if (speed > 99.f && statistics.busyPercent < 85.f &&
                app.frameskip > app.frameskipAutoMinimum)
            {
                app.frameskip--;
                RG_LOGI("Reduced frameskip to %d", app.frameskip);
            }
            else if (speed < 96.f && statistics.busyPercent > 85.f && app.frameskip < 5)
            {
                app.frameskip++;
                RG_LOGI("Raised frameskip to %d", app.frameskip);
            }
        }

        if (statistics.lastTick < rg_system_timer() - app.tickTimeout)
        {
            // App hasn't ticked in a while, listen for MENU presses to give feedback to the user
            if (rg_input_wait_for_key(RG_KEY_MENU, true, 1000) && !exitCalled)
            {
                const char *message = "App unresponsive... Hold MENU to quit!";
                // Drawing at this point isn't safe. But the alternative is being frozen...
                rg_gui_draw_text(RG_GUI_CENTER, RG_GUI_CENTER, 0, message, C_RED, C_BLACK, RG_TEXT_BIGGER);
                if (!rg_input_wait_for_key(RG_KEY_MENU, false, 2000) && !exitCalled)
                    RG_PANIC("Application terminated!"); // We're not in a nice state, don't normal exit
            }
        }

        int seconds = (int)difftime(prevTime, rtcValue);
        if (abs(seconds) > 60)
        {
            RG_LOGI("System time suddenly changed %d seconds.", seconds);
            rg_system_save_time(); // Not sure if this is thread safe...
        }
        prevTime = rtcValue;

        wait_for_monitor_tick(nextLoopTime);
    }
}

static void enter_recovery_mode(void)
{
    RG_LOGW("Entering recovery mode...\n");

    // FIXME: At this point we don't have valid settings, we should find way to get the user's language...
    const rg_gui_option_t options[] = {
        {0, _("Reset all settings"), NULL, RG_DIALOG_FLAG_NORMAL, NULL},
        {1, _("Reboot to factory "), NULL, RG_DIALOG_FLAG_NORMAL, NULL},
        {2, _("Reboot to launcher"), NULL, RG_DIALOG_FLAG_NORMAL, NULL},
        RG_DIALOG_END,
    };
    while (true)
    {
        switch (rg_gui_dialog(_("Recovery mode"), options, -1))
        {
        case 0:
            rg_settings_reset();
            rg_system_clear_cache();
            break;
        case 1:
            rg_system_switch_app(RG_APP_FACTORY, 0, 0, 0);
        case 2:
        default:
            rg_system_exit();
        }
    }
}

static void platform_init(void)
{
    // Must exist before any task can reach rg_system_set_led_color().
    ledLock = rg_mutex_create();

#if defined(ESP_PLATFORM)
    // At boot time those pins are muxed to JTAG and can interfere with other things.
    #if CONFIG_IDF_TARGET_ESP32
        gpio_reset_pin(GPIO_NUM_12);
        gpio_reset_pin(GPIO_NUM_13);
        gpio_reset_pin(GPIO_NUM_14);
        gpio_reset_pin(GPIO_NUM_15);
    #endif
    // Setup all SPI CS lines here in case we have a shared bus. A floating device could cause
    // problems during the initialization of the first peripherals...
    #if defined(RG_SCREEN_HOST) && defined(RG_GPIO_LCD_CS)
        gpio_set_direction(RG_GPIO_LCD_CS, GPIO_MODE_OUTPUT);
        gpio_set_level(RG_GPIO_LCD_CS, 1);
    #endif
    #if defined(RG_STORAGE_SDSPI_HOST) && defined(RG_GPIO_SDSPI_CS)
        gpio_set_direction(RG_GPIO_SDSPI_CS, GPIO_MODE_OUTPUT);
        gpio_set_level(RG_GPIO_SDSPI_CS, 1);
    #endif
    #if defined(RG_GPIO_LED) && defined(RG_GPIO_LED_WS2812)
        led_rmt_set_color(0);
    #elif defined(RG_GPIO_LED)
        gpio_set_direction(RG_GPIO_LED, GPIO_MODE_OUTPUT);
        gpio_set_level(RG_GPIO_LED, 0);
    #endif
    #if defined(RG_GPIO_VIBRATOR)
        if (RG_GPIO_VIBRATOR != GPIO_NUM_NC)
        {
            gpio_set_direction(RG_GPIO_VIBRATOR, GPIO_MODE_OUTPUT);
            gpio_set_level(RG_GPIO_VIBRATOR, get_haptic_level(false));
        }
    #endif
#elif defined(RG_TARGET_SDL2)
    freopen("stdout.txt", "w", stdout);
    freopen("stderr.txt", "w", stderr);
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO|SDL_INIT_AUDIO) < 0)
        RG_PANIC("SDL Init failed!");
#endif

#if defined(RG_CUSTOM_PLATFORM_INIT)
    RG_LOGI("Running platform-specific init...\n");
    RG_CUSTOM_PLATFORM_INIT();
#endif
}

rg_app_t *rg_system_reinit(int sampleRate, const rg_handlers_t *handlers, void *_unused)
{
    if (!app.initialized)
        return rg_system_init(sampleRate, handlers, NULL);

    app.sampleRate = sampleRate;
    if (handlers)
        app.handlers = *handlers;
    update_audio_sample_rate();

    return &app;
}

rg_app_t *rg_system_init(int sampleRate, const rg_handlers_t *handlers, void *_unused)
{
    RG_ASSERT(app.initialized == false, "rg_system_init() was already called.");
    bool enterRecoveryMode = false;
    bool showCrashDialog = false;

    app = (rg_app_t){
        .name = RG_PROJECT_APP,
        .version = RG_PROJECT_VER,
        .buildDate = RG_BUILD_DATE,
        .buildInfo = RG_BUILD_INFO,
        .configNs = RG_PROJECT_APP,
        .bootArgs = NULL,
        .bootFlags = 0,
        .indicatorsMask = (1 << RG_INDICATOR_POWER_LOW),
        .speed = 1.f,
        .sampleRate = sampleRate,
        .tickRate = 60,
        .frameTime = 1000000 / 60,
        .frameskip = 1, // This can be overriden on a per-app basis if needed, do not set 0 here!
        .frameskipAutoMinimum = 1,
        .overclock = 0,
        .tickTimeout = 3000000,
        .lowMemoryMode = false,
        .enWatchdog = true,
        .isColdBoot = true,
        .isLauncher = false,
    #if RG_BUILD_RELEASE
        .isRelease = true,
        .logLevel = RG_LOG_INFO,
    #else
        .isRelease = false,
        .logLevel = RG_LOG_DEBUG,
    #endif
    };

    // Do this very early, may be needed to enable serial console
    platform_init();
#if CONFIG_IDF_TARGET_ESP32P4
    rg_p4_init();
#endif

#if defined(ESP_PLATFORM)
    esp_reset_reason_t r_reason = esp_reset_reason();
    showCrashDialog = (r_reason == ESP_RST_PANIC); // || r_reason == ESP_RST_TASK_WDT ||
                       // r_reason == ESP_RST_INT_WDT || r_reason == ESP_RST_WDT);
    app.isColdBoot = r_reason != ESP_RST_SW;
    tasks[0] = (rg_task_t){.handle = xTaskGetCurrentTaskHandle(), .name = "main"};
#elif defined(RG_TARGET_SDL2)
    tasks[0] = (rg_task_t){.handle = SDL_ThreadID(), .name = "main"};
#endif

    printf("\n========================================================\n");
    printf("%s %s (%s)\n", app.name, app.version, app.buildDate);
    printf(" built for: %s. type: %s\n", RG_TARGET_NAME, app.isRelease ? "release" : "dev");
    printf("========================================================\n\n");

#if defined(RG_ENABLE_USB_MSC)
    if (rg_usb_msc_boot_requested())
        rg_usb_msc_run();
#endif

#ifdef RG_I2C_GPIO_DRIVER
    rg_i2c_init();
    rg_i2c_gpio_init();
#endif

    rg_storage_init();
    rg_input_init();

    // Test for recovery request as early as possible
    for (int timeout = 5, btn; (btn = rg_input_read_gamepad() & RG_RECOVERY_BTN) && timeout >= 0; --timeout)
    {
        RG_LOGW("Button " PRINTF_BINARY_16 " being held down...\n", PRINTF_BINVAL_16(btn));
        enterRecoveryMode = (timeout == 0);
        rg_task_delay(100);
    }

    rg_settings_init(enterRecoveryMode || showCrashDialog);
    rg_input_load_settings();
#if defined(RG_ENABLE_USB_HID_HOST)
    rg_usb_hid_load_settings();
#endif
#if defined(RG_ENABLE_USB_XINPUT)
    rg_usb_xinput_load_settings();
#endif
    int savedOverclock = (int)rg_settings_get_number(NS_GLOBAL, SETTING_OVERCLOCK, 0);
#if CONFIG_IDF_TARGET_ESP32S3
    requestedOverclockLevel = RG_MIN(6, RG_MAX(0, savedOverclock));
#elif CONFIG_IDF_TARGET_ESP32P4
    // An SD card can carry an S3 overclock preference into this target.
    requestedOverclockLevel = 0;
#else
    requestedOverclockLevel = savedOverclock;
#endif
    if (savedOverclock != requestedOverclockLevel)
    {
        rg_settings_set_number(NS_GLOBAL, SETTING_OVERCLOCK, requestedOverclockLevel);
        rg_settings_commit();
    }
    app.configNs = rg_settings_get_string(NS_BOOT, SETTING_BOOT_NAME, app.configNs);
    if (strcmp(app.name, "launcher") != 0) rg_input_load_game_mapping();
    app.bootArgs = rg_settings_get_string(NS_BOOT, SETTING_BOOT_ARGS, app.bootArgs);
    app.bootFlags = rg_settings_get_number(NS_BOOT, SETTING_BOOT_FLAGS, app.bootFlags);
    app.frameskipManual = rg_settings_get_boolean(NS_APP, "FrameskipManual", false);
    app.frameskipValue = RG_MIN(5, RG_MAX(0, (int)rg_settings_get_number(NS_APP, "FrameskipValue", 0)));
    if (app.bootFlags & RG_BOOT_RECOVERY)
    {
        enterRecoveryMode = true;
        app.bootFlags &= ~RG_BOOT_RECOVERY;
        update_boot_config(RG_APP_LAUNCHER, NULL, NULL, 0);
    }
    load_haptic_settings();
    rg_display_init();
    // Asynchronous displays can drop a busy presentation without blocking
    // emulation. Let Auto recover to every frame after a temporary slowdown.
    if (rg_display_uses_frame_copy())
    {
        app.frameskipAutoMinimum = 0;
#if CONFIG_IDF_TARGET_ESP32P4
        // Start at native cadence. A slow panel can drop a presentation
        // independently of the emulator's raster and audio clocks.
        app.frameskip = 0;
#endif
    }
    rg_gui_init();

    if (enterRecoveryMode)
    {
        enter_recovery_mode();
    }
    else if (showCrashDialog)
    {
        RG_LOGE("Recoverying from panic!\n");
        char message[400] = "Application crashed";
        if (panicTrace.magicWord == RG_STRUCT_MAGIC)
        {
            RG_LOGI("Panic log found, saving to sdcard...\n");
            if (panicTrace.message[0] && strcmp(panicTrace.message, "(none)") != 0)
                strcpy(message, panicTrace.message);
            if (rg_system_save_trace(RG_STORAGE_ROOT "/crash.log", 1))
                strcat(message, "\nLog saved to SD Card.");
        }
        rg_display_clear(C_BLUE);
        const rg_gui_option_t options[] = {
            {0, message, NULL, RG_DIALOG_FLAG_MESSAGE, NULL},
            {1, _("Reboot to launcher"), NULL, RG_DIALOG_FLAG_NORMAL, NULL},
            {2, _("Recovery mode"), NULL, RG_DIALOG_FLAG_NORMAL, NULL},
            RG_DIALOG_END,
        };
        if (rg_gui_dialog(_("System Panic!"), options, 1) == 2)
            enter_recovery_mode();
        rg_system_exit();
    }

    rg_update_handle_pending(app.bootArgs);

    memset(&panicTrace, 0, sizeof(panicTrace));
    panicTraceCleared = true;

    update_memory_statistics();
    app.lowMemoryMode = statistics.totalMemoryExt == 0;

    app.indicatorsMask = rg_settings_get_number(NS_GLOBAL, SETTING_INDICATOR_MASK, app.indicatorsMask);
    app.saveSlot = (app.bootFlags & RG_BOOT_SLOT_MASK) >> 4;
    app.romPath = app.bootArgs ?: ""; // For whatever reason some of our code isn't NULL-aware, sigh..
#ifdef RG_PERF_PROFILE
    rg_perf_init();
#endif

    rg_gui_draw_hourglass();
    rg_audio_init(roundf(sampleRate * get_audio_clock_correction()));
#if CONFIG_IDF_TARGET_ESP32P4
    rg_system_reset_frame_clock();
#endif

    rg_system_set_timezone(rg_settings_get_string(NS_GLOBAL, SETTING_TIMEZONE, "EST+5"));
    rg_system_load_time();

    // Do these last to not interfere with panic handling above
    if (handlers)
        app.handlers = *handlers;

#ifdef RG_ENABLE_PROFILING
    RG_LOGI("Profiling has been enabled at compile time!\n");
    profile = rg_alloc(sizeof(*profile), MEM_SLOW);
    profile->lock = rg_mutex_create();
#endif

    if (app.lowMemoryMode)
        rg_gui_alert("External memory not detected", "Boot will continue but it will surely crash...");

    if (app.bootFlags & RG_BOOT_ONCE)
        update_boot_config(RG_APP_LAUNCHER, NULL, NULL, 0);

    // Keep housekeeping away from the emulation/APU core. The I/O core runs it
    // only when the higher-priority audio, USB and display work is idle.
#if defined(ESP_PLATFORM)
    // Captured before app.initialized so no other task can start ticking the screen timeout
    // in the window between the two.
    screen_timeout_owner = xTaskGetCurrentTaskHandle();
#endif

#ifdef RG_PERF_PROFILE
    const size_t monitor_stack = 6 * 1024; // Includes formatted floating-point reports.
#else
    const size_t monitor_stack = 3 * 1024;
#endif
    rg_task_create("rg_sysmon", &system_monitor_task, NULL, monitor_stack, RG_TASK_PRIORITY_5, RG_TASK_AFFINITY_IO);
    app.initialized = true;
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING)
    rg_bt_start();
#endif

    update_memory_statistics();
    RG_LOGI("Available memory: %d/%d + %d/%d", statistics.freeMemoryInt / 1024, statistics.totalMemoryInt / 1024,
            statistics.freeMemoryExt / 1024, statistics.totalMemoryExt / 1024);
    RG_LOGI("Retro-Go ready.\n\n");

    return &app;
}

// The UI, source and next-track workers may create tasks concurrently. Reserve the
// function field atomically and publish it as free only after every other field is reset.
static rg_task_t *task_reserve(void (*func)(void *))
{
    for (size_t i = 1; i < RG_COUNT(tasks); ++i)
    {
        void (*expected)(void *) = NULL;
        if (__atomic_compare_exchange_n(&tasks[i].func, &expected, func, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return &tasks[i];
    }
    return NULL;
}

static void task_release(rg_task_t *task)
{
    // func is the first field. Keep its reservation throughout clearing queue/handle/name.
    memset((uint8_t *)task + sizeof(task->func), 0, sizeof(*task) - sizeof(task->func));
    __atomic_store_n(&task->func, NULL, __ATOMIC_RELEASE);
}

#ifdef ESP_PLATFORM
static void task_wrapper(void *arg)
{
    rg_task_t *task = arg;
    task->handle = xTaskGetCurrentTaskHandle();
    task->queue = xQueueCreate(1, sizeof(rg_task_msg_t));
    (task->func)(task->arg);
    vQueueDelete(task->queue);
    task_release(task);
    vTaskDelete(NULL);
}
#else
static int task_wrapper(void *arg)
{
    rg_task_t *task = arg;
    task->handle = SDL_ThreadID();
    (task->func)(task->arg);
    task_release(task);
    return 0;
}
#endif

rg_task_t *rg_task_create(const char *name, void (*taskFunc)(void *arg), void *arg, size_t stackSize, int priority, int affinity)
{
    RG_ASSERT_ARG(name && taskFunc);
    rg_task_t *task = task_reserve(taskFunc);
    if (!task)
    {
        RG_LOGE("No task slot for '%s'", name);
        return NULL;
    }
    task->arg = arg;
    task->handle = 0;
    strncpy(task->name, name, 15);

#if defined(ESP_PLATFORM)
    TaskHandle_t handle = NULL;
    if (affinity < 0)
        affinity = tskNO_AFFINITY;
    if (xTaskCreatePinnedToCore(task_wrapper, name, stackSize, task, priority, &handle, affinity) == pdPASS)
        return task;
#elif defined(RG_TARGET_SDL2)
    SDL_Thread *thread = SDL_CreateThread(task_wrapper, name, task);
    SDL_DetachThread(thread);
    if (thread)
        return task;
#endif

    RG_LOGE("Task creation failed: name='%s', fn='%p', stack=%d\n", name, taskFunc, (int)stackSize);
    task_release(task);

    return NULL;
}

rg_task_t *rg_task_find(const char *name)
{
    RG_ASSERT_ARG(name);
    for (size_t i = 0; i < RG_COUNT(tasks); ++i)
    {
        if (strncmp(tasks[i].name, name, 16) == 0)
            return &tasks[i];
    }
    return NULL;
}

rg_task_t *rg_task_current(void)
{
#if defined(ESP_PLATFORM)
    TaskHandle_t handle = xTaskGetCurrentTaskHandle();
#elif defined(RG_TARGET_SDL2)
    SDL_threadID handle = SDL_ThreadID();
#endif
    for (size_t i = 0; i < RG_COUNT(tasks); ++i)
    {
        if (tasks[i].handle == handle)
            return &tasks[i];
    }
    return NULL;
}

bool rg_task_send(rg_task_t *task, const rg_task_msg_t *msg)
{
    RG_ASSERT_ARG(task && msg);
#if defined(ESP_PLATFORM)
    if (!task->queue)
        return false;
    return xQueueSend(task->queue, msg, portMAX_DELAY) == pdTRUE;
#elif defined(RG_TARGET_SDL2)
    while (task->msgWaiting > 0)
        continue;
    task->msg = *msg;
    task->msgWaiting = 1;
    return true;
#endif
}

bool rg_task_peek(rg_task_msg_t *out)
{
    rg_task_t *task = rg_task_current();
    bool success = false;
    if (!task || !out)
        return false;
    // task->blocked = true;
#if defined(ESP_PLATFORM)
    if (!task->queue)
        return false;
    success = xQueuePeek(task->queue, out, portMAX_DELAY) == pdTRUE;
#elif defined(RG_TARGET_SDL2)
    while (task->msgWaiting < 1)
        continue;
    *out = task->msg;
#endif
    // task->blocked = false;
    return success;
}

bool rg_task_receive(rg_task_msg_t *out)
{
    rg_task_t *task = rg_task_current();
    bool success = false;
    if (!task || !out)
        return false;
    // task->blocked = true;
#if defined(ESP_PLATFORM)
    if (!task->queue)
        return false;
    success = xQueueReceive(task->queue, out, portMAX_DELAY) == pdTRUE;
#elif defined(RG_TARGET_SDL2)
    while (task->msgWaiting < 1)
        continue;
    *out = task->msg;
    task->msgWaiting = 0;
#endif
    // task->blocked = false;
    return success;
}

size_t rg_task_messages_waiting(rg_task_t *task)
{
    if (!task) task = rg_task_current();
    if (!task)
        return 0;
#if defined(ESP_PLATFORM)
    if (!task->queue)
        return 0;
    return uxQueueMessagesWaiting(task->queue);
#elif defined(RG_TARGET_SDL2)
    return task->msgWaiting;
#endif
}

// bool rg_task_is_blocked(rg_task_t *task)
// {
//     return task->blocked;
// }

void rg_task_delay(uint32_t ms)
{
#if defined(ESP_PLATFORM)
    TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ms && !ticks ? 1 : ticks);
#elif defined(RG_TARGET_SDL2)
    SDL_PumpEvents();
    SDL_Delay(ms);
#endif
    screen_timeout_tick();
}

void rg_task_yield(void)
{
#if defined(ESP_PLATFORM)
    vPortYield();
#elif defined(RG_TARGET_SDL2)
    SDL_PumpEvents();
#endif
}

rg_mutex_t *rg_mutex_create(void)
{
#if defined(ESP_PLATFORM)
    return (rg_mutex_t *)xSemaphoreCreateMutex();
#elif defined(RG_TARGET_SDL2)
    return (rg_mutex_t *)SDL_CreateMutex();
#endif
}

void rg_mutex_free(rg_mutex_t *mutex)
{
    if (!mutex) return;
#if defined(ESP_PLATFORM)
    vSemaphoreDelete((QueueHandle_t)mutex);
#elif defined(RG_TARGET_SDL2)
    SDL_DestroyMutex((SDL_mutex *)mutex);
#endif
}

bool rg_mutex_give(rg_mutex_t *mutex)
{
    RG_ASSERT_ARG(mutex);
#if defined(ESP_PLATFORM)
    return xSemaphoreGive((QueueHandle_t)mutex) == pdPASS;
#elif defined(RG_TARGET_SDL2)
    return SDL_UnlockMutex((SDL_mutex *)mutex) == 0;
#endif
}

bool rg_mutex_take(rg_mutex_t *mutex, int timeoutMS)
{
    RG_ASSERT_ARG(mutex);
#if defined(ESP_PLATFORM)
    int timeout = timeoutMS >= 0 ? pdMS_TO_TICKS(timeoutMS) : portMAX_DELAY;
    return xSemaphoreTake((QueueHandle_t)mutex, timeout) == pdPASS;
#elif defined(RG_TARGET_SDL2)
    return SDL_LockMutex((SDL_mutex *)mutex) == 0;
#endif
}

void rg_system_load_time(void)
{
    time_t time_sec = RG_MAX(rtcValue, RG_BUILD_TIME);
#if 0
    if (rg_i2c_read(0x68, 0x00, data, sizeof(data)))
    {
        RG_LOGI("Time loaded from DS3231\n");
    }
    else
#endif
    void *data_ptr = (void *)&time_sec;
    size_t data_len = sizeof(time_sec);
    if (rg_storage_read_file(RG_BASE_PATH_CACHE "/clock.bin", &data_ptr, &data_len, RG_FILE_USER_BUFFER))
    {
        RG_LOGI("Time loaded from storage\n");
    }
#ifdef ESP_PLATFORM
    settimeofday(&(struct timeval){time_sec, 0}, NULL);
#endif
    time_sec = time(NULL); // Read it back to be sure it worked
    RG_LOGI("Time is now: %s\n", asctime(localtime(&time_sec)));
}

void rg_system_save_time(void)
{
    time_t time_sec = time(NULL);
    // We always save to storage in case the RTC disappears.
    if (rg_storage_write_file(RG_BASE_PATH_CACHE "/clock.bin", (void *)&time_sec, sizeof(time_sec), 0))
    {
        RG_LOGI("System time saved to storage.\n");
    }
#if 0
    if (rg_i2c_write(0x68, 0x00, data, sizeof(data)))
    {
        RG_LOGI("System time saved to DS3231.\n");
    }
#endif
}

void rg_system_set_timezone(const char *TZ)
{
    rg_settings_set_string(NS_GLOBAL, SETTING_TIMEZONE, TZ);
#ifdef ESP_PLATFORM
    setenv("TZ", TZ, 1);
    tzset();
#endif
}

char *rg_system_get_timezone(void)
{
    return rg_settings_get_string(NS_GLOBAL, SETTING_TIMEZONE, NULL);
    // return strdup(getenv("TZ"));
}

rg_app_t *rg_system_get_app(void)
{
    return &app;
}

rg_stats_t rg_system_get_stats(void)
{
    return statistics;
}

#if CONFIG_IDF_TARGET_ESP32P4
static rg_frame_clock_t frame_clock;
static double native_rate = 60.0;
static int frame_debt;
static bool timer_pacing;
#endif

void rg_system_reset_frame_clock(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    rg_frame_clock_init(&frame_clock, native_rate * app.speed);
    frame_clock.deadline = rg_system_timer();
    frame_debt = 0;
    app.frameTime = frame_clock.whole;
    const char *driver = rg_audio_get_driver();
    timer_pacing = app.romPath && *app.romPath && strcmp(app.name, "prboom-go") != 0 &&
                   (!driver || strcmp(driver, "i2s") != 0);
#ifdef RG_PERF_PROFILE
    timer_pacing &= !rg_perf_unpaced();
#endif
#endif
}

double rg_system_get_native_rate(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    return native_rate;
#else
    return app.tickRate;
#endif
}

void rg_system_set_native_rate(double hz)
{
#if CONFIG_IDF_TARGET_ESP32P4
    if (!(hz >= 1 && hz < RG_MAX_FPS + 0.5))
        return;
    if (native_rate != hz || !frame_clock.whole)
    {
        native_rate = hz;
        app.tickRate = (int)(hz + 0.5);
        // Lynx changes the frame length as the display clock changes.
        // Keep the previous deadline and fractional carry across these changes.
        rg_frame_clock_set_rate(&frame_clock, native_rate * app.speed);
        app.frameTime = frame_clock.whole;
    }
#else
    rg_system_set_tick_rate((int)(hz + 0.5));
#endif
}

void rg_system_set_tick_rate(int tickRate)
{
    app.tickRate = RG_MIN(tickRate, RG_MAX_FPS);
#if CONFIG_IDF_TARGET_ESP32P4
    native_rate = app.tickRate > 0 ? app.tickRate : 1;
    rg_system_reset_frame_clock();
#else
    if (app.tickRate > 0)
        app.frameTime = 1000000 / (app.tickRate * app.speed);
    else
        app.frameTime = 1000000;
#endif
}

int rg_system_get_tick_rate(void)
{
    return app.tickRate;
}

#if RG_AUDIO_FRAME_PACING
static uint32_t main_audio_wait_us;

uint32_t rg_system_get_audio_wait_time(void)
{
    return __atomic_load_n(&main_audio_wait_us, __ATOMIC_RELAXED);
}

void rg_system_record_audio_wait(uint32_t microseconds)
{
    if (xTaskGetCurrentTaskHandle() == tasks[0].handle)
        __atomic_fetch_add(&main_audio_wait_us, microseconds, __ATOMIC_RELAXED);
}
#endif

void rg_system_tick(int busyTime)
{
#if CONFIG_IDF_TARGET_ESP32P4
    // I2S backpressure owns the clock for audio-paced games. The timer
    // handles silent sinks, with a carried deadline to absorb tick jitter.
    if (timer_pacing && busyTime > 0)
    {
        const int64_t remaining = rg_frame_clock_advance(&frame_clock, rg_system_timer());
        if (remaining >= 1000)
            rg_task_delay(remaining / 1000);
    }
    // Audio-paced cores can absorb occasional late frames in the PCM ring.
    // Count work on skipped frames too, so a cheap frame repays the debt.
    // Limit credit to a third of a frame and tolerate small clock differences.
    if (app.frameskipManual || app.frameskipDisplayOnly || app.frameskipManaged || app.frameskip)
        frame_debt = 0;
    else
        frame_debt = RG_MAX(-app.frameTime / 3, RG_MIN(app.frameTime, frame_debt + busyTime - app.frameTime - 300));
#endif
    statistics.lastTick = rg_system_timer();
    statistics.busyTime += busyTime;
    statistics.ticks++;
#ifdef RG_PERF_PROFILE
    rg_perf_tick(busyTime, statistics.lastTick);
#endif
    screen_timeout_tick();
    // WDT_RELOAD(WDT_TIMEOUT);
}

static bool screen_timeout_enabled(void)
{
    if (!app.initialized || !app.isLauncher || screen_timeout_inhibited)
        return false;
#if defined(ESP_PLATFORM)
    // Only the UI task drives the timeout; see the note next to screen_timeout_owner.
    if (screen_timeout_owner && xTaskGetCurrentTaskHandle() != screen_timeout_owner)
        return false;
#endif
    return true;
}

static bool screen_timeout_is_active(void)
{
    return screen_timeout_state != SCREEN_TIMEOUT_STATE_AWAKE;
}

static void screen_timeout_store_backlight(void)
{
    if (screen_saved_backlight < 0)
        screen_saved_backlight = rg_display_get_backlight();
}

static void screen_timeout_wake(void)
{
    if (!screen_timeout_is_active())
        return;

    rg_display_set_backlight_raw(screen_saved_backlight < 0 ? rg_display_get_backlight() : screen_saved_backlight);
    screen_saved_backlight = -1;
    screen_timeout_state = SCREEN_TIMEOUT_STATE_AWAKE;
    rg_display_force_redraw();
}

bool rg_system_screen_is_dimmed(void)
{
    return screen_timeout_is_active();
}

void rg_system_set_screen_timeout_inhibit(bool inhibit)
{
    screen_timeout_inhibited = inhibit;

    if (!inhibit)
    {
        // Start the idle countdown from now rather than from whenever the user last pressed a
        // button, otherwise the screen dims the instant a long operation finishes.
        screen_last_activity = rg_system_timer();
        return;
    }

    // If the screen had already dimmed or switched off, bring it back: the caller is about to
    // show progress on it. Waking dispatches a redraw, which the comment next to
    // screen_timeout_owner explains must happen on the UI task only.
#if defined(ESP_PLATFORM)
    if (screen_timeout_owner && xTaskGetCurrentTaskHandle() != screen_timeout_owner)
        return;
#endif
    screen_timeout_wake();
}

uint32_t rg_system_filter_screen_timeout_input(uint32_t joystick)
{
    if (!screen_timeout_enabled())
        return joystick;

    const int64_t now = rg_system_timer();

    if (screen_timeout_wait_release)
    {
        if (joystick & RG_KEY_ANY)
        {
            screen_last_activity = now;
            return 0;
        }
        screen_timeout_wait_release = false;
    }

    if (joystick & RG_KEY_ANY)
    {
        screen_last_activity = now;
        if (screen_timeout_is_active())
        {
            screen_timeout_wake();
            screen_timeout_wait_release = true;
            return 0;
        }
    }

    return joystick;
}

static void screen_timeout_tick(void)
{
    if (!screen_timeout_enabled())
        return;

    const int64_t now = rg_system_timer();

    if (!screen_last_activity)
        screen_last_activity = now;

    rg_system_filter_screen_timeout_input(rg_input_read_gamepad_unfiltered());

    const int dim_timeout = rg_settings_get_number(NS_APP, SETTING_SCREEN_DIM, 30);
    const int off_timeout = rg_settings_get_number(NS_APP, SETTING_SCREEN_OFF, 10);

    if (dim_timeout <= 0)
    {
        screen_timeout_wake();
        return;
    }

    const int64_t idle_ms = (now - screen_last_activity) / 1000;

    if (screen_timeout_state == SCREEN_TIMEOUT_STATE_AWAKE && idle_ms >= dim_timeout * 1000)
    {
        screen_timeout_store_backlight();
        rg_display_set_backlight_raw(1);
        screen_timeout_state = SCREEN_TIMEOUT_STATE_DIMMED;
    }

    if (screen_timeout_state == SCREEN_TIMEOUT_STATE_DIMMED && off_timeout > 0 &&
        idle_ms >= (dim_timeout + off_timeout) * 1000)
    {
        rg_display_set_backlight_raw(0);
        screen_timeout_state = SCREEN_TIMEOUT_STATE_OFF;
    }
}

IRAM_ATTR int64_t rg_system_timer(void)
{
#if defined(ESP_PLATFORM)
    return esp_timer_get_time();
#elif defined(RG_TARGET_SDL2)
    return (SDL_GetPerformanceCounter() * 1000000.f) / SDL_GetPerformanceFrequency();
#endif
}

void rg_system_event(int event, void *arg)
{
    // FIXME: rg_* components should have a way to listen to events too (eg rg_gui receive RG_EVENT_GEOMETRY)
    RG_LOGV("Dispatching event:%d arg:%p", event, arg);
    if (app.handlers.event)
        app.handlers.event(event, arg);
}

static void shutdown_cleanup(bool switching_app)
{
    exitCalled = true;
    rg_system_vibrate(0);                       // Make sure haptics are off before teardown
    rg_display_clear(C_BLACK);                // Let the user know that something is happening
    rg_gui_draw_hourglass();                  // ...
    rg_system_event(RG_EVENT_SHUTDOWN, NULL); // Allow apps to save their state if they want
    rg_network_deinit();                      // Stop Wi-Fi before storage/display teardown
    bool handoff = false;
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING)
    handoff = rg_bt_stop(switching_app);
#endif
    for (int i = 0; rg_task_find("rg_sysmon") && rg_task_find("rg_sysmon") != rg_task_current() && i < 300; i++)
        rg_task_delay(10);                    // Let the monitor task exit before display/input teardown
    rg_audio_deinit();                        // Disable sound ASAP to avoid audio garbage
    // rg_system_save_time();                    // RTC might save to storage, do it before
    rg_storage_deinit();                      // Unmount storage
#ifndef ESP_PLATFORM
    rg_input_wait_for_key(RG_KEY_ALL, 0, -1);
#endif
    rg_input_deinit();                        // Now we can shutdown input
    rg_i2c_deinit();                          // Must be after input, sound, and rtc
    rg_display_deinit();                      // Do this very last to reduce flicker time
#if CONFIG_IDF_TARGET_ESP32P4 && defined(CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE) && defined(RG_ENABLE_NETWORKING)
    rg_hosted_sdio_prepare_restart(handoff);
#endif
}

void rg_system_shutdown(void)
{
    RG_LOGW("Halting system!");
    shutdown_cleanup(false);
#ifdef ESP_PLATFORM
    vTaskSuspendAll();
    while (1)
        ;
#else
    exit(0);
#endif
}

void rg_system_sleep(void)
{
    RG_LOGW("Going to sleep!");
    shutdown_cleanup(false);
    rg_task_delay(1000);
#ifdef ESP_PLATFORM
    esp_deep_sleep_start();
#else
    exit(0);
#endif
}

/**
 * Throw away everything that can be rebuilt from the card's actual contents.
 *
 * Everything under the shared cache folder goes: rom lists, CRC checksums, the saved clock, and any
 * per-emulator cache files (RG_PATH_CACHE_FILE lands there too). Caches that belong to a component
 * rather than to the firmware - the media player's library index, for one - are cleared by the app
 * in response to RG_EVENT_CLEAR_CACHE, because only it knows where they live.
 *
 * Saves, save states, screenshots, cover art, themes, borders and settings are user data and are
 * never touched here.
 */
void rg_system_clear_cache(void)
{
    RG_LOGI("Clearing caches...");

    rg_storage_delete(RG_BASE_PATH_CACHE);
    rg_storage_mkdir(RG_BASE_PATH_CACHE);

    rg_system_event(RG_EVENT_CLEAR_CACHE, NULL);

    rg_storage_commit();
}

static void __attribute__((noreturn)) restart_system(bool switching_app)
{
    RG_LOGW("Restarting system!");
    shutdown_cleanup(switching_app);
#ifdef ESP_PLATFORM
    esp_restart();
#else
    exit(1);
#endif
}

void rg_system_restart(void)
{
    restart_system(false);
}

void rg_system_exit(void)
{
    RG_LOGW("Exiting application!");
    rg_system_switch_app(RG_APP_LAUNCHER, 0, 0, 0);
}

void rg_system_switch_app(const char *partition, const char *name, const char *args, uint32_t flags)
{
    const char *boot_partition = resolve_switch_partition(partition);

    RG_LOGI("Switching to app %s (%s)", boot_partition ?: "-", name ?: "-");

#if defined(ESP_PLATFORM)
    if (!partition && !boot_partition)
        RG_PANIC("Factory app partition not found!");
#endif

    if (update_boot_config(boot_partition, name, args, flags))
        restart_system(partition && !(flags & RG_BOOT_RECOVERY));

    RG_PANIC("Failed to switch app!");
}

bool rg_system_have_app(const char *app)
{
#if defined(ESP_PLATFORM)
    if (!app)
        return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL) != NULL;
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, app) != NULL;
#elif defined(RG_TARGET_SDL2)
    if (!app)
        return false;
    char exe[strlen(app) + 5];
    sprintf(exe, "%s.exe", app);
    return rg_storage_stat(app).is_file || rg_storage_stat(exe).is_file;
#else
    return true;
#endif
}

void rg_system_panic(const char *context, const char *message)
{
    // Call begin_panic_trace first, it will normalize context and message for us
    begin_panic_trace(context, message);
    // Avoid using printf functions in case we're crashing because of a busted stack
    fputs("\n*** RG_PANIC() CALLED IN '", stdout);
    fputs(panicTrace.context, stdout);
    fputs("' ***\n*** ", stdout);
    fputs(panicTrace.message, stdout);
    fputs(" ***\n\n", stdout);
    abort();
}

void rg_system_vlog(int level, const char *context, const char *format, va_list va)
{
    const char *levels[RG_LOG_MAX] = {"=", "error", "warn", "info", "debug", "trace"};
    const char *colors[RG_LOG_MAX] = {"", "\e[31m", "\e[33m", "", "\e[34m", "\e[36m"};
    char buffer[300];
    size_t len = 0;

    if (level >= 0 && level < RG_LOG_MAX)
    {
        if (context)
            len = snprintf(buffer, sizeof(buffer), "[%s] %s: ", levels[level], context);
        else
            len = snprintf(buffer, sizeof(buffer), "[%s] ", levels[level]);
    }

    len += vsnprintf(buffer + len, sizeof(buffer) - len, format, va);

    // Append a newline if needed only when possible
    if (len > 0 && buffer[len - 1] != '\n')
    {
        buffer[len++] = '\n';
        buffer[len] = 0;
    }

    if (panicTraceCleared)
    {
        logbuf_puts(&panicTrace, buffer);
    }

    if (level <= app.logLevel)
    {
    #if RG_LOG_COLORS
        if (level >= 0 && level < RG_LOG_MAX)
        {
            fputs(colors[level], stdout);
            fputs(buffer, stdout);
            fputs("\e[0m", stdout);
        }
        else
    #endif
        {
            fputs(buffer, stdout);
        }
    #ifdef RG_TARGET_SDL2
        fflush(stdout);
    #endif
    }
}

void rg_system_log(int level, const char *context, const char *format, ...)
{
    va_list va;
    va_start(va, format);
    rg_system_vlog(level, context, format, va);
    va_end(va);
}

bool rg_system_save_trace(const char *filename, bool panic_trace)
{
    if (!filename)
        filename = RG_STORAGE_ROOT "/trace.txt";

    RG_LOGI("Saving debug trace to '%s'...\n", filename);
    FILE *fp = fopen(filename, "w");
    if (!fp)
    {
        RG_LOGE("Open file '%s' failed, can't save trace!", filename);
        return false;
    }

    rg_stats_t *stats = panic_trace ? &panicTrace.statistics : &statistics;
    fprintf(fp, "Application: %s (%s)\n", app.name, app.configNs);
    fprintf(fp, "Version: %s\n", app.version);
    fprintf(fp, "Build date: %s\n", app.buildDate);
    fprintf(fp, "Build info: %s\n", app.buildInfo);
    fprintf(fp, "Total memory: %d + %d\n", stats->totalMemoryInt, stats->totalMemoryExt);
    fprintf(fp, "Free memory: %d + %d\n", stats->freeMemoryInt, stats->freeMemoryExt);
    fprintf(fp, "Free block: %d + %d\n", stats->freeBlockInt, stats->freeBlockExt);
    fprintf(fp, "Stack HWM: %d\n", stats->freeStackMain);
    fprintf(fp, "Uptime: %ds (%d ticks)\n", stats->uptime, stats->ticks);
    if (panic_trace && panicTrace.configNs[0])
        fprintf(fp, "Panic configNs: %.16s\n", panicTrace.configNs);
    if (panic_trace && panicTrace.message[0])
        fprintf(fp, "Panic message: %.256s\n", panicTrace.message);
    if (panic_trace && panicTrace.context[0])
        fprintf(fp, "Panic context: %.256s\n", panicTrace.context);
    fputs("\nLog output:\n", fp);
    for (size_t i = 0; i < RG_LOGBUF_SIZE; i++)
    {
        size_t index = (panicTrace.cursor + i) % RG_LOGBUF_SIZE;
        if (panicTrace.console[index])
            fputc(panicTrace.console[index], fp);
    }
    fputs("\n\nEnd of trace\n\n", fp);
    fclose(fp);

    return true;
}

void rg_system_set_indicator(rg_indicator_t indicator, bool on)
{
    const uint32_t bit = 1u << indicator;
    const uint32_t previous = on ? __atomic_fetch_or(&indicators, bit, __ATOMIC_RELAXED) :
                                   __atomic_fetch_and(&indicators, ~bit, __ATOMIC_RELAXED);
    if (!!(previous & bit) != on)
        update_indicators();
}

bool rg_system_get_indicator(rg_indicator_t indicator)
{
    return __atomic_load_n(&indicators, __ATOMIC_RELAXED) & (1u << indicator);
}

void rg_system_set_indicator_mask(rg_indicator_t indicator, bool on)
{
    const uint32_t bit = 1u << indicator;
    if (on)
        __atomic_fetch_or(&app.indicatorsMask, bit, __ATOMIC_RELAXED);
    else
        __atomic_fetch_and(&app.indicatorsMask, ~bit, __ATOMIC_RELAXED);
    update_indicators();
    rg_settings_set_number(NS_GLOBAL, SETTING_INDICATOR_MASK, app.indicatorsMask);
}

bool rg_system_get_indicator_mask(rg_indicator_t indicator)
{
    return __atomic_load_n(&app.indicatorsMask, __ATOMIC_RELAXED) & (1u << indicator);
}

bool rg_system_set_led_color(rg_color_t color)
{
    // Callers live on different tasks: the SD card transaction hook runs on whichever task is doing
    // I/O, while system_monitor_task updates the battery indicator. Without this lock
    // two frames can reach the wire out of order and leave the LED lit in a color that no longer
    // matches ledColor, which then makes update_indicators() skip the correction.
    bool success = true;

    // The SD transaction hook toggles the disk-activity indicator around every single block
    // transfer. With a media player streaming from the card that is thousands of LED frames
    // per second, each one a blocking RMT transmit plus a 300 us latch delay held under this
    // lock -- enough to throttle the SD bus on its own. Colour changes are coalesced so the
    // LED still reflects activity without the driver becoming the bottleneck.
    static int64_t led_last_update;
    const int64_t now = rg_system_timer();

    if (ledLock && !rg_mutex_take(ledLock, 50))
        return false;

    if (color == ledColor)
    {
        if (ledLock) rg_mutex_give(ledLock);
        return true;
    }

    // Rate limited uniformly, including turning the LED off: exempting "off" would still
    // leave one frame per SD transaction. A suppressed change is not forgotten -- ledColor
    // is left stale, so update_indicators() re-drives it, and the periodic sweep in
    // system_monitor_task() guarantees the LED converges within a second at worst.
    if ((now - led_last_update) < 15000)
    {
        if (ledLock) rg_mutex_give(ledLock);
        return true;
    }

    led_last_update = now;

#if defined(ESP_PLATFORM) && defined(RG_GPIO_LED) && defined(RG_GPIO_LED_WS2812)
    success = led_rmt_set_color(color);
#elif defined(ESP_PLATFORM) && defined(RG_GPIO_LED)
    int value = color > 0; // GPIO LED doesn't support colors, so any color = on
    #if defined(RG_GPIO_LED_INVERT)
    value = !value;
    #endif
    if (RG_GPIO_LED != GPIO_NUM_NC)
        success = gpio_set_level(RG_GPIO_LED, value) == ESP_OK;
#endif

    // Only publish the new state once the LED actually took it, otherwise a failed transmit would
    // be remembered as applied and never retried.
    if (success)
        ledColor = color;

    if (ledLock)
        rg_mutex_give(ledLock);

    return success;
}

rg_color_t rg_system_get_led_color(void)
{
    return ledColor;
}

void rg_system_set_led_override(rg_color_t color)
{
    __atomic_store_n(&ledOverride, color, __ATOMIC_RELEASE);
    update_indicators();
}

bool rg_system_set_haptic(bool on)
{
#if defined(ESP_PLATFORM) && defined(RG_GPIO_VIBRATOR)
    if (RG_GPIO_VIBRATOR != GPIO_NUM_NC)
        return gpio_set_level(RG_GPIO_VIBRATOR, get_haptic_level(on)) == ESP_OK;
#endif
    return true;
}

bool rg_system_get_haptic_enabled(void)
{
    return hapticEnabled;
}

void rg_system_set_haptic_enabled(bool enabled)
{
    hapticEnabled = enabled;
    rg_settings_set_boolean(NS_GLOBAL, SETTING_HAPTIC_ENABLE, enabled);
    if (!enabled)
        rg_system_vibrate(0);
}

int rg_system_get_haptic_strength(void)
{
    return hapticStrength;
}

void rg_system_set_haptic_strength(int strength)
{
    hapticStrength = RG_MIN(100, RG_MAX(10, strength));
    rg_settings_set_number(NS_GLOBAL, SETTING_HAPTIC_STRENGTH, hapticStrength);
}

void rg_system_vibrate(int duration_ms)
{
#if defined(ESP_PLATFORM) && defined(RG_GPIO_VIBRATOR)
    if (RG_GPIO_VIBRATOR == GPIO_NUM_NC)
        return;
    if (duration_ms <= 0)
    {
        if (hapticTimer)
            esp_timer_stop(hapticTimer);
        rg_system_set_haptic(false);
        return;
    }
    if (!hapticEnabled)
        return;
    if (!haptic_timer_init())
        return;

    duration_ms = RG_MAX(1, duration_ms * hapticStrength / 100);
    esp_timer_stop(hapticTimer);
    rg_system_set_haptic(true);
    esp_timer_start_once(hapticTimer, (uint64_t)duration_ms * 1000);
#else
    (void)duration_ms;
#endif
}

void rg_system_set_log_level(rg_log_level_t level)
{
    if (level >= 0 && level < RG_LOG_MAX)
        app.logLevel = level;
    else
        RG_LOGE("Invalid log level %d", level);
}

int rg_system_get_log_level(void)
{
    return app.logLevel;
}

void rg_system_set_frameskip(bool manual, int value)
{
    app.frameskipValue = RG_MIN(5, RG_MAX(0, value));
    if (app.frameskipManual && !manual)
        app.frameskip = app.frameskipAutoMinimum;
    app.frameskipManual = manual;
    rg_settings_set_boolean(NS_APP, "FrameskipManual", manual);
    rg_settings_set_number(NS_APP, "FrameskipValue", app.frameskipValue);
}

int rg_system_get_frameskip(void)
{
    return app.frameskipManual ? app.frameskipValue : app.frameskipDisplayOnly ? 0 : app.frameskip;
}

int rg_system_get_next_frameskip(bool behind)
{
    int skip = rg_system_get_frameskip();
#if CONFIG_IDF_TARGET_ESP32P4
    // An isolated late draw needn't cost the next raster when the average
    // work still fits. Display-only cores have their own render budgets.
    behind = behind && frame_debt > 0;
#endif
    return !app.frameskipManual && !app.frameskipDisplayOnly && !app.frameskipManaged &&
           skip == 0 && behind ? 1 : skip;
}

void rg_system_set_app_speed(float speed)
{
    float newSpeed = RG_MIN(2.5f, RG_MAX(0.5f, speed));
    if (newSpeed == app.speed)
        return;
    if (!app.frameskipManual && !app.frameskipManaged)
        app.frameskip = newSpeed == 1.f ? app.frameskipAutoMinimum : (int)((newSpeed - 0.5f) * 3);
    app.speed = newSpeed;
#if CONFIG_IDF_TARGET_ESP32P4
    rg_system_reset_frame_clock();
#else
    app.frameTime = 1000000.f / (app.tickRate * newSpeed);
#endif
    update_audio_sample_rate();
    rg_system_event(RG_EVENT_SPEEDUP, NULL);
}

float rg_system_get_app_speed(void)
{
    return app.speed;
}

void rg_system_set_overclock(int level)
{
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3
    // None of this is documented by espressif but there are comments to be found in the file `rtc_clk.c` and `clk_tree_ll.h`
    extern void rom_i2c_writeReg(uint8_t block, uint8_t host_id, uint8_t reg_add, uint8_t data);
    extern uint8_t rom_i2c_readReg(uint8_t block, uint8_t host_id, uint8_t reg_add);
    extern int uart_set_baudrate(int uart_num, uint32_t baud_rate);
    extern uint64_t esp_rtc_get_time_us(void);
    extern unsigned xthal_get_ccount(void);
    extern void ets_update_cpu_frequency(uint32_t ticks_per_us);
    // #include "driver/uart.h"
#if CONFIG_IDF_TARGET_ESP32
    #define I2C_BBPLL                   0x66
    #define I2C_BBPLL_HOSTID               4
    #define I2C_BBPLL_OC_DIV_7_0           3    // This is the PLL divider to get the CPU clock (our main concern)
    #define OC_MAX_LEVEL                   6
    #define OC_MIN_LEVEL                  -5
    #define OC_DIV7_MULTIPLIER             5
#else // CONFIG_IDF_TARGET_ESP32S3
    #define I2C_BBPLL                   0x66
    #define I2C_BBPLL_HOSTID               1
    #define I2C_BBPLL_OC_DIV_7_0           3
    #define OC
    /* Experimental only: 240 + (level * 10), up to approximately 300 MHz.
     * The launcher and boot/storage initialization always remain at level 0. */
    #define OC_MAX_LEVEL                   6
    #define OC_MIN_LEVEL                   0
    #define OC_DIV7_MULTIPLIER             1
#endif
    if (level < OC_MIN_LEVEL || level > OC_MAX_LEVEL)
    {
        int requested = level;
        level = RG_MIN(OC_MAX_LEVEL, RG_MAX(OC_MIN_LEVEL, level));
        RG_LOGW("Overclock level %d clamped to %d (min:%d max:%d)",
                requested, level, OC_MIN_LEVEL, OC_MAX_LEVEL);
    }
    requestedOverclockLevel = level;

    /* Never change the BBPLL in the launcher. Keep browsing, settings, SD
     * discovery and app handoff on the supported 240 MHz clock. */
    if (strcmp(app.name, "launcher") == 0 || app.isLauncher)
    {
        overclockLevel = 0;
        overclockMhz = 0;
        if (app.initialized)
        {
            rg_settings_set_number(NS_GLOBAL, SETTING_OVERCLOCK, requestedOverclockLevel);
            rg_settings_commit();
        }
        RG_LOGI("Experimental overclock level %d saved for emulators; launcher remains at %dMhz",
                requestedOverclockLevel, get_default_cpu_mhz());
        return;
    }
    static int original_div7_0 = -1;
    if (original_div7_0 == -1)
        original_div7_0 = rom_i2c_readReg(I2C_BBPLL, I2C_BBPLL_HOSTID, I2C_BBPLL_OC_DIV_7_0);
    uint8_t div7_0 = original_div7_0 + (level * OC_DIV7_MULTIPLIER);
    rom_i2c_writeReg(I2C_BBPLL, I2C_BBPLL_HOSTID, I2C_BBPLL_OC_DIV_7_0, div7_0);
    rg_task_delay(20);

    // RTC clock isn't affected by the CPU or APB clocks, so it remains our only reliable time measurement
    uint64_t t = esp_rtc_get_time_us(); // The - 10000 is to account for time wasted on mutexes
    uint32_t cc = xthal_get_ccount(); // Obtain it *after* calling esp_rtc_get_time_us because it is slow
    rg_usleep(100000);
    int real_mhz = (double)(xthal_get_ccount() - cc) / (esp_rtc_get_time_us() - t);

    /* Keep ROM delay loops and driver timing bookkeeping synchronized with
     * the measured experimental CPU frequency. */
    ets_update_cpu_frequency(real_mhz);

#if CONFIG_IDF_TARGET_ESP32
    uart_set_baudrate(0, 115200.0 * ((float)get_default_cpu_mhz() / real_mhz));
    // esp_timer_impl_update_apb_freq(80.0 / 240.0 * real_mhz);
    // ets_update_cpu_frequency(real_mhz);
#endif

    overclockLevel = level;
    overclockMhz = real_mhz;
    if (app.initialized)
    {
        update_audio_sample_rate();
        rg_settings_set_number(NS_GLOBAL, SETTING_OVERCLOCK, level);
        rg_settings_commit();
    }

    RG_LOGW("Overclock level %d applied: %dMhz", level, real_mhz);
#else
    RG_LOGE("Overclock not supported on this platform!");
#endif
}

int rg_system_get_overclock(void)
{
    // The launcher edits the saved preference; games report the applied clock.
    return app.isLauncher || strcmp(app.name, "launcher") == 0
        ? requestedOverclockLevel : overclockLevel;
}

void rg_system_apply_saved_overclock(void)
{
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3
    if (!app.isLauncher && strcmp(app.name, "launcher") != 0 &&
        requestedOverclockLevel != overclockLevel)
        rg_system_set_overclock(requestedOverclockLevel);
#endif
}

static int suspend_experimental_overclock(void)
{
    int restoreLevel = overclockLevel;
    if (restoreLevel != 0)
    {
        int requested = requestedOverclockLevel;
        bool initialized = app.initialized;
        app.initialized = false;
        rg_system_set_overclock(0);
        app.initialized = initialized;
        requestedOverclockLevel = requested;
    }
    return restoreLevel;
}

static void restore_experimental_overclock(int level)
{
    if (level != 0)
    {
        int requested = requestedOverclockLevel;
        bool initialized = app.initialized;
        app.initialized = false;
        rg_system_set_overclock(level);
        app.initialized = initialized;
        requestedOverclockLevel = requested;
    }
}

int rg_system_get_cpu_speed(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    if (rg_p4_caps()->cpu_hz)
        return rg_p4_caps()->cpu_hz / 1000000;
#endif
    if (overclockMhz)
        return overclockMhz;
    return get_default_cpu_mhz();
}

char *rg_emu_get_path(rg_path_type_t pathType, const char *filename)
{
    size_t capacity = RG_PATH_MAX + 1;
#ifdef RG_PERF_PROFILE
    if (rg_perf_replay())
        capacity += sizeof("/bench") - 1;
#endif
    char *buffer = malloc(capacity);
    int type = pathType & ~0xFF;
    int slot = pathType & 0xFF;

    if (!buffer)
        RG_PANIC("Out of memory!");

    if (type == RG_PATH_SAVE_STATE || type == RG_PATH_SAVE_SRAM)
        strcpy(buffer, RG_BASE_PATH_SAVES);
    else if (type == RG_PATH_SCREENSHOT)
        strcpy(buffer, RG_BASE_PATH_SAVES);
    else if (type == RG_PATH_ROM_FILE)
        strcpy(buffer, RG_BASE_PATH_ROMS);
    else if (type == RG_PATH_CACHE_FILE)
        strcpy(buffer, RG_BASE_PATH_CACHE);
    else
        strcpy(buffer, RG_STORAGE_ROOT);

#ifdef RG_PERF_PROFILE
    if (rg_perf_replay() && (type == RG_PATH_SAVE_STATE || type == RG_PATH_SAVE_SRAM || type == RG_PATH_SCREENSHOT))
        strcat(buffer, "/bench");
#endif
    if (filename != NULL)
    {
        // Often filename will be an absolute ROM, let's remove that part!
        if (strstr(filename, RG_BASE_PATH_ROMS) == filename)
            filename += strlen(RG_BASE_PATH_ROMS) + 1;

        // TO DO: We probably should append app->name when needed...

        strcat(buffer, "/");
        strcat(buffer, filename);

        if (slot > 0)
            sprintf(buffer + strlen(buffer), "-%d", slot);

        if (type == RG_PATH_SAVE_STATE)
            strcat(buffer, ".sav");
        else if (type == RG_PATH_SAVE_SRAM)
            strcat(buffer, ".sram");
        else if (type == RG_PATH_SCREENSHOT)
            strcat(buffer, ".png");
    }

    // Don't shrink the buffer, we could use the extra space (append extension, etc).
    return buffer;
}

static void emu_update_save_slot(uint8_t slot)
{
    static uint8_t last_written = 0xFF;
    if (slot != last_written)
    {
        char *filename = rg_emu_get_path(RG_PATH_SAVE_STATE + 0xFF, app.romPath);
        if (rg_storage_write_file(filename, (void *)&slot, sizeof(slot), 0))
            last_written = slot;
        free(filename);
    }
    app.saveSlot = slot;

    // Set bootflags to resume from this state on next boot
    if ((app.bootFlags & RG_BOOT_ONCE) == 0)
    {
        app.bootFlags &= ~RG_BOOT_SLOT_MASK;
        app.bootFlags |= app.saveSlot << 4;
        app.bootFlags |= RG_BOOT_RESUME;
        update_boot_config(NULL, app.configNs, app.bootArgs, app.bootFlags);
    }

    rg_storage_commit();
}

bool rg_emu_load_state(uint8_t slot)
{
    if (!app.romPath || !app.handlers.loadState)
    {
        RG_LOGE("No rom or handler defined...\n");
        return false;
    }

    int restoreOverclock = suspend_experimental_overclock();
    char *filename = rg_emu_get_path(RG_PATH_SAVE_STATE + slot, app.romPath);
    bool success = false;

    RG_LOGI("Loading state from '%s'.\n", filename);

    rg_gui_draw_hourglass();

    if (!(success = (*app.handlers.loadState)(filename)))
    {
        RG_LOGE("Load failed!\n");
    }
    else
    {
        emu_update_save_slot(slot);
    }

    free(filename);
    restore_experimental_overclock(restoreOverclock);
    rg_system_reset_frame_clock();

    return success;
}

bool rg_emu_save_state(uint8_t slot)
{
    if (!app.romPath || !app.handlers.saveState)
    {
        RG_LOGE("No rom or handler defined...\n");
        return false;
    }

    int restoreOverclock = suspend_experimental_overclock();
    char *filename = rg_emu_get_path(RG_PATH_SAVE_STATE + slot, app.romPath);
    char tempname[RG_PATH_MAX + 8];
    bool success = false;

    RG_LOGI("Saving state to '%s'.\n", filename);

    rg_system_set_indicator(RG_INDICATOR_ACTIVITY_SYSTEM, 1);
    rg_gui_draw_hourglass();

    if (!rg_storage_mkdir(rg_dirname(filename)))
    {
        RG_LOGE("Unable to create dir, save might fail...\n");
    }

    #define tempname(ext) strcat(strcpy(tempname, filename), ext)

    if ((*app.handlers.saveState)(tempname(".new")))
    {
        rename(filename, tempname(".bak"));

        if (rename(tempname(".new"), filename) == 0)
        {
            remove(tempname(".bak"));
            success = true;
        }
    }

    if (!success)
    {
        RG_LOGE("Save failed!\n");
        rename(filename, tempname(".bak"));
        remove(tempname(".new"));
        rg_gui_alert("Save failed", NULL);
    }
    else
    {
        // Save succeeded, let's take a pretty screenshot for the launcher!
        char *filename = rg_emu_get_path(RG_PATH_SCREENSHOT + slot, app.romPath);
        rg_emu_screenshot(filename, rg_display_get_width() / 2, 0);
        free(filename);
        emu_update_save_slot(slot);
    }

    #undef tempname
    free(filename);

    rg_storage_commit();
    rg_system_set_indicator(RG_INDICATOR_ACTIVITY_SYSTEM, 0);
    restore_experimental_overclock(restoreOverclock);

    return success;
}

bool rg_emu_screenshot(const char *filename, int width, int height)
{
    if (!app.handlers.screenshot)
    {
        RG_LOGE("No handler defined...\n");
        return false;
    }

    RG_LOGI("Saving screenshot %dx%d to '%s'.\n", width, height, filename);

    if (!rg_storage_mkdir(rg_dirname(filename)))
    {
        RG_LOGE("Unable to create dir, save might fail...\n");
    }

    // FIXME: We should allocate a framebuffer to pass to the handler and ask it
    // to fill it, then we'd resize and save to png from here...
    bool success = (*app.handlers.screenshot)(filename, width, height);

    rg_storage_commit();

    return success;
}

uint8_t rg_emu_get_last_used_slot(const char *romPath)
{
    uint8_t last_used_slot = 0xFF;
    char *filename = rg_emu_get_path(RG_PATH_SAVE_STATE + 0xFF, romPath);
    void *data_ptr = (void *)&last_used_slot;
    size_t data_len = sizeof(last_used_slot);
    rg_storage_read_file(filename, &data_ptr, &data_len, RG_FILE_USER_BUFFER);
    free(filename);
    return last_used_slot;
}

rg_emu_states_t *rg_emu_get_states(const char *romPath, size_t slots)
{
    rg_emu_states_t *result = calloc(1, sizeof(rg_emu_states_t) + sizeof(rg_emu_slot_t) * slots);

    for (size_t i = 0; i < slots; i++)
    {
        rg_emu_slot_t *slot = &result->slots[i];
        char *preview = rg_emu_get_path(RG_PATH_SCREENSHOT + i, romPath);
        char *file = rg_emu_get_path(RG_PATH_SAVE_STATE + i, romPath);
        rg_stat_t info = rg_storage_stat(file);
        strcpy(slot->preview, preview);
        strcpy(slot->file, file);
        slot->id = i;
        slot->is_used = info.exists;
        slot->is_lastused = false;
        slot->mtime = info.mtime;
        if (slot->is_used)
        {
            if (!result->latest || slot->mtime > result->latest->mtime)
                result->latest = slot;
            result->used++;
        }
        free(preview);
        free(file);
    }
    if (result->used)
    {
        uint8_t last_used_slot = rg_emu_get_last_used_slot(romPath);
        if (last_used_slot < slots)
            result->lastused = &result->slots[last_used_slot];
    }
    if (!result->lastused && result->latest)
        result->lastused = result->latest;
    if (result->lastused)
        result->lastused->is_lastused = true;
    result->total = slots;

    return result;
}

bool rg_emu_reset(bool hard)
{
    rg_system_set_app_speed(1.f);
    rg_system_reset_frame_clock();
    if (app.handlers.reset)
        return app.handlers.reset(hard);
    return false;
}

#ifdef RG_ENABLE_PROFILING
// Note this profiler might be inaccurate because of:
// https://gcc.gnu.org/bugzilla/show_bug.cgi?id=28205

// We also need to add multi-core support. Currently it's not an issue
// because all our profiled code runs on the same core.

#define LOCK_PROFILE()   rg_mutex_take(profile->lock, 10000)
#define UNLOCK_PROFILE() rg_mutex_give(lock)

NO_PROFILE static inline profile_frame_t *find_frame(void *this_fn, void *call_site)
{
    for (int i = 0; i < 512; ++i)
    {
        profile_frame_t *frame = &profile->frames[i];
        if (frame->func_ptr == 0)
        {
            profile->total_frames = RG_MAX(profile->total_frames, i + 1);
            frame->func_ptr = this_fn;
        }
        if (frame->func_ptr == this_fn) // && frame->caller_ptr == call_site)
            return frame;
    }

    RG_PANIC("Profile memory exhausted!");
}

NO_PROFILE void rg_system_dump_profile(void)
{
    LOCK_PROFILE();

    printf("RGD:PROF:BEGIN %d %d\n", profile->total_frames, (int)(rg_system_timer() - profile->time_started));

    for (int i = 0; i < profile->total_frames; ++i)
    {
        profile_frame_t *frame = &profile->frames[i];

        printf(
            "RGD:PROF:DATA %p\t%p\t%u\t%u\n",
            frame->caller_ptr,
            frame->func_ptr,
            frame->num_calls,
            frame->run_time
        );
    }

    printf("RGD:PROF:END\n");

    memset(profile->frames, 0, sizeof(profile->frames));
    profile->time_started = rg_system_timer();
    profile->total_frames = 0;

    UNLOCK_PROFILE();
}

NO_PROFILE void __cyg_profile_func_enter(void *this_fn, void *call_site)
{
    if (!profile)
        return;

    int64_t now = rg_system_timer();
    LOCK_PROFILE();
    profile_frame_t *fn = find_frame(this_fn, call_site);
    // Recursion will need a real stack, this is absurd
    if (fn->enter_time != 0)
        fn->run_time += now - fn->enter_time;
    fn->enter_time = rg_system_timer(); // not now, because we delayed execution
    fn->num_calls++;
    UNLOCK_PROFILE();
}

NO_PROFILE void __cyg_profile_func_exit(void *this_fn, void *call_site)
{
    if (!profile)
        return;

    int64_t now = rg_system_timer();
    LOCK_PROFILE();
    profile_frame_t *fn = find_frame(this_fn, call_site);
    // Ignore if profiler was disabled when function entered
    if (fn->enter_time != 0)
        fn->run_time += now - fn->enter_time;
    fn->enter_time = 0;
    UNLOCK_PROFILE();
}
#endif
