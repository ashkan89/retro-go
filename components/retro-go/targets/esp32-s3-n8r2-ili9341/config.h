// Target definition
#define RG_TARGET_NAME             "ESP32-S3-N8R2-ILI9341"
#define RG_ENABLE_USB_HID_HOST     1
#define RG_ENABLE_USB_XINPUT       1
#define RG_ENABLE_USB_MSC          1

// Keep emulator/game logic on core 0 and IO/audio helper tasks on core 1.
#define RG_TASK_AFFINITY_MAIN      0
#define RG_TASK_AFFINITY_IO        1
#define RG_TASK_AFFINITY_AUDIO     1
#define RG_TASK_AFFINITY_AUDIO_IRQ 0
#define RG_TASK_AFFINITY_SYSTEM    -1

// Storage
#define RG_STORAGE_ROOT             "/sd"
#define RG_STORAGE_SDSPI_HOST       SPI3_HOST
#define RG_STORAGE_SDSPI_SPEED      SDMMC_FREQ_DEFAULT

// Audio
#define RG_AUDIO_USE_INT_DAC        0
#define RG_AUDIO_USE_EXT_DAC        1
#define RG_AUDIO_I2S_DMA_REFILL     1
#define RG_AUDIO_QUEUE_LENGTH       2048
#define RG_AUDIO_I2S_INTR_FLAGS     ESP_INTR_FLAG_LEVEL2
#define RG_AUDIO_USE_HEADPHONE_JACK 1   // Headphone DAC shares the I2S bus with the speaker amp
#define RG_AUDIO_DMA_BUFFER_COUNT   8   // 48 ms reserve at 32 kHz absorbs heavy render spikes
#define RG_AUDIO_DMA_BUFFER_LENGTH  192
#define RG_AUDIO_I2S_INTR_FLAGS     ESP_INTR_FLAG_LEVEL2

// Video
#define RG_SCREEN_DRIVER            0   // 0 = ILI9341/ST7789 compatible SPI command driver
#define RG_SCREEN_HOST              SPI2_HOST
#define RG_SCREEN_SPEED             SPI_MASTER_FREQ_40M
#define RG_SCREEN_BACKLIGHT         1
#define RG_SCREEN_WIDTH             320
#define RG_SCREEN_HEIGHT            240
#define RG_SCREEN_ROTATE            0
#define RG_SCREEN_VISIBLE_AREA      {0, 0, 0, 0}
#define RG_SCREEN_SAFE_AREA         {0, 0, 0, 0}

#define RG_SCREEN_INIT()                                                                                         \
    ILI9341_CMD(0xCF, 0x00, 0xc3, 0x30);                                                                         \
    ILI9341_CMD(0xED, 0x64, 0x03, 0x12, 0x81);                                                                   \
    ILI9341_CMD(0xE8, 0x85, 0x00, 0x78);                                                                         \
    ILI9341_CMD(0xCB, 0x39, 0x2c, 0x00, 0x34, 0x02);                                                             \
    ILI9341_CMD(0xF7, 0x20);                                                                                     \
    ILI9341_CMD(0xEA, 0x00, 0x00);                                                                               \
    ILI9341_CMD(0xC0, 0x1B);                 /* Power control   //VRH[5:0] */                                    \
    ILI9341_CMD(0xC1, 0x12);                 /* Power control   //SAP[2:0];BT[3:0] */                            \
    ILI9341_CMD(0xC5, 0x32, 0x3C);           /* VCM control */                                                   \
    ILI9341_CMD(0xC7, 0x91);                 /* VCM control2 */                                                  \
    ILI9341_CMD(0x36, 0xA8);                 /* Memory Access Control (MY|MV|BGR) */                             \
    ILI9341_CMD(0xB1, 0x00, 0x10);           /* Frame Rate Control (1B=70, 1F=61, 10=119) */                     \
    ILI9341_CMD(0xB6, 0x0A, 0xA2);           /* Display Function Control */                                      \
    ILI9341_CMD(0xF6, 0x01, 0x30);                                                                               \
    ILI9341_CMD(0xF2, 0x00);                 /* 3Gamma Function Disable */                                       \
    ILI9341_CMD(0x26, 0x01);                 /* Gamma curve selected */                                          \
    ILI9341_CMD(0xE0, 0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1, 0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00); \
    ILI9341_CMD(0xE1, 0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1, 0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F);

