#include "rg_system.h"
#include "rg_display.h"
#include "rg_pixels.h"

#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
static EventGroupHandle_t display_events;
#define DISPLAY_FRAME_RELEASED BIT0
#define DISPLAY_TASK_STOPPED BIT1
#define DISPLAY_TASK_READY BIT2
#endif

#if !defined(RG_SCREEN_BUFFER_LINES) && CONFIG_IDF_TARGET_ESP32S3
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
#define RG_SCREEN_BUFFER_LINES 8
#endif
#endif
#ifndef RG_SCREEN_BUFFER_LINES
#define RG_SCREEN_BUFFER_LINES 4
#endif
#define LCD_BUFFER_LENGTH (RG_SCREEN_WIDTH * RG_SCREEN_BUFFER_LINES) // In pixels

static int lcd_buffer_pixels = LCD_BUFFER_LENGTH;
// static rg_display_driver_t driver;
static rg_task_t *display_task_queue;
static rg_display_counters_t counters;
static rg_display_transfer_stats_t transfer_stats;
static rg_display_config_t config;
static rg_surface_t *border;
static rg_surface_t *frame_copy;
static rg_mutex_t *frame_copy_lock;
static rg_display_t display;
static int16_t map_viewport_to_source_x[RG_SCREEN_WIDTH + 1];
static int16_t map_viewport_to_source_y[RG_SCREEN_HEIGHT + 1];
static uint16_t horizontal_blend_columns[RG_SCREEN_WIDTH];
static int horizontal_blend_count;
static uint32_t screen_line_checksum[RG_SCREEN_HEIGHT + 1];
#if RG_SCREEN_DRIVER == 2
static int scan_source_format;
static bool scan_source_valid;
#endif

static void invalidate_display_rows(int top, int count)
{
    memset(screen_line_checksum + top, 0, count * sizeof(*screen_line_checksum));
#if RG_SCREEN_DRIVER == 2
    scan_source_valid = false;
#endif
}

#define LINE_IS_REPEATED(Y) (map_viewport_to_source_y[(Y)] == map_viewport_to_source_y[(Y) - 1])
// This is to avoid flooring a number that is approximated to .9999999 and be explicit about it
#define FLOAT_TO_INT(x) ((int)((x) + 0.1f))

static const char *SETTING_BACKLIGHT = "DispBacklight";
static const char *SETTING_SCALING = "DispScaling";
static const char *SETTING_FILTER = "DispFilter";
static const char *SETTING_ROTATION = "DispRotation";
static const char *SETTING_BORDER = "DispBorder";
static const char *SETTING_CUSTOM_ZOOM = "DispCustomZoom";

static void lcd_init(void);
static void lcd_deinit(void);
static void lcd_sync(void);
static void lcd_set_rotation(int rotation);
static void lcd_set_backlight(float percent);
static void lcd_set_window(int left, int top, int width, int height);
static inline uint16_t *lcd_get_buffer(size_t length);
static inline void lcd_send_buffer(uint16_t *buffer, size_t length);

#if RG_SCREEN_DRIVER == 0 || RG_SCREEN_DRIVER == 1 /* ILI9341/ST7789 */
#include "drivers/display/ili9341.h"
#elif RG_SCREEN_DRIVER == 2
#include "drivers/display/lcd_i80.h"
#elif RG_SCREEN_DRIVER == 99
#include "drivers/display/sdl2.h"
#else
#include "drivers/display/dummy.h"
#endif

#if RG_SCREEN_DRIVER != 0 && RG_SCREEN_DRIVER != 1 && RG_SCREEN_DRIVER != 2
static inline void lcd_lock(void) {}
static inline void lcd_unlock(void) {}
#endif

#ifndef LCD_RGB565_LE
#define LCD_RGB565_LE 0
#endif
#if LCD_RGB565_LE
#define LCD_PIXEL_FORMAT RG_PIXEL_565_LE
#define LCD_SWAP_PIXEL_FORMAT RG_PIXEL_565_BE
#define LCD_SWAP_PALETTE_FORMAT RG_PIXEL_PAL565_BE
#else
#define LCD_PIXEL_FORMAT RG_PIXEL_565_BE
#define LCD_SWAP_PIXEL_FORMAT RG_PIXEL_565_LE
#define LCD_SWAP_PALETTE_FORMAT RG_PIXEL_PAL565_LE
#endif

#if CONFIG_IDF_TARGET_ESP32P4
#include "rg_p4.h"
#include "drivers/display/p4_ppa.h"
#include "drivers/display/p4_pixels.h"
#ifdef RG_P4_SELFTEST
static bool p4_force_software;
#endif
#endif

static int draw_on_screen_display(int region_end, bool *wrote_to_panel)
{
    static bool battery_visible;
    const bool show_battery = rg_system_get_indicator(RG_INDICATOR_POWER_LOW) &&
                              ((counters.totalFrames / 20) & 1);
    if (!show_battery && !battery_visible)
        return 0;

    rg_margins_t margins = rg_gui_get_safe_area();
    int left = display.screen.width - margins.right - 28;
    int top = margins.top + 4;
    int border = 3;
    int width = 20;
    int height = 14;

    if (region_end < top + height)
        return top + height;

    // Low battery indicator
    if (show_battery)
    {
        rg_display_clear_rect(left, top, width, height, C_RED); // Main body
        rg_display_clear_rect(left + width, top + height / 4, border, height / 2, C_RED); // The tab
        rg_display_clear_rect(left + border, top + border, width - border * 2, height - border * 2, C_BLACK); // The fill
        *wrote_to_panel = true;
    }
    else
    {
        if (display.viewport.width < display.screen.width || display.viewport.height < display.screen.height)
        {
            rg_display_clear_rect(left, top, width + border, height, C_BLACK);
            *wrote_to_panel = true;
        }
        invalidate_display_rows(top, height);
    }
    battery_visible = show_battery;
    return 0;
}

static inline unsigned blend_pixels(unsigned a, unsigned b)
{
    // Fast path (taken 80-90% of the time)
    if (a == b)
        return a;

    // Not the original author, but a good explanation is found at:
    // https://medium.com/@luc.trudeau/fast-averaging-of-high-color-16-bit-pixels-cb4ac7fd1488
#if !LCD_RGB565_LE
    a = (a << 8) | (a >> 8);
    b = (b << 8) | (b >> 8);
#endif
    unsigned s = a ^ b;
    unsigned v = ((s & 0xF7DEU) >> 1) + (a & b) + (s & 0x0821U);
#if !LCD_RGB565_LE
    v = (v << 8) | (v >> 8);
#endif
    return v;
}

static void release_display_source(void)
{
    rg_task_msg_t consumed;
    rg_task_receive(&consumed);
#ifdef ESP_PLATFORM
    xEventGroupSetBits(display_events, DISPLAY_FRAME_RELEASED);
#endif
}

