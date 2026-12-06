#include <freertos/semphr.h>
#include <driver/gpio.h>
#include <esp_lcd_io_i80.h>
#include <esp_lcd_panel_commands.h>
#include <esp_lcd_panel_io.h>
#include "backlight.h"

#define I80_BUFFER_COUNT 3

static esp_lcd_i80_bus_handle_t lcd_bus;
static esp_lcd_panel_io_handle_t lcd_io;
static SemaphoreHandle_t lcd_mutex, lcd_completed;
static uint16_t *lcd_buffers[I80_BUFFER_COUNT];
static unsigned lcd_next_buffer, lcd_pending;
static int lcd_write_command;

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

static void lcd_set_window(int left, int top, int width, int height)
{
    const int right = left + width - 1;
    const int bottom = top + height - 1;
    const uint8_t columns[] = {left >> 8, left & 0xff, right >> 8, right & 0xff};
    const uint8_t rows[] = {top >> 8, top & 0xff, bottom >> 8, bottom & 0xff};
    // Polling commands wait for all queued color transfers in the IDF driver.
    // Reap the corresponding completions before updating the address window.
    lcd_sync();
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_CASET, columns, sizeof(columns)));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_RASET, rows, sizeof(rows)));
    lcd_write_command = LCD_CMD_RAMWR;
}

static inline uint16_t *lcd_get_buffer(size_t length)
{
    RG_ASSERT_ARG(length <= lcd_buffer_pixels);
    if (lcd_pending == I80_BUFFER_COUNT)
        lcd_reclaim_buffer();
    return lcd_buffers[lcd_next_buffer];
}

static inline void lcd_send_buffer(uint16_t *buffer, size_t length)
{
    if (length == 0)
        return;
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_color(lcd_io, lcd_write_command, buffer, length * sizeof(*buffer)));
    lcd_write_command = LCD_CMD_RAMWRC;
    lcd_next_buffer = (lcd_next_buffer + 1) % I80_BUFFER_COUNT;
    ++lcd_pending;
}

static void lcd_init(void)
{
    lcd_init_backlight();
    lcd_mutex = xSemaphoreCreateRecursiveMutex();
    lcd_completed = xSemaphoreCreateCounting(I80_BUFFER_COUNT, 0);
    RG_ASSERT(lcd_mutex && lcd_completed, "Unable to allocate LCD synchronization objects");
    lcd_next_buffer = lcd_pending = 0;

    const esp_lcd_i80_bus_config_t bus_config = {
        .dc_gpio_num = RG_GPIO_LCD_DC,
        .wr_gpio_num = RG_GPIO_LCD_WR,
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .data_gpio_nums = RG_GPIO_LCD_DATA,
        .bus_width = 16,
        .max_transfer_bytes = LCD_BUFFER_LENGTH * sizeof(uint16_t),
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
        // Retro-Go renders RGB565 in big-endian byte order. The panel takes
        // each pixel as one word with its most significant bit on D15.
        .flags.swap_color_bytes = 1,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(lcd_bus, &io_config, &lcd_io));
    for (int i = 0; i < I80_BUFFER_COUNT; ++i)
    {
        lcd_buffers[i] = esp_lcd_i80_alloc_draw_buffer(lcd_io, bus_config.max_transfer_bytes, MALLOC_CAP_INTERNAL);
        RG_ASSERT(lcd_buffers[i], "Unable to allocate LCD DMA buffer");
    }

    ESP_ERROR_CHECK(gpio_set_level(RG_GPIO_LCD_RST, 0));
    ESP_ERROR_CHECK(gpio_set_direction(RG_GPIO_LCD_RST, GPIO_MODE_OUTPUT));
    rg_usleep(20 * 1000);
    ESP_ERROR_CHECK(gpio_set_level(RG_GPIO_LCD_RST, 1));
    rg_usleep(120 * 1000);

    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_SLPOUT, NULL, 0));
    rg_usleep(120 * 1000);
    const uint8_t pixel_format = 0x55; // RGB565
    const uint8_t madctl = LCD_CMD_MX_BIT | LCD_CMD_MY_BIT | LCD_CMD_MV_BIT | LCD_CMD_BGR_BIT;
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_COLMOD, &pixel_format, 1));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_MADCTL, &madctl, 1));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, LCD_CMD_DISPON, NULL, 0));
}

static void lcd_deinit(void)
{
    lcd_sync();
    ESP_ERROR_CHECK(esp_lcd_panel_io_del(lcd_io));
    ESP_ERROR_CHECK(esp_lcd_del_i80_bus(lcd_bus));
    for (int i = 0; i < I80_BUFFER_COUNT; ++i)
        free(lcd_buffers[i]);
    vSemaphoreDelete(lcd_completed);
    vSemaphoreDelete(lcd_mutex);
}