// Input
#define RG_GAMEPAD_GPIO_MAP {\
    {RG_KEY_A,      .num = GPIO_NUM_45, .pullup = 1, .level = 0},\
    {RG_KEY_B,      .num = GPIO_NUM_47, .pullup = 1, .level = 0},\
    {RG_KEY_SELECT, .num = GPIO_NUM_16, .pullup = 1, .level = 0},\
    {RG_KEY_START,  .num = GPIO_NUM_15, .pullup = 1, .level = 0},\
    {RG_KEY_MENU,   .num = GPIO_NUM_2,  .pullup = 1, .level = 0},\
    {RG_KEY_OPTION, .num = GPIO_NUM_7,  .pullup = 1, .level = 0},\
    {RG_KEY_UP,     .num = GPIO_NUM_17, .pullup = 1, .level = 0},\
    {RG_KEY_DOWN,   .num = GPIO_NUM_3,  .pullup = 1, .level = 0},\
    {RG_KEY_LEFT,   .num = GPIO_NUM_8,  .pullup = 1, .level = 0},\
    {RG_KEY_RIGHT,  .num = GPIO_NUM_18, .pullup = 1, .level = 0},\
}

#define RG_GAMEPAD_VIRT_MAP {\
    {RG_KEY_MENU, .src = RG_KEY_START | RG_KEY_SELECT},\
}

#define RG_RECOVERY_BTN             RG_KEY_MENU

// Status LED
#define RG_GPIO_LED                 GPIO_NUM_48
#define RG_GPIO_LED_WS2812          1
// Uncomment if red and green come out swapped (an RGB-order SK6812/WS2812C instead of GRB):
#define RG_GPIO_LED_WS2812_RGB   1

// Haptic feedback motor driver
#define RG_GPIO_VIBRATOR            GPIO_NUM_38

// Battery: GPIO1 / ADC1_CH0, 100k/100k divider (see BATTERY.md).
// GPIO1 is reserved for voltage sensing; select headphones manually in Audio out.
#define RG_BATTERY_ADC_GPIO         GPIO_NUM_1
#define RG_BATTERY_ADC_CHANNEL      ADC_CHANNEL_0
#include "../esp32-s3-battery.h"

// SPI Display
#define RG_GPIO_LCD_MISO            GPIO_NUM_NC
#define RG_GPIO_LCD_MOSI            GPIO_NUM_13
#define RG_GPIO_LCD_CLK             GPIO_NUM_14
#define RG_GPIO_LCD_CS              GPIO_NUM_10
#define RG_GPIO_LCD_DC              GPIO_NUM_11
#define RG_GPIO_LCD_BCKL            GPIO_NUM_21
#define RG_GPIO_LCD_RST             GPIO_NUM_12

// SPI SD Card
#define RG_GPIO_SDSPI_MISO          GPIO_NUM_39
#define RG_GPIO_SDSPI_MOSI          GPIO_NUM_41
#define RG_GPIO_SDSPI_CLK           GPIO_NUM_40
#define RG_GPIO_SDSPI_CS            GPIO_NUM_42

// External I2S DAC. The bus is shared by two slaves: a MAX98357A driving the speaker and a
// PCM5102A driving the 3.5mm jack. Only one of them is enabled at a time.
#define RG_GPIO_SND_I2S_BCK         GPIO_NUM_5
#define RG_GPIO_SND_I2S_WS          GPIO_NUM_4
#define RG_GPIO_SND_I2S_DATA        GPIO_NUM_6

// Output routing. AMP_ENABLE drives MAX98357A SD_MODE (through 470k, see README), HP_ENABLE
// drives PCM5102A XSMT (or a headphone amp shutdown). Both are active high.
#define RG_GPIO_SND_AMP_ENABLE      GPIO_NUM_9
#define RG_GPIO_SND_HP_ENABLE       GPIO_NUM_46
// No jack-detect GPIO: GPIO1 is the battery ADC. Headphones remain selectable
// manually through Audio out; Auto uses the speaker.

// Updater
#define RG_UPDATER_ENABLE               1
#define RG_UPDATER_APPLICATION          RG_APP_FACTORY
#define RG_UPDATER_DOWNLOAD_LOCATION    RG_STORAGE_ROOT "/retro-go/firmware"