#if CONFIG_IDF_TARGET_ESP32P4
static void record_ppa_transfer(int64_t start, bool success)
{
    __atomic_fetch_add(&transfer_stats.ppaTimeUs, rg_system_timer() - start, __ATOMIC_RELAXED);
    __atomic_fetch_add(success ? &transfer_stats.ppaTransfers : &transfer_stats.ppaFallbacks,
                       1, __ATOMIC_RELAXED);
}
#endif

#if RG_SCREEN_DRIVER == 2
static bool scan_source_matches(const rg_surface_t *source, size_t row_bytes, const uint8_t *snapshot)
{
    const uint8_t *data = (const uint8_t *)source->data + source->offset;
    if (!scan_source_valid || scan_source_format != source->format)
        return false;
    if ((source->format & RG_PIXEL_PALETTE) && memcmp(snapshot + row_bytes * source->height, source->palette, 512))
        return false;
    if (row_bytes == source->stride)
        return !memcmp(snapshot, data, row_bytes * source->height);
    for (int y = 0; y < source->height; ++y)
        if (memcmp(snapshot + y * row_bytes, data + y * source->stride, row_bytes))
            return false;
    return true;
}

static void save_scan_source(const rg_surface_t *source, size_t row_bytes, uint8_t *snapshot)
{
    const uint8_t *data = (const uint8_t *)source->data + source->offset;
    if (row_bytes == source->stride)
        memcpy(snapshot, data, row_bytes * source->height);
    else
        for (int y = 0; y < source->height; ++y)
            memcpy(snapshot + y * row_bytes, data + y * source->stride, row_bytes);
    if (source->format & RG_PIXEL_PALETTE)
        memcpy(snapshot + row_bytes * source->height, source->palette, 512);
    scan_source_format = source->format;
    scan_source_valid = true;
}

static bool write_scan_frame(const rg_surface_t *source, int left, int top, int width, int height,
                             bool *source_released, int64_t start, bool *changed)
{
    // Only inspect formats and geometry that the accelerator can consume.
    const bool indexed = source->format == RG_PIXEL_PAL565_BE || source->format == RG_PIXEL_PAL565_LE;
    if (ppa_unavailable ||
        (indexed ? !source->palette : source->format != RG_PIXEL_565_BE && source->format != RG_PIXEL_565_LE) ||
        source->offset < 0 || source->stride < source->width * (indexed ? 1 : 2) ||
        (!indexed && (source->stride % 2 || source->offset % 2)) ||
        !p4_scale_factor(source->width, width) || !p4_scale_factor(source->height, height))
        return false;

    const size_t row_bytes = source->width * (indexed ? 1 : 2);
    // SRM writes to the DMA buffer. Reuse the idle software render buffer to
    // compare the smaller source without allocating another PSRAM surface.
    uint8_t *snapshot = (uint8_t *)lcd_render_pixels;
    const size_t source_bytes = row_bytes * source->height + (indexed ? 512 : 0);
    const bool track_changes = RG_SCREEN_PARTIAL_UPDATES && source_bytes <= I80_FRAME_PIXELS * sizeof(uint16_t);
    *changed = !track_changes || !scan_source_matches(source, row_bytes, snapshot);
    if (*changed)
    {
        const int64_t scale_start = rg_system_timer();
        const bool success = p4_scale_into(source, width, height, true, lcd_scan_buffers[lcd_next_scan_buffer],
                                           I80_FRAME_PIXELS * sizeof(uint16_t));
        record_ppa_transfer(scale_start, success);
        if (!success)
            return false;
        if (!scan_source_valid)
            invalidate_display_rows(top, height);
        if (track_changes)
            save_scan_source(source, row_bytes, snapshot);
        else
            scan_source_valid = false;
    }
    if (source_released)
    {
        *source_released = true;
        release_display_source();
    }
    if (*changed)
    {
        const uint32_t drain_us = lcd_present_scan(left + display.screen.margins.left,
                                                    top + display.screen.margins.top, width, height, false);
        __atomic_fetch_add(&transfer_stats.drainTimeUs, drain_us, __ATOMIC_RELAXED);
        counters.fullFrames++;
    }
    else
        counters.partFrames++;
    bool wrote_to_panel = false;
    draw_on_screen_display(top + height, &wrote_to_panel);
    counters.busyTime += rg_system_timer() - start;
    return true;
}
#endif

