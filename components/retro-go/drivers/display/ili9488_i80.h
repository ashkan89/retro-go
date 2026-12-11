#include <freertos/semphr.h>
#include <driver/gpio.h>
#include <esp_lcd_io_i80.h>
#include <esp_lcd_panel_commands.h>
#include <esp_lcd_panel_io.h>
#include "backlight.h"

#define I80_BUFFER_COUNT 2
#define LCD_RGB565_LE 1

static esp_lcd_i80_bus_handle_t lcd_bus;
static esp_lcd_panel_io_handle_t lcd_io;
static SemaphoreHandle_t lcd_mutex, lcd_completed;
static uint16_t *lcd_buffers[I80_BUFFER_COUNT];
static unsigned lcd_next_buffer, lcd_pending;
static int lcd_write_command;
static int lcd_left = -1, lcd_right = -1, lcd_top = -1, lcd_bottom = -1;

#ifdef RG_GPIO_LCD_TE
static SemaphoreHandle_t lcd_vblank;
static bool lcd_te_timed_out;

static void IRAM_ATTR lcd_te_edge(void *arg)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)arg, &wake);
    if (wake)
        portYIELD_FROM_ISR();
}

static void lcd_wait_for_vblank(void)
{
    // Accept a pulse that arrived while staging if vertical blank is
    // still active. Discard an edge from an earlier scan.
    if (xSemaphoreTake(lcd_vblank, 0) == pdTRUE)
    {
        lcd_te_timed_out = false;
        if (gpio_get_level(RG_GPIO_LCD_TE))
            return;
    }
    // After a missing pulse, keep presenting until an edge returns.
    if (!lcd_te_timed_out)
        lcd_te_timed_out = xSemaphoreTake(lcd_vblank, pdMS_TO_TICKS(22) + 1) != pdTRUE;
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
    lcd_color_queued();
}

static bool lcd_send_ppa_rows(const uint16_t *pixels, size_t count)
{
    const size_t bytes = count * sizeof(*pixels);
    // The PPA allocation is cache-line aligned. Row trimming may change
    // the start or length, so keep the internal DMA buffers as a fallback.
    if (((uintptr_t)pixels | bytes) & 63)
        return false;
    if (lcd_pending == I80_BUFFER_COUNT)
        lcd_reclaim_buffer();
    const esp_err_t status = esp_lcd_panel_io_tx_color(lcd_io, lcd_write_command, pixels, bytes);
    if (status == ESP_ERR_INVALID_ARG)
        return false;
    ESP_ERROR_CHECK(status);
    lcd_color_queued();
    return true;
}

static void lcd_init(void)
{
    lcd_init_backlight();
    lcd_mutex = xSemaphoreCreateRecursiveMutex();
    lcd_completed = xSemaphoreCreateCounting(I80_BUFFER_COUNT, 0);
    RG_ASSERT(lcd_mutex && lcd_completed, "Unable to allocate LCD synchronization objects");
    lcd_next_buffer = lcd_pending = 0;
    lcd_left = lcd_right = lcd_top = lcd_bottom = -1;

    const esp_lcd_i80_bus_config_t bus_config = {
        .dc_gpio_num = RG_GPIO_LCD_DC,
        .wr_gpio_num = RG_GPIO_LCD_WR,
        .clk_src = LCD_CLK_SRC_PLL160M,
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
        // One native RGB565 word per strobe, with its high bit on D15.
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
#ifdef RG_GPIO_LCD_TE
    lcd_vblank = xSemaphoreCreateBinary();
    lcd_te_timed_out = false;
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
    // The TE porch lowers the nominal reset scan rate below 60 Hz.
    // FRS 11, DIVA 0, RTNA 17 gives about 65.65 Hz with the TE porch.
    const uint8_t frame_rate[] = {0xB0, 0x11};
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(lcd_io, 0xB1, frame_rate, sizeof(frame_rate)));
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
    vSemaphoreDelete(lcd_completed);
    vSemaphoreDelete(lcd_mutex);
}
