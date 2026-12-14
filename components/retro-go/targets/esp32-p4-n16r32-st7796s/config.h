// Target definition
#define RG_TARGET_NAME             "ESP32-P4-N16R32-ST7796S"
#define RG_ENABLE_USB_HID_HOST     1
#define RG_ENABLE_USB_XINPUT       1
#define RG_USB_HOST_FULL_SPEED     1   // HUSB: FS/LS devices behind USB hubs (IDF 5.5 has no TT)
#define RG_ENABLE_USB_MSC          1

// Wireless-Tag WT9932P4-TINY with an external ST7796S: see docs/README.md.
// Wi-Fi uses an ESP32-C6 SuperMini over ESP-Hosted SDIO. See ../esp32-p4-n16r32-ili9488/docs/WIFI.md.

// Keep emulator/game logic on core 0 and IO/audio helper tasks on core 1.
#define RG_TASK_AFFINITY_MAIN      0
#define RG_TASK_AFFINITY_IO        1
#define RG_TASK_AFFINITY_AUDIO     1
#define RG_TASK_AFFINITY_SYSTEM    -1

// Storage
#define RG_STORAGE_ROOT             "/sd"
#define RG_STORAGE_SDMMC_HOST       SDMMC_HOST_SLOT_0
#define RG_STORAGE_SDMMC_SPEED      SDMMC_FREQ_HIGHSPEED // 40 MHz, negotiated down for slower cards
#define RG_STORAGE_SDMMC_WIDTH      4
// The onboard J5 TF socket and its I/O bank are powered by LDO4 at 3.3 V.
#define RG_STORAGE_SD_IO_LDO_CHANNEL 4
#define RG_STORAGE_SD_IO_VOLTAGE_MV 3300

// Audio
#define RG_AUDIO_USE_INT_DAC        0
#define RG_AUDIO_USE_EXT_DAC        1
#define RG_AUDIO_USE_HEADPHONE_JACK 1
#define RG_AUDIO_DMA_BUFFER_COUNT   8   // 48 ms reserve at 32 kHz absorbs heavy render spikes
#define RG_AUDIO_DMA_BUFFER_LENGTH  192
#define RG_AUDIO_I2S_INTR_FLAGS     ESP_INTR_FLAG_LEVEL2
#define RG_AUDIO_VOLUME_RAMP_MS     5
#define RG_AUDIO_TIMING_DIAGNOSTICS 0

// Video: ST7796S, 8080 16-bit parallel, RGB565
#define RG_SCREEN_DRIVER            2
#define RG_LCD_I80_ST7796S          1
#define RG_SCREEN_SPEED             13333333  // PLL160M / 2 / 6, 75 ns WR period (66 ns minimum)
#define RG_SCREEN_BUFFER_LINES      24
#define RG_DISPLAY_ASYNC_FRAMES     1
#define RG_DISPLAY_PPA_VIEWPORT     1
#define RG_SCREEN_BACKLIGHT         1
#define RG_SCREEN_WIDTH             480
#define RG_SCREEN_HEIGHT            320
#define RG_SCREEN_ROTATE            0

// Input: USB HID/XInput only. The parallel bus uses the former button pins.
#define RG_GAMEPAD_VIRT_MAP {\
    {RG_KEY_MENU, .src = RG_KEY_START | RG_KEY_SELECT},\
}
#define RG_RECOVERY_BTN             RG_KEY_MENU

// Optional external accessories carried over from the S3 build.
#define RG_GPIO_LED                 GPIO_NUM_51
#define RG_GPIO_LED_WS2812          1
// Active-high input to the external vibration motor driver.
#define RG_GPIO_VIBRATOR            GPIO_NUM_18
#define RG_HAPTIC_INPUT_FEEDBACK_MS  50

// Same 100k/100k 1S battery divider; P4 ADC1 channel 0 is GPIO16.
#define RG_BATTERY_DRIVER          1
#define RG_BATTERY_ADC_GPIO        GPIO_NUM_16
#define RG_BATTERY_ADC_UNIT        ADC_UNIT_1
#define RG_BATTERY_ADC_CHANNEL     ADC_CHANNEL_0
#define RG_BATTERY_DIVIDER_RATIO   2.f
#define RG_BATTERY_CALC_VOLTAGE(mv) ((mv) * RG_BATTERY_DIVIDER_RATIO * 0.001f)
#define RG_BATTERY_CALC_PERCENT(mv) (((mv) * RG_BATTERY_DIVIDER_RATIO - 3300.f) * (100.f / 900.f))
#define RG_BATTERY_IS_PRESENT(mv)   ((mv) >= 1000)

// 8080 display (D0 through D15 in order). RD stays high on the panel.
#define RG_GPIO_LCD_DATA {\
    GPIO_NUM_2,  GPIO_NUM_3,  GPIO_NUM_4,  GPIO_NUM_5,\
    GPIO_NUM_6,  GPIO_NUM_9,  GPIO_NUM_10, GPIO_NUM_11,\
    GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_14, GPIO_NUM_15,\
    GPIO_NUM_23, GPIO_NUM_26, GPIO_NUM_27, GPIO_NUM_29,\
}
#define RG_GPIO_LCD_CS              GPIO_NUM_28
#define RG_GPIO_LCD_WR              GPIO_NUM_30
#define RG_GPIO_LCD_DC              GPIO_NUM_31
#define RG_GPIO_LCD_RST             GPIO_NUM_32
#define RG_GPIO_LCD_BCKL            GPIO_NUM_33
#define RG_GPIO_LCD_TE              GPIO_NUM_48  // LCD FPC pin 8 (FMark), right header pin 18

// Onboard J5 TF socket: slot 0's native IOMUX pins, no external SD wiring.
#define RG_GPIO_SDMMC_CLK          GPIO_NUM_43
#define RG_GPIO_SDMMC_CMD          GPIO_NUM_44
#define RG_GPIO_SDMMC_D0           GPIO_NUM_39
#define RG_GPIO_SDMMC_D1           GPIO_NUM_40
#define RG_GPIO_SDMMC_D2           GPIO_NUM_41
#define RG_GPIO_SDMMC_D3           GPIO_NUM_42

// Shared I2S bus for the MAX98357A speaker amp and PCM5102A headphone DAC.
#define RG_GPIO_SND_I2S_BCK         GPIO_NUM_20
#define RG_GPIO_SND_I2S_WS          GPIO_NUM_21
#define RG_GPIO_SND_I2S_DATA        GPIO_NUM_22

// MAX98357A SD_MODE and PCM5102A XSMT; same routing circuit as S3.
#define RG_GPIO_SND_AMP_ENABLE      GPIO_NUM_17
#define RG_GPIO_SND_HP_ENABLE       GPIO_NUM_19

// Updater
#define RG_UPDATER_ENABLE               1
#define RG_UPDATER_APPLICATION          RG_APP_FACTORY
#define RG_UPDATER_DOWNLOAD_LOCATION    RG_STORAGE_ROOT "/retro-go/firmware"