IRAM_ATTR static inline bool write_update(const rg_surface_t *update, bool *source_released)
{
#if !CONFIG_IDF_TARGET_ESP32P4
    (void)source_released;
#endif
    const int64_t time_start = rg_system_timer();

    bool filter_x = display.viewport.filter_x;
    bool filter_y = display.viewport.filter_y;
    int draw_left = display.viewport.left;
    int draw_top = display.viewport.top;
    int draw_width = display.viewport.width;
    int draw_height = display.viewport.height;
    bool unscaled_x = display.viewport.step_x == 1.0f;
    bool hardware_scaled = false;

    int crop_left = 0;
    int crop_top = 0;
#if CONFIG_IDF_TARGET_ESP32P4
    const bool uncropped = draw_left >= 0 && draw_top >= 0;
#endif

    if (draw_left < 0)
    {
#if CONFIG_IDF_TARGET_ESP32P4
        // The 1:1 copy bypasses the column map. Scaled rows use the
        // crop-aware map and keep their source pointer at the row start.
        if (unscaled_x)
            crop_left = -draw_left;
#else
        crop_left += -draw_left * display.viewport.step_x;
#endif
        draw_width += draw_left * 2;
        draw_left = 0;
    }

    if (draw_top < 0)
    {
#if !CONFIG_IDF_TARGET_ESP32P4
        crop_top += -draw_top * display.viewport.step_y;
#endif
        draw_height += draw_top * 2;
        draw_top = 0;
    }
    if (draw_width <= 0 || draw_height <= 0)
        return false;

#if RG_SCREEN_DRIVER == 2
    bool changed;
    if (uncropped &&
        (config.filter == RG_DISPLAY_FILTER_BOTH || (draw_width == update->width && draw_height == update->height))
#ifdef RG_P4_SELFTEST
        && !p4_force_software
#endif
        && write_scan_frame(update, draw_left, draw_top, draw_width, draw_height, source_released, time_start, &changed))
        return changed;
    scan_source_valid = false;
#elif CONFIG_IDF_TARGET_ESP32P4
    if (uncropped && config.filter == RG_DISPLAY_FILTER_BOTH
        && (draw_width != update->width || draw_height != update->height)
#ifdef RG_P4_SELFTEST
        && !p4_force_software
#endif
       )
    {
        const int64_t scale_start = rg_system_timer();
        const rg_surface_t *scaled = p4_scale_frame(update, draw_width, draw_height);
        record_ppa_transfer(scale_start, scaled != NULL);
        if (scaled)
        {
            update = scaled;
            hardware_scaled = unscaled_x = true;
            filter_x = filter_y = false;
            // Blocking SRM has finished reading the borrowed input. The
            // display task owns its output scratch through LCD transfer, so
            // the emulator can reuse the input and enqueue the next frame.
            if (source_released)
            {
                *source_released = true;
                release_display_source();
            }
        }
    }
#endif
    const int format = update->format;
    const int stride = update->stride;
    const void *data = update->data + update->offset + (crop_top * stride) + (crop_left * RG_PIXEL_GET_SIZE(format));
    const uint16_t *palette = update->palette;
#if CONFIG_IDF_TARGET_ESP32P4
    const bool indexed = format == RG_PIXEL_PAL565_BE || format == RG_PIXEL_PAL565_LE;
#else
    const bool indexed = false;
#endif
    uint16_t wire_palette[256];
    if (format == LCD_SWAP_PALETTE_FORMAT && palette)
    {
        // Convert the palette once before expanding indexed source pixels.
        for (int i = 0; i < 256; ++i)
            wire_palette[i] = (palette[i] << 8) | (palette[i] >> 8);
        palette = wire_palette;
    }

    const bool partial_update = RG_SCREEN_PARTIAL_UPDATES;
    // Check PPA output in native RGB565 before converting dirty stripes for
    // SPI. For software scaling, check the shorter source row instead.
#if CONFIG_IDF_TARGET_ESP32P4
    const bool check_whole_row = uncropped;
#else
    const bool check_whole_row = !crop_left;
#endif
    const bool check_source = partial_update && check_whole_row &&
        (format == LCD_PIXEL_FORMAT || format == LCD_SWAP_PIXEL_FORMAT || (indexed && palette)) &&
        update->width <= draw_width && !(((uintptr_t)data | stride) & 1);
    const size_t source_row_bytes = update->width * (indexed ? 1 : 2);
#if RG_SCREEN_DRIVER != 2
    bool packed_stripe = hardware_scaled;
#if CONFIG_IDF_TARGET_ESP32P4
    // A native RGB565 stripe is contiguous, just like a packed PPA result.
    // Write the dirty span at the DMA base instead of shifting it afterward.
    packed_stripe |=
        (check_source && format == LCD_SWAP_PIXEL_FORMAT && unscaled_x &&
         display.viewport.step_y == 1.0f && stride == draw_width * 2 && !filter_x && !filter_y);
#endif
#endif
    static int checksum_format;
#if CONFIG_IDF_TARGET_ESP32P4
    static uint16_t checksum_palette[256];
    const bool palette_changed = indexed && check_source && memcmp(checksum_palette, palette, sizeof(checksum_palette));
    if (palette_changed)
        memcpy(checksum_palette, palette, sizeof(checksum_palette));
#else
    const bool palette_changed = false;
#endif
    const int source_format = check_source ? (hardware_scaled ? -format : format) : 0;
    if (checksum_format != source_format || palette_changed)
    {
        invalidate_display_rows(draw_top, draw_height);
        checksum_format = source_format;
    }

#if RG_SCREEN_DRIVER == 2
    const int lines_per_buffer = draw_height;
#else
    int lines_per_buffer = lcd_buffer_pixels / draw_width;
    // Keep consecutive packed PPA stripes word-aligned at odd viewport widths.
    if (hardware_scaled && (draw_width & 1) && lines_per_buffer > 1)
        lines_per_buffer &= ~1;
    int window_top = -1;
#endif
    int lines_remaining = draw_height;
    int lines_updated = 0;
    int osd_next_call = 20;

    for (int y = 0; y < draw_height;)
    {
        int lines_to_copy = RG_MIN(lines_per_buffer, lines_remaining);

        if (lines_to_copy < 1)
            break;

#if RG_SCREEN_DRIVER != 2
        // The vertical filter requires a stripe to start and end with unscaled lines.
        if (filter_y)
        {
            while (lines_to_copy > 1 && (LINE_IS_REPEATED(y + lines_to_copy - 1) ||
                                         LINE_IS_REPEATED(y + lines_to_copy)))
                --lines_to_copy;
        }
#endif

        uint32_t checksum = 0xFFFFFFFF;
        int first_dirty = partial_update ? lines_to_copy : 0;
        int last_dirty = partial_update ? -1 : lines_to_copy - 1;

        if (check_source)
        {
            for (int i = 0; i < lines_to_copy; ++i)
            {
                const int row = y + i;
                if (hardware_scaled || !i || !LINE_IS_REPEATED(row))
                    checksum = rg_hash(data + (hardware_scaled ? row : map_viewport_to_source_y[row]) * stride,
                                       source_row_bytes);
                if (screen_line_checksum[draw_top + row] != checksum)
                {
                    screen_line_checksum[draw_top + row] = checksum;
                    first_dirty = RG_MIN(first_dirty, i);
                    last_dirty = i;
                }
            }
            // Vertical interpolation reads both neighbors in this stripe.
            if (filter_y && last_dirty >= first_dirty)
            {
                first_dirty = 0;
                last_dirty = lines_to_copy - 1;
            }
        }

        const int begin = check_source ? first_dirty : 0;
        const int end = check_source ? last_dirty + 1 : lines_to_copy;
#if RG_SCREEN_DRIVER == 2
        uint16_t *line_buffer = lcd_render_pixels;
#else
        uint16_t *line_buffer = begin < end ? lcd_get_buffer(lcd_buffer_pixels) : NULL;
#endif
        uint16_t *line_buffer_ptr = line_buffer ? line_buffer + begin * draw_width : NULL;
#if CONFIG_IDF_TARGET_ESP32P4 && RG_SCREEN_DRIVER != 2
        if (packed_stripe && line_buffer)
        {
            const uint16_t *src = data + (y + begin) * stride;
            const size_t pixels = (size_t)(end - begin) * draw_width;
            p4_copy_rgb565_be(line_buffer, src, pixels);
        }
        else
#endif
        for (int i = begin; i < end; ++i)
        {
            const int row = y + i;
            if (!hardware_scaled && i > begin && LINE_IS_REPEATED(row))
            {
                memcpy(line_buffer_ptr, line_buffer_ptr - draw_width, draw_width * 2);
                line_buffer_ptr += draw_width;
            }
            else
            {
                const void *source_row = data + (hardware_scaled ? row : map_viewport_to_source_y[row]) * stride;
                #define RENDER_LINE(PTR_TYPE, PIXEL) { \
                    const PTR_TYPE *buffer = source_row; \
                    if (unscaled_x) { \
                        for (int x = 0; x < draw_width; ++x) \
                            *line_buffer_ptr++ = (PIXEL); \
                    } else { \
                        for (int xx = 0; xx < draw_width; ++xx) { \
                            int x = map_viewport_to_source_x[xx]; \
                            *line_buffer_ptr++ = (PIXEL); \
                        } \
                    } \
                }
                if (format == LCD_PIXEL_FORMAT && unscaled_x)
                {
                    memcpy(line_buffer_ptr, source_row, draw_width * 2);
                    line_buffer_ptr += draw_width;
                }
#if CONFIG_IDF_TARGET_ESP32P4
                else if (format == LCD_SWAP_PIXEL_FORMAT && unscaled_x)
                {
                    p4_copy_rgb565_be(line_buffer_ptr, source_row, draw_width);
                    line_buffer_ptr += draw_width;
                }
                else if (format == LCD_SWAP_PIXEL_FORMAT)
                {
                    p4_scale_rgb565_be(line_buffer_ptr, source_row, map_viewport_to_source_x, draw_width);
                    line_buffer_ptr += draw_width;
                }
#endif
#if CONFIG_IDF_TARGET_ESP32P4
                else if (unscaled_x && (format & RG_PIXEL_PALETTE))
                {
                    rg_expand_rgb565(line_buffer_ptr, source_row, draw_width, palette);
                    line_buffer_ptr += draw_width;
                }
#endif
                else if (format & RG_PIXEL_PALETTE)
                    RENDER_LINE(uint8_t, palette[buffer[x]])
                else if (format == LCD_SWAP_PIXEL_FORMAT)
                    RENDER_LINE(uint16_t, (buffer[x] << 8) | (buffer[x] >> 8))
                else
                    RENDER_LINE(uint16_t, buffer[x])

                if (partial_update && !check_source)
                {
                    checksum = rg_hash((void*)(line_buffer_ptr - draw_width), draw_width * 2);
                }
            }

            if (partial_update && !check_source && screen_line_checksum[draw_top + row] != checksum)
            {
                screen_line_checksum[draw_top + row] = checksum;
                first_dirty = RG_MIN(first_dirty, i);
                last_dirty = i;
            }
        }
        y += lines_to_copy;

        const bool need_update = last_dirty >= first_dirty;
        if (filter_y && need_update)
        {
            // Interpolated rows depend on their neighbors within this stripe.
            first_dirty = 0;
            last_dirty = lines_to_copy - 1;
        }

        if (filter_x && need_update)
        {
            for (int i = first_dirty; i <= last_dirty; ++i)
            {
                uint16_t *buffer = line_buffer + i * draw_width;
                for (int j = 0; j < horizontal_blend_count; ++j)
                {
                    int x = horizontal_blend_columns[j];
                    buffer[x] = blend_pixels(buffer[x - 1], buffer[x + 1]);
                }
            }
        }

        if (filter_y && need_update)
        {
            int top = y - lines_to_copy;
            for (int i = 1; i < lines_to_copy - 1; ++i)
            {
                if (LINE_IS_REPEATED(top + i))
                {
                    uint16_t *lineA = line_buffer + (i - 1) * draw_width;
                    uint16_t *lineB = line_buffer + (i + 0) * draw_width;
                    uint16_t *lineC = line_buffer + (i + 1) * draw_width;
                    for (size_t x = 0; x < draw_width; ++x)
                    {
                        lineB[x] = blend_pixels(lineA[x], lineC[x]);
                    }
                }
            }
        }

        if (need_update)
        {
            int left = display.screen.margins.left + draw_left;
            int top = display.screen.margins.top + draw_top + y - lines_to_copy + first_dirty;
            int send_lines = last_dirty - first_dirty + 1;
#if RG_SCREEN_DRIVER == 2
            if (source_released && !*source_released)
            {
                *source_released = true;
                release_display_source();
            }
            uint16_t *scan_pixels = lcd_scan_buffers[lcd_next_scan_buffer];
            uint16_t *pixels = line_buffer + first_dirty * draw_width;
            bool cpu_written = true;
            // Large software-rendered regions can still use SRM for a 1:1
            // transpose. Small regions are cheaper to pack without an IRQ.
            if (draw_width * send_lines >= lcd_buffer_pixels
#ifdef RG_P4_SELFTEST
                && !p4_force_software
#endif
               )
            {
                const rg_surface_t region = {.width = draw_width, .height = send_lines,
                    .stride = draw_width * 2, .format = RG_PIXEL_565_LE, .data = pixels};
                const int64_t pack_start = rg_system_timer();
                cpu_written = !p4_scale_into(&region, draw_width, send_lines, true,
                                              scan_pixels, I80_FRAME_PIXELS * sizeof(*scan_pixels));
                record_ppa_transfer(pack_start, !cpu_written);
            }
            if (cpu_written)
                lcd_pack_scan_order(scan_pixels, pixels, draw_width, send_lines);
            const uint32_t drain_us = lcd_present_scan(left, top, draw_width, send_lines, cpu_written);
            __atomic_fetch_add(&transfer_stats.drainTimeUs, drain_us, __ATOMIC_RELAXED);
#else
            size_t send_pixels = draw_width * send_lines;
            // Reuse the aligned DMA address when skipping leading clean rows.
            if (first_dirty && !packed_stripe)
                memmove(line_buffer, line_buffer + first_dirty * draw_width, send_pixels * sizeof(*line_buffer));
            if (top != window_top)
                lcd_set_window(left, top, draw_width, lines_remaining - first_dirty);
            lcd_send_buffer(line_buffer, send_pixels);
            window_top = top + send_lines;
#endif
            lines_updated += send_lines;
        }
#if RG_SCREEN_DRIVER != 2
        else if (line_buffer)
        {
            // Return unused buffer
            lcd_send_buffer(line_buffer, 0);
        }
#endif

        if (osd_next_call && draw_top + y >= osd_next_call)
        {
            bool wrote_to_panel = false;
            osd_next_call = draw_on_screen_display(draw_top + y, &wrote_to_panel);
#if RG_SCREEN_DRIVER != 2
            if (wrote_to_panel)
                window_top = -1;
#endif
        }

        lines_remaining -= lines_to_copy;
    }

    if (lines_updated > draw_height * 0.80f)
        counters.fullFrames++;
    else
        counters.partFrames++;
    counters.busyTime += rg_system_timer() - time_start;
    return lines_updated > 0;
}

