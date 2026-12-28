#include <freertos/semphr.h>
#include <driver/gpio.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <esp_lcd_io_i80.h>
#include <esp_lcd_panel_commands.h>
#include <esp_lcd_panel_io.h>
#include <esp_timer.h>
#include "backlight.h"

#define I80_BUFFER_COUNT 2
#define I80_FRAME_PIXELS (RG_SCREEN_WIDTH * RG_SCREEN_HEIGHT)
#define I80_DMA_ALIGN 64 // P4 L2 cache line (also the PSRAM DMA alignment)
#define LCD_RGB565_LE 1

static esp_lcd_i80_bus_handle_t lcd_bus;
static esp_lcd_panel_io_handle_t lcd_io;
static SemaphoreHandle_t lcd_mutex, lcd_completed;
static uint16_t *lcd_buffers[I80_BUFFER_COUNT];
static uint16_t *lcd_render_pixels, *lcd_scan_buffers[2];
static unsigned lcd_next_scan_buffer;
static unsigned lcd_next_buffer, lcd_pending;
static int lcd_write_command;
static int lcd_left = -1, lcd_right = -1, lcd_top = -1, lcd_bottom = -1;
static bool lcd_scan_order;

#ifdef RG_GPIO_LCD_TE
static SemaphoreHandle_t lcd_vblank;
static bool lcd_te_timed_out;
static volatile uint32_t lcd_te_edge_us;
static uint32_t lcd_te_used_us;

static void IRAM_ATTR lcd_te_edge(void *arg)
{
    BaseType_t wake = pdFALSE;
    lcd_te_edge_us = (uint32_t)esp_timer_get_time();
    xSemaphoreGiveFromISR((SemaphoreHandle_t)arg, &wake);
    if (wake)
        portYIELD_FROM_ISR();
}

static bool lcd_take_te_edge(uint32_t deadline_us, int first_row)
{
    const uint32_t edge_us = lcd_te_edge_us;
    if (edge_us == lcd_te_used_us || (uint32_t)esp_timer_get_time() - edge_us > deadline_us ||
        (first_row == 0 && !gpio_get_level(RG_GPIO_LCD_TE)))
        return false;
    lcd_te_used_us = edge_us;
    return true;
}

static void lcd_wait_for_vblank(int first_row)
{
    // Preserve 250 us of the specified blanking pulse for DMA startup. An
    // inset window can also use part of the active scan before its first row.
    // Both controllers specify at least 13 ms for the 480-line active interval.
#ifdef RG_LCD_I80_ST7796S
    const uint32_t deadline_us = 750 + first_row * 20;
#else
    const uint32_t deadline_us = 250 + first_row * 20;
#endif
    if (xSemaphoreTake(lcd_vblank, 0) == pdTRUE)
    {
        lcd_te_timed_out = false;
        if (lcd_take_te_edge(deadline_us, first_row))
            return;
    }
    if (lcd_te_timed_out)
        return;

    TimeOut_t timeout;
    TickType_t ticks = pdMS_TO_TICKS(25) + 1;
    vTaskSetTimeOutState(&timeout);
    while (xSemaphoreTake(lcd_vblank, ticks) == pdTRUE)
    {
        if (lcd_take_te_edge(deadline_us, first_row))
            return;
        if (xTaskCheckForTimeOut(&timeout, &ticks) == pdTRUE)
            break;
    }
    // A missing TE wire should only stall a single frame.
    lcd_te_timed_out = true;
}
#endif

static inline void lcd_lock(void)
{
    xSemaphoreTakeRecursive(lcd_mutex, portMAX_DELAY);
}

static inline void lcd_unlock(void)
{
    xSemaphoreGiveRecursive(lcd_mutex);
}

static bool IRAM_ATTR lcd_color_done(esp_lcd_panel_io_handle_t io,
                                    esp_lcd_panel_io_event_data_t *event, void *context)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(context, &wake);
    return wake == pdTRUE;
}

static void lcd_reclaim_buffer(void)
{
    if (xSemaphoreTake(lcd_completed, pdMS_TO_TICKS(2500)) != pdTRUE)
        RG_PANIC("LCD i80 completion timed out");
    --lcd_pending;
#ifdef RG_PERF_PROFILE
    rg_perf_lcd_reclaimed();
#endif
}

static void lcd_sync(void)
{
    lcd_lock();
    while (lcd_pending)
        lcd_reclaim_buffer();
    lcd_unlock();
}