static void update_viewport_scaling(void)
{
    int screen_width = display.screen.width;
    int screen_height = display.screen.height;
    int src_width = display.source.logical_width ?: display.source.width;
    int src_height = display.source.height;
    int new_width = src_width;
    int new_height = src_height;

    if (config.scaling == RG_DISPLAY_SCALING_FULL)
    {
        new_width = screen_width;
        new_height = screen_height;
    }
    else if (config.scaling == RG_DISPLAY_SCALING_FIT)
    {
        new_width = FLOAT_TO_INT(screen_height * ((float)src_width / src_height));
        new_height = screen_height;
        if (new_width > screen_width) {
            new_width = screen_width;
            new_height = FLOAT_TO_INT(screen_width * ((float)src_height / src_width));
        }
    }
    else if (config.scaling == RG_DISPLAY_SCALING_ZOOM)
    {
        new_width = FLOAT_TO_INT(src_width * config.custom_zoom);
        new_height = FLOAT_TO_INT(src_height * config.custom_zoom);
    }

    // Everything works better when we use even dimensions!
    new_width &= ~1;
    new_height &= ~1;

#if CONFIG_IDF_TARGET_ESP32P4 && RG_DISPLAY_PPA_VIEWPORT
    // Smooth uses hardware bilinear interpolation. Its 1/16 scale precision
    // can leave a few extra border pixels; Fit keeps the entire source image
    // and one uniform scale instead of cropping or distorting the aspect ratio.
    if (config.filter == RG_DISPLAY_FILTER_BOTH &&
        (config.scaling == RG_DISPLAY_SCALING_FIT || config.scaling == RG_DISPLAY_SCALING_FULL))
    {
        p4_fit_viewport(src_width, src_height, screen_width, screen_height,
                        config.scaling == RG_DISPLAY_SCALING_FIT, &new_width, &new_height);
        // SRM scales the actual pixel grid. Round down to a representable
        // width that fits the logical viewport.
        if (src_width != display.source.width)
        {
            const int pixels = display.source.width;
            const int factor = new_width * 16 / pixels;
            if (factor > 0)
            {
                new_width = pixels * factor / 16;
                if (config.scaling == RG_DISPLAY_SCALING_FIT)
                {
                    const int scale_y = (new_width * 16 + src_width / 2) / src_width;
                    if (scale_y > 0)
                        new_height = RG_MIN(new_height, src_height * scale_y / 16);
                }
            }
        }
    }
#endif

    display.viewport.left = (screen_width - new_width) / 2;
    display.viewport.top = (screen_height - new_height) / 2;
    display.viewport.width = new_width;
    display.viewport.height = new_height;

    display.viewport.step_x = (float)display.source.width / display.viewport.width;
    display.viewport.step_y = (float)src_height / display.viewport.height;

    display.viewport.filter_x = (config.filter == RG_DISPLAY_FILTER_HORIZ || config.filter == RG_DISPLAY_FILTER_BOTH) &&
                                (config.scaling && (display.viewport.width % display.source.width) != 0);
    display.viewport.filter_y = (config.filter == RG_DISPLAY_FILTER_VERT || config.filter == RG_DISPLAY_FILTER_BOTH) &&
                                (config.scaling && (display.viewport.height % src_height) != 0);

#if CONFIG_IDF_TARGET_ESP32P4
    // Only expanded axes have duplicate samples for the software filter.
    display.viewport.filter_x &= new_width > display.source.width;
    display.viewport.filter_y &= new_height > src_height;
    const int viewport_x = -RG_MIN(display.viewport.left, 0);
    const int viewport_y = -RG_MIN(display.viewport.top, 0);
#else
    const int viewport_x = 0, viewport_y = 0;
#endif
    invalidate_display_rows(0, RG_SCREEN_HEIGHT);

    for (int x = 0; x < screen_width; ++x)
        map_viewport_to_source_x[x] = FLOAT_TO_INT((x + viewport_x) * display.viewport.step_x);
    int draw_width = new_width + 2 * RG_MIN(display.viewport.left, 0);
    horizontal_blend_count = 0;
    if (display.viewport.filter_x)
    {
        for (int x = 1; x < draw_width - 1; ++x)
            if (map_viewport_to_source_x[x] == map_viewport_to_source_x[x - 1])
                horizontal_blend_columns[horizontal_blend_count++] = x;
    }
    for (int y = 0; y <= screen_height; ++y)
        map_viewport_to_source_y[y] = FLOAT_TO_INT((y + viewport_y) * display.viewport.step_y);

    RG_LOGI("%dx%d@%.3f => %dx%d@%.3f left:%d top:%d step_x:%.2f step_y:%.2f", src_width, src_height,
            (float)src_width / src_height, new_width, new_height, (float)new_width / new_height,
            display.viewport.left, display.viewport.top, display.viewport.step_x, display.viewport.step_y);
}

#if CONFIG_IDF_TARGET_ESP32P4 && defined(RG_P4_SELFTEST)
// Explicit diagnostic build only: compare the actual renderer at identical
// geometry, including completed LCD transfers. The display task is idle here.
void rg_display_p4_benchmark(const rg_surface_t *source)
{
    rg_display_sync(true);
    lcd_lock();
    rg_display_config_t saved_config = config;
    rg_display_t saved_display = display;
    config.filter = RG_DISPLAY_FILTER_BOTH;
    config.scaling = RG_DISPLAY_SCALING_FIT;
    display.source.width = source->width;
    display.source.logical_width = source->width;
    display.source.height = source->height;
    update_viewport_scaling();
    for (int pass = 0; pass < 2; ++pass)
    {
        p4_force_software = pass == 0;
        lcd_diagnostic_sync();
        const unsigned ppa_start = ppa_completed;
        int64_t start = rg_system_timer();
        for (int i = 0; i < 8; ++i)
        {
            // Force equal full-frame transfers, independent of fixture content.
            invalidate_display_rows(0, RG_SCREEN_HEIGHT);
            write_update(source, NULL);
            lcd_sync();
        }
        lcd_diagnostic_sync();
        RG_LOGI("P4 renderer %s: %dx%d format=%x => %dx%d avg=%lld us/frame including LCD, %u SRM transfers",
                pass ? "PPA enabled" : "software", source->width, source->height, source->format,
                display.viewport.width, display.viewport.height,
                (long long)((rg_system_timer() - start) / 8), ppa_completed - ppa_start);
    }
    p4_force_software = false;
    config = saved_config;
    display = saved_display;
    if (display.source.width > 0 && display.source.height > 0)
        update_viewport_scaling();
    display.changed = true;
    lcd_unlock();
}
#endif

static bool load_border_file(const char *filename)
{
    RG_LOGI("Loading border file: %s", filename ?: "(none)");

    free(border), border = NULL;
    display.changed = true;

    if (filename && (border = rg_surface_load_image_file(filename, 0)))
    {
        if (border->width != rg_display_get_width() || border->height != rg_display_get_height())
        {
            rg_surface_t *resized = rg_surface_resize(border, rg_display_get_width(), rg_display_get_height());
            if (resized)
            {
                rg_surface_free(border);
                border = resized;
            }
        }
        return true;
    }
    return false;
}

static void start_panel(void)
{
    lcd_init();
    rg_display_clear(C_BLACK);
#if RG_SCREEN_DRIVER == 0 || RG_SCREEN_DRIVER == 1
    spi_drain(); // Wait until the initial black frame has reached the panel.
#else
    lcd_sync();
#endif
    lcd_set_backlight(config.backlight);
}