#ifdef RG_P4_SELFTEST
static void lcd_diagnostic_sync(void)
{
    lcd_sync();
}
#endif

static void lcd_set_address_order(bool scan_order)
{
    if (lcd_scan_order == scan_order)
        return;
    const uint8_t madctl = LCD_CMD_BGR_BIT |
        (scan_order ? 0 : LCD_CMD_MX_BIT | LCD_CMD_MY_BIT | LCD_CMD_MV_BIT);
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_MADCTL, &madctl, 1));
    lcd_scan_order = scan_order;
    lcd_left = lcd_right = lcd_top = lcd_bottom = -1;
}

static void lcd_set_address_window(int left, int top, int width, int height)
{
    const int right = left + width - 1;
    const int bottom = top + height - 1;
    const uint8_t columns[] = {left >> 8, left & 0xff, right >> 8, right & 0xff};
    const uint8_t rows[] = {top >> 8, top & 0xff, bottom >> 8, bottom & 0xff};
    if (left != lcd_left || right != lcd_right)
    {
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_CASET, columns, sizeof(columns)));
        lcd_left = left;
        lcd_right = right;
    }
    if (top != lcd_top || bottom != lcd_bottom)
    {
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_RASET, rows, sizeof(rows)));
        lcd_top = top;
        lcd_bottom = bottom;
    }
    // RAMWR resets the panel's cursor even when both address ranges match.
    lcd_write_command = LCD_CMD_RAMWR;
}

static void lcd_set_window(int left, int top, int width, int height)
{
    lcd_set_address_order(false);
    lcd_set_address_window(left, top, width, height);
}

static inline uint16_t *lcd_get_buffer(size_t length)
{
    RG_ASSERT_ARG(length <= lcd_buffer_pixels);
    if (lcd_pending == I80_BUFFER_COUNT)
        lcd_reclaim_buffer();
    return lcd_buffers[lcd_next_buffer];
}

static inline void lcd_color_queued(void)
{
    lcd_write_command = LCD_CMD_RAMWRC;
    lcd_next_buffer = (lcd_next_buffer + 1) % I80_BUFFER_COUNT;
    ++lcd_pending;
}

static inline void lcd_send_buffer(uint16_t *buffer, size_t length)
{
    if (length == 0)
        return;
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_color(lcd_io, lcd_write_command, buffer, length * sizeof(*buffer)));
#ifdef RG_PERF_PROFILE
    rg_perf_lcd_bytes(length * sizeof(*buffer));
#endif
    lcd_color_queued();
}

static void lcd_pack_scan_order(uint16_t *dest, const uint16_t *source, int width, int height)
{
    // In landscape the rightmost column is the first native GRAM row.
    // Tile the reversed transpose so reads and writes reuse cache lines.
    const int tile = 16;
    for (int row = 0; row < width; row += tile)
    {
        const int row_end = RG_MIN(width, row + tile);
        for (int col = 0; col < height; col += tile)
        {
            const int col_end = RG_MIN(height, col + tile);
            int y = row;
            for (; y + 3 < row_end; y += 4)
            {
                uint16_t *out0 = dest + y * height;
                uint16_t *out1 = out0 + height;
                uint16_t *out2 = out1 + height;
                uint16_t *out3 = out2 + height;
                int input = (height - 1 - col) * width + width - 1 - y;
                for (int x = col; x < col_end; ++x, input -= width)
                {
                    out0[x] = source[input];
                    out1[x] = source[input - 1];
                    out2[x] = source[input - 2];
                    out3[x] = source[input - 3];
                }
            }
            for (; y < row_end; ++y)
            {
                for (int x = col; x < col_end; ++x)
                    dest[y * height + x] = source[(height - 1 - x) * width + width - 1 - y];
            }
        }
    }
}