IRAM_ATTR
static void display_task(void *arg)
{
    rg_task_msg_t msg;

#if RG_LCD_INIT_ON_DISPLAY_CORE
    // LCD_CAM and the GPIO TE handler allocate their interrupts on the
    // calling core. Keep those interrupts with the renderer and SPI ISR.
    start_panel();
#endif
#ifdef ESP_PLATFORM
    xEventGroupSetBits(display_events, DISPLAY_TASK_READY);
#endif
    while (rg_task_peek(&msg))
    {
        // Received a shutdown request!
        if (msg.type == RG_TASK_MSG_STOP)
            break;

        lcd_lock();
        if (display.changed)
        {
            update_viewport_scaling();
            // Clear the screen if the viewport doesn't cover the entire screen because garbage could remain on the sides
            if (display.viewport.width < display.screen.width || display.viewport.height < display.screen.height)
            {
                if (border)
                    rg_display_write_rect(0, 0, border->width, border->height, 0, border->data, RG_DISPLAY_WRITE_NOSYNC);
                else
                    rg_display_clear_except(display.viewport.left, display.viewport.top, display.viewport.width, display.viewport.height, C_BLACK);
            }
            display.changed = false;
        }

        bool source_released = false;
        RG_PERF_BEGIN(display_work);
        const bool changed = write_update(msg.dataPtr,
            (msg.type & RG_DISPLAY_SUBMIT_HOLD_SOURCE) ? NULL : &source_released);
#ifdef RG_PERF_PROFILE
#if RG_SCREEN_DRIVER == 2
        rg_perf_display_done(msg.perf_frame, msg.perf_input_us, changed, lcd_pending);
#else
        rg_perf_display_done(msg.perf_frame, msg.perf_input_us, changed, spi_pending);
#endif
        rg_perf_draw_overlay();
#endif
        RG_PERF_END(DISPLAY, display_work);
        lcd_unlock();
        if (!source_released)
            release_display_source();

#if RG_SCREEN_DRIVER != 2 && CONFIG_ESP32P4_REV_MIN_FULL < 300
        const int64_t drain_start = rg_system_timer();
        lcd_sync();
        __atomic_fetch_add(&transfer_stats.drainTimeUs, rg_system_timer() - drain_start, __ATOMIC_RELAXED);
#endif
        __atomic_fetch_add(changed ? &transfer_stats.changedFrames : &transfer_stats.unchangedUpdates,
                           1, __ATOMIC_RELAXED);
    }
#if RG_LCD_INIT_ON_DISPLAY_CORE
    // Release the LCD_CAM and TE interrupts on their allocating core.
    lcd_deinit();
#endif
#ifdef ESP_PLATFORM
    xEventGroupSetBits(display_events, DISPLAY_TASK_STOPPED);
#endif
}

void rg_display_force_redraw(void)
{
    display.changed = true;
    // memset(screen_line_checksum, 0, sizeof(screen_line_checksum));
    rg_system_event(RG_EVENT_REDRAW, NULL);
    rg_display_sync(true);
}

const rg_display_t *rg_display_get_info(void)
{
    return &display;
}

rg_display_counters_t rg_display_get_counters(void)
{
    return counters;
}

rg_display_transfer_stats_t rg_display_get_transfer_stats(void)
{
    return (rg_display_transfer_stats_t){
        .changedFrames = __atomic_load_n(&transfer_stats.changedFrames, __ATOMIC_RELAXED),
        .unchangedUpdates = __atomic_load_n(&transfer_stats.unchangedUpdates, __ATOMIC_RELAXED),
        .ppaTimeUs = __atomic_load_n(&transfer_stats.ppaTimeUs, __ATOMIC_RELAXED),
        .ppaTransfers = __atomic_load_n(&transfer_stats.ppaTransfers, __ATOMIC_RELAXED),
        .ppaFallbacks = __atomic_load_n(&transfer_stats.ppaFallbacks, __ATOMIC_RELAXED),
        .drainTimeUs = __atomic_load_n(&transfer_stats.drainTimeUs, __ATOMIC_RELAXED),
    };
}
int rg_display_get_width(void)
{
    // return display.screen.real_width - (display.screen.margins.left + display.screen.margins.right);
    return display.screen.width;
}

int rg_display_get_height(void)
{
    // return display.screen.real_height - (display.screen.margins.top + display.screen.margins.bottom);
    return display.screen.height;
}

void rg_display_set_scaling(display_scaling_t scaling)
{
    config.scaling = RG_MIN(RG_MAX(0, scaling), RG_DISPLAY_SCALING_COUNT - 1);
    rg_settings_set_number(NS_APP, SETTING_SCALING, config.scaling);
    display.changed = true;
}

void rg_display_set_default_scaling(display_scaling_t scaling)
{
    config.scaling = rg_settings_get_number(NS_APP, SETTING_SCALING, scaling);
    display.changed = true;
}

display_scaling_t rg_display_get_scaling(void)
{
    return config.scaling;
}

void rg_display_set_custom_zoom(double factor)
{
    config.custom_zoom = RG_MIN(RG_MAX(0.1, factor), 2.0);
    rg_settings_set_number(NS_APP, SETTING_CUSTOM_ZOOM, config.custom_zoom);
    display.changed = true;
}

double rg_display_get_custom_zoom(void)
{
    return config.custom_zoom;
}

void rg_display_set_filter(display_filter_t filter)
{
    config.filter = RG_MIN(RG_MAX(0, filter), RG_DISPLAY_FILTER_COUNT - 1);
    rg_settings_set_number(NS_APP, SETTING_FILTER, config.filter);
    display.changed = true;
}

display_filter_t rg_display_get_filter(void)
{
    return config.filter;
}

void rg_display_set_rotation(display_rotation_t rotation)
{
    config.rotation = RG_MIN(RG_MAX(0, rotation), RG_DISPLAY_ROTATION_COUNT - 1);
    rg_settings_set_number(NS_APP, SETTING_SCALING, config.rotation);
    display.changed = true;
}

display_rotation_t rg_display_get_rotation(void)
{
    return config.rotation;
}

void rg_display_set_backlight(display_backlight_t percent)
{
    config.backlight = RG_MIN(RG_MAX(percent, RG_DISPLAY_BACKLIGHT_MIN), RG_DISPLAY_BACKLIGHT_MAX);
    rg_settings_set_number(NS_GLOBAL, SETTING_BACKLIGHT, config.backlight);
    lcd_set_backlight(config.backlight);
}

void rg_display_set_backlight_raw(float percent)
{
    lcd_set_backlight(RG_MIN(RG_MAX(percent, 0), RG_DISPLAY_BACKLIGHT_MAX));
}

display_backlight_t rg_display_get_backlight(void)
{
    return config.backlight;
}

void rg_display_set_border(const char *filename)
{
    free(config.border_file);
    config.border_file = NULL;

    if (load_border_file(filename))
    {
        rg_settings_set_string(NS_APP, SETTING_BORDER, filename);
        config.border_file = strdup(filename);
    }
    else
    {
        rg_settings_set_string(NS_APP, SETTING_BORDER, NULL);
        config.border_file = NULL;
    }
    display.changed = true;
}