static uint32_t lcd_present_scan(int left, int top, int width, int height, bool cpu_written)
{
    uint16_t *scan_pixels = lcd_scan_buffers[lcd_next_scan_buffer];
    lcd_next_scan_buffer ^= 1;

    // Prepare the entire transfer before TE so rendering, cache writeback and
    // window commands cannot stall the write after the panel starts scanning.
    const size_t count = (size_t)width * height;
    const size_t dma_pixels = count & ~(I80_DMA_ALIGN / sizeof(*scan_pixels) - 1);
    const size_t tail_pixels = count - dma_pixels;
    // SRM wrote straight to memory. Only the CPU fallback needs a writeback
    // before TE. The i80 driver also checks the cache when queuing the DMA.
    if (cpu_written && dma_pixels)
        ESP_ERROR_CHECK(esp_cache_msync(scan_pixels, dma_pixels * sizeof(*scan_pixels), ESP_CACHE_MSYNC_FLAG_DIR_C2M));

    const int64_t drain_start = rg_system_timer();
    lcd_sync();
    const uint32_t drain_us = rg_system_timer() - drain_start;
    uint16_t *tail = NULL;
    if (tail_pixels)
    {
        tail = lcd_buffers[(lcd_next_buffer + (dma_pixels != 0)) % I80_BUFFER_COUNT];
        memcpy(tail, scan_pixels + dma_pixels, tail_pixels * sizeof(*tail));
    }

    const int first_row = RG_SCREEN_WIDTH - left - width;
    lcd_set_address_order(true);
    lcd_set_address_window(RG_SCREEN_HEIGHT - top - height, first_row, height, width);
#ifdef RG_GPIO_LCD_TE
    lcd_wait_for_vblank(first_row);
#endif
    lcd_send_buffer(scan_pixels, dma_pixels);
    lcd_send_buffer(tail, tail_pixels);
    return drain_us;
}

static void lcd_init(void)
{
    lcd_init_backlight();
    lcd_mutex = xSemaphoreCreateRecursiveMutex();
    lcd_completed = xSemaphoreCreateCounting(I80_BUFFER_COUNT, 0);
    RG_ASSERT(lcd_mutex && lcd_completed, "Unable to allocate LCD synchronization objects");
    lcd_next_buffer = lcd_pending = lcd_next_scan_buffer = 0;
    lcd_left = lcd_right = lcd_top = lcd_bottom = -1;
    lcd_scan_order = true; // Force the landscape MADCTL write after reset.

    const esp_lcd_i80_bus_config_t bus_config = {
        .dc_gpio_num = RG_GPIO_LCD_DC,
        .wr_gpio_num = RG_GPIO_LCD_WR,
        .clk_src = LCD_CLK_SRC_PLL160M,
        .data_gpio_nums = RG_GPIO_LCD_DATA,
        .bus_width = 16,
        .max_transfer_bytes = I80_FRAME_PIXELS * sizeof(uint16_t),
#if CONFIG_ESP32P4_REV_MIN_FULL >= 300
        .dma_burst_size = I80_DMA_ALIGN,
#endif
    };
    ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus_config, &lcd_bus));

    const esp_lcd_panel_io_i80_config_t io_config = {
        .cs_gpio_num = RG_GPIO_LCD_CS,
        .pclk_hz = RG_SCREEN_SPEED,
        .trans_queue_depth = I80_BUFFER_COUNT,
        .on_color_trans_done = lcd_color_done,
        .user_ctx = lcd_completed,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_levels = {.dc_data_level = 1},
        // One native RGB565 word per strobe, with its high bit on D15.
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(lcd_bus, &io_config, &lcd_io));
    for (int i = 0; i < I80_BUFFER_COUNT; ++i)
    {
        lcd_buffers[i] = esp_lcd_i80_alloc_draw_buffer(lcd_io, LCD_BUFFER_LENGTH * sizeof(uint16_t), MALLOC_CAP_INTERNAL);
        RG_ASSERT(lcd_buffers[i], "Unable to allocate LCD DMA buffer");
    }
    lcd_render_pixels = heap_caps_malloc(I80_FRAME_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    RG_ASSERT(lcd_render_pixels, "Unable to allocate LCD render buffer");
    for (int i = 0; i < 2; ++i)
    {
        // P4 LCD GDMA reads PSRAM directly. MALLOC_CAP_DMA selects internal heap on this port.
        lcd_scan_buffers[i] = heap_caps_aligned_alloc(I80_DMA_ALIGN, bus_config.max_transfer_bytes,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        RG_ASSERT(lcd_scan_buffers[i], "Unable to allocate LCD frame buffer");
    }

    ESP_ERROR_CHECK(gpio_set_level(RG_GPIO_LCD_RST, 0));
    ESP_ERROR_CHECK(gpio_set_direction(RG_GPIO_LCD_RST, GPIO_MODE_OUTPUT));
    rg_usleep(20 * 1000);
    ESP_ERROR_CHECK(gpio_set_level(RG_GPIO_LCD_RST, 1));
    rg_usleep(120 * 1000);

    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_SLPOUT, NULL, 0));
    rg_usleep(120 * 1000);