char *rg_display_get_border(void)
{
    return rg_settings_get_string(NS_APP, SETTING_BORDER, NULL);
}

bool rg_display_uses_frame_copy(void)
{
#if RG_DISPLAY_ASYNC_FRAMES
    return !rg_system_get_app()->isLauncher;
#else
    return false;
#endif
}

void rg_display_submit_aspect(const rg_surface_t *update, uint32_t flags, int logical_width)
{
    const int64_t time_start = rg_system_timer();

    // Those things should probably be asserted, but this is a new system let's be forgiving...
    if (!update || !update->data)
        return;
    if (logical_width <= 0)
        logical_width = update->width;
#ifdef RG_PERF_PROFILE
    if (!rg_perf_lcd_enabled())
        return;
#endif

    const bool copy_frame = rg_display_uses_frame_copy() && !(flags & RG_DISPLAY_SUBMIT_BORROW);
    // The queue retains its entry until write_update has consumed the source.
    // Serialize producers without waiting, then reuse the owned snapshot only
    // when the queue is empty. Slow SPI drops presentations, not game time.
    if (copy_frame)
    {
        if (!rg_mutex_take(frame_copy_lock, 0))
            return;
        if (!rg_display_sync(false))
        {
            rg_mutex_give(frame_copy_lock);
            return;
        }
        if (!frame_copy || frame_copy->width != update->width ||
            frame_copy->height != update->height || frame_copy->format != update->format)
        {
            rg_surface_free(frame_copy);
            frame_copy = rg_surface_create(update->width, update->height, update->format, MEM_SLOW | MEM_NOPANIC);
            if (!frame_copy)
            {
                rg_mutex_give(frame_copy_lock);
                return;
            }
        }
        if (update->stride == frame_copy->stride)
        {
            // Most emulator surfaces are tightly packed. Let the optimized
            // memcpy handle the whole snapshot instead of 144-320 tiny calls.
            memcpy(frame_copy->data, (const uint8_t *)update->data + update->offset,
                   (size_t)frame_copy->stride * update->height);
        }
        else
        {
            for (int y = 0; y < update->height; ++y)
                memcpy((uint8_t *)frame_copy->data + y * frame_copy->stride,
                       (const uint8_t *)update->data + update->offset + y * update->stride, frame_copy->stride);
        }
        if ((update->format & RG_PIXEL_PALETTE) && update->palette)
            memcpy(frame_copy->palette, update->palette, update->format == RG_PIXEL_PAL888 ? 768 : 512);
        update = frame_copy;
    }

    if (display.source.width != update->width || display.source.height != update->height ||
        display.source.logical_width != logical_width)
    {
        rg_display_sync(true);
#if RG_SCREEN_PREFER_NATIVE_SCALING
        const rg_app_t *app = rg_system_get_app();
        if (!display.source.width && app->romPath && *app->romPath &&
            logical_width <= display.screen.width &&
            update->height <= display.screen.height)
            rg_display_set_default_scaling(RG_DISPLAY_SCALING_OFF);
#endif
        display.source.width = update->width;
        display.source.logical_width = logical_width;
        display.source.height = update->height;
        display.changed = true;
    }

    rg_task_msg_t message = {
        .type = flags & RG_DISPLAY_SUBMIT_HOLD_SOURCE,
        .dataPtr = update,
    };
#ifdef RG_PERF_PROFILE
    rg_perf_submit(&message.perf_frame, &message.perf_input_us);
#endif
    rg_task_send(display_task_queue, &message);
    if (copy_frame)
        rg_mutex_give(frame_copy_lock);

    counters.blockTime += rg_system_timer() - time_start;
    counters.totalFrames++;
}

void rg_display_submit(const rg_surface_t *update, uint32_t flags)
{
    rg_display_submit_aspect(update, flags, 0);
}

bool rg_display_sync(bool block)
{
    while (block && rg_task_messages_waiting(display_task_queue))
    {
#ifdef ESP_PLATFORM
        // Recheck the queue after waking: a producer may have queued another frame.
        xEventGroupWaitBits(display_events, DISPLAY_FRAME_RELEASED, pdTRUE, pdFALSE, portMAX_DELAY);
#else
        rg_task_delay(1);
#endif
    }
    return !rg_task_messages_waiting(display_task_queue);
}

#ifdef RG_PERF_PROFILE
void rg_display_drain(void)
{
    lcd_lock();
#if RG_SCREEN_DRIVER == 2
    lcd_sync();
#else
    spi_drain();
#endif
    lcd_unlock();
}
#endif

void rg_display_write_rect(int left, int top, int width, int height, int stride, const uint16_t *buffer, uint32_t flags)
{
    RG_ASSERT_ARG(buffer);

    // calc stride before clipping width
    stride = RG_MAX(stride, width * 2);

    // Clip to the visible screen while preserving the caller's source stride.
    int skip_x = RG_MAX(-left, 0);
    int skip_y = RG_MAX(-top, 0);
    left += skip_x;
    top += skip_y;
    width -= skip_x;
    height -= skip_y;
    width = RG_MIN(width, display.screen.width - left);
    height = RG_MIN(height, display.screen.height - top);
    if (width <= 0 || height <= 0)
        return;

    buffer = (const void *)((const uint8_t *)buffer + (size_t)skip_y * stride + (size_t)skip_x * 2);
    if (!(flags & RG_DISPLAY_WRITE_NOSYNC))
        rg_display_sync(true);

    lcd_lock();
    invalidate_display_rows(top, height);

    lcd_set_window(left + display.screen.margins.left, top + display.screen.margins.top, width, height);

    for (size_t y = 0; y < height;)
    {
        uint16_t *lcd_buffer = lcd_get_buffer(lcd_buffer_pixels);
        size_t num_lines = RG_MIN(lcd_buffer_pixels / width, height - y);

        // Treat tightly packed stripes as one span, including GUI surfaces.
        const bool contiguous = stride == width * (int)sizeof(*buffer);
        const bool source_is_le = !(flags & RG_DISPLAY_WRITE_NOSWAP);
        const size_t spans = contiguous ? 1 : num_lines;
        const size_t pixels = contiguous ? width * num_lines : width;
        for (size_t line = 0; line < spans; ++line)
        {
            const uint16_t *src = (const void *)((const uint8_t *)buffer + (y + line) * stride);
            uint16_t *dst = lcd_buffer + line * width;
            if (source_is_le == LCD_RGB565_LE)
                memcpy(dst, src, pixels * sizeof(*dst));
#if CONFIG_IDF_TARGET_ESP32P4
            else
                p4_copy_rgb565_be(dst, src, pixels);
#else
            else
                for (size_t i = 0; i < pixels; ++i)
                    dst[i] = __builtin_bswap16(src[i]);
#endif
        }

        lcd_send_buffer(lcd_buffer, width * num_lines);
        y += num_lines;
    }

    lcd_sync();
    lcd_unlock();
}

void rg_display_clear_rect(int left, int top, int width, int height, uint16_t color_le)
{
    const uint16_t color = LCD_RGB565_LE ? color_le : __builtin_bswap16(color_le);

    // Painting the panel directly invalidates whatever the GUI thought was behind its overlays: a
    // dialog composited over a stale surface would show the screen that used to be there (which is
    // what happens during a firmware update, where the screen is cleared before each stage).
    rg_gui_set_backdrop(NULL);

    // Clears use panel coordinates so they can also paint the physical margins.
    int right = RG_MIN(left + display.screen.margins.left + width, display.screen.real_width);
    int bottom = RG_MIN(top + display.screen.margins.top + height, display.screen.real_height);
    left = RG_MAX(left + display.screen.margins.left, 0);
    top = RG_MAX(top + display.screen.margins.top, 0);
    width = right - left;
    height = bottom - top;
    if (width <= 0 || height <= 0)
        return;

    lcd_lock();
    int visible_top = RG_MAX(0, top - display.screen.margins.top);
    int visible_bottom = RG_MIN(display.screen.height, bottom - display.screen.margins.top);
    if (visible_bottom > visible_top)
        invalidate_display_rows(visible_top, visible_bottom - visible_top);

    lcd_set_window(left, top, width, height);
    for (int remaining = width * height; remaining > 0;)
    {
        uint16_t *buffer = lcd_get_buffer(lcd_buffer_pixels);
        int count = RG_MIN(remaining, lcd_buffer_pixels);
        if ((uint8_t)color == (color >> 8))
            memset(buffer, color, count * sizeof(*buffer));
        else
            for (int i = 0; i < count; ++i)
                buffer[i] = color;
        lcd_send_buffer(buffer, count);
        remaining -= count;
    }
    lcd_unlock();
}

void rg_display_clear_except(int left, int top, int width, int height, uint16_t color_le)
{
    // Clear everything except the specified area
    // FIXME: Do not ignore left/top...
    int left_offset = -display.screen.margins.left;
    int top_offset = -display.screen.margins.top;
    int horiz = (display.screen.real_width - width + 1) / 2;
    int vert = (display.screen.real_height - height + 1) / 2;
    rg_display_clear_rect(left_offset, top_offset, horiz, display.screen.real_height, color_le); // Left
    rg_display_clear_rect(left_offset + horiz + width, top_offset, horiz, display.screen.real_height, color_le); // Right
    rg_display_clear_rect(left_offset + horiz, top_offset, display.screen.real_width - horiz * 2, vert, color_le); // Top
    rg_display_clear_rect(left_offset + horiz, top_offset + vert + height, display.screen.real_width - horiz * 2, vert, color_le); // Bottom
}

void rg_display_clear(uint16_t color_le)
{
    // We ignore margins here, we want to fill the entire screen
    rg_display_clear_rect(-display.screen.margins.left, -display.screen.margins.top, display.screen.real_width,
                          display.screen.real_height, color_le);
}

void rg_display_deinit(void)
{
    rg_display_sync(true);
    rg_task_send(display_task_queue, &(rg_task_msg_t){.type = RG_TASK_MSG_STOP});
#ifdef ESP_PLATFORM
    xEventGroupWaitBits(display_events, DISPLAY_TASK_STOPPED, pdTRUE, pdFALSE, portMAX_DELAY);
#endif
    rg_surface_free(frame_copy);
    frame_copy = NULL;
    rg_mutex_free(frame_copy_lock);
    frame_copy_lock = NULL;
#if CONFIG_IDF_TARGET_ESP32P4
    p4_scaler_deinit();
#endif
#if RG_SCREEN_DRIVER == 2
    scan_source_valid = false;
#endif
#if !RG_LCD_INIT_ON_DISPLAY_CORE
    lcd_deinit();
#endif
    RG_LOGI("Display terminated.\n");
}

void rg_display_init(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    ppa_unavailable = !rg_p4_caps()->ppa;
#endif
    RG_LOGI("Initialization...\n");
    // TO DO: We probably should call the setters to ensure valid values...
    config = (rg_display_config_t){
        .backlight = rg_settings_get_number(NS_GLOBAL, SETTING_BACKLIGHT, 80),
        .scaling = rg_settings_get_number(NS_APP, SETTING_SCALING, RG_DISPLAY_SCALING_FIT),
        .filter = rg_settings_get_number(NS_APP, SETTING_FILTER, RG_DISPLAY_FILTER_BOTH),
        .rotation = rg_settings_get_number(NS_APP, SETTING_ROTATION, RG_DISPLAY_ROTATION_AUTO),
        .border_file = rg_settings_get_string(NS_APP, SETTING_BORDER, NULL),
        .custom_zoom = rg_settings_get_number(NS_APP, SETTING_CUSTOM_ZOOM, 1.0),
    };
    display = (rg_display_t){
        .screen.real_width = RG_SCREEN_WIDTH,
        .screen.real_height = RG_SCREEN_HEIGHT,
        .screen.width = RG_SCREEN_WIDTH,
        .screen.height = RG_SCREEN_HEIGHT,
        .screen.margins = RG_SCREEN_VISIBLE_AREA,
        .changed = true,
    };
    display.screen.width -= display.screen.margins.left + display.screen.margins.right;
    display.screen.height -= display.screen.margins.top + display.screen.margins.bottom;
#ifdef ESP_PLATFORM
    if (!display_events)
        display_events = xEventGroupCreate();
    RG_ASSERT(display_events, "Unable to allocate display completion event");
    xEventGroupClearBits(display_events, DISPLAY_FRAME_RELEASED | DISPLAY_TASK_STOPPED | DISPLAY_TASK_READY);
#endif
#if RG_LCD_INIT_ON_DISPLAY_CORE
    const size_t stack_size = 6 * 1024;
#else
    const size_t stack_size = 4 * 1024;
    start_panel();
#endif
    display_task_queue = rg_task_create("rg_display", &display_task, NULL, stack_size, RG_TASK_PRIORITY_6, RG_TASK_AFFINITY_DISPLAY);
    RG_ASSERT(display_task_queue, "Unable to start display task");
#ifdef ESP_PLATFORM
    xEventGroupWaitBits(display_events, DISPLAY_TASK_READY, pdTRUE, pdFALSE, portMAX_DELAY);
#endif
    if (rg_display_uses_frame_copy())
    {
        frame_copy_lock = rg_mutex_create();
        RG_ASSERT(frame_copy_lock, "Unable to allocate frame ownership lock");
    }
    if (config.border_file)
        load_border_file(config.border_file);
    RG_LOGI("Display ready.\n");
}