#ifdef RG_LCD_I80_ST7796S
    // Sitronix extended commands. Use the panel settings from the P4 ST7796
    // target, including normal GRAM access and a 480-line gate scan.
    const uint8_t unlock1 = 0xc3, unlock2 = 0x96, lock1 = 0x3c, lock2 = 0x69;
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xf0, &unlock1, 1));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xf0, &unlock2, 1));
    const uint8_t inversion = 0x01, power2 = 0x06, power3 = 0xa7, vcom = 0x18;
    const uint8_t display_function[] = {0x80, 0x02, 0x3b};
    const uint8_t output_timing[] = {0x40, 0x8a, 0x00, 0x00, 0x29, 0x19, 0xa5, 0x33};
    const uint8_t gamma_positive[] = {0xf0, 0x09, 0x0b, 0x06, 0x04, 0x15, 0x2f, 0x54, 0x42, 0x3c, 0x17, 0x14, 0x18, 0x1b};
    const uint8_t gamma_negative[] = {0xe0, 0x09, 0x0b, 0x06, 0x04, 0x03, 0x2b, 0x43, 0x42, 0x3b, 0x16, 0x14, 0x17, 0x1b};
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xb4, &inversion, 1));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xb6, display_function, sizeof(display_function)));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xe8, output_timing, sizeof(output_timing)));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xc1, &power2, 1));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xc2, &power3, 1));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xc5, &vcom, 1));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xe0, gamma_positive, sizeof(gamma_positive)));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xe1, gamma_negative, sizeof(gamma_negative)));
    const uint8_t porch[] = {16, 16, 0, 4};
    const uint8_t frame_rate[] = {0xb0, 0x10};
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xb5, porch, sizeof(porch)));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xb1, frame_rate, sizeof(frame_rate)));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xf0, &lock1, 1));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xf0, &lock2, 1));
#endif
    const uint8_t pixel_format = 0x55; // RGB565
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_COLMOD, &pixel_format, 1));
    lcd_set_address_order(false);
#ifdef RG_GPIO_LCD_TE
    lcd_vblank = xSemaphoreCreateBinary();
    lcd_te_timed_out = false;
    lcd_te_used_us = lcd_te_edge_us = 0;
    RG_ASSERT(lcd_vblank, "Unable to allocate LCD TE semaphore");
    const gpio_config_t te_config = {
        .pin_bit_mask = 1ULL << RG_GPIO_LCD_TE,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&te_config));
    esp_err_t status = gpio_install_isr_service(0);
    if (status != ESP_ERR_INVALID_STATE)
        ESP_ERROR_CHECK(status);
    ESP_ERROR_CHECK(gpio_isr_handler_add(RG_GPIO_LCD_TE, lcd_te_edge, lcd_vblank));
#ifndef RG_LCD_I80_ST7796S
    // The TE porch lowers the nominal reset scan rate below 60 Hz.
    // FRS 11, DIVA 0, RTNA 17 gives about 65.65 Hz with the TE porch.
    const uint8_t frame_rate[] = {0xB0, 0x11};
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xB1, frame_rate, sizeof(frame_rate)));
#endif
    const uint8_t te_mode = 0; // One rising edge at vertical blank.
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_TEON, &te_mode, 1));
#endif
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_DISPON, NULL, 0));
}

static void lcd_deinit(void)
{
    lcd_sync();
#ifdef RG_GPIO_LCD_TE
    ESP_ERROR_CHECK(gpio_isr_handler_remove(RG_GPIO_LCD_TE));
    vSemaphoreDelete(lcd_vblank);
#endif
    ESP_ERROR_CHECK(esp_lcd_panel_io_del(lcd_io));
    ESP_ERROR_CHECK(esp_lcd_del_i80_bus(lcd_bus));
    for (int i = 0; i < I80_BUFFER_COUNT; ++i)
        free(lcd_buffers[i]);
    free(lcd_render_pixels);
    for (int i = 0; i < 2; ++i)
        free(lcd_scan_buffers[i]);
    vSemaphoreDelete(lcd_completed);
    vSemaphoreDelete(lcd_mutex);
}
