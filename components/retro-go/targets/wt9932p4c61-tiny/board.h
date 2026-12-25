#pragma once

#define RG_ENABLE_USB_HID_HOST      1
#define RG_ENABLE_USB_XINPUT        1
#define RG_USB_HOST_FULL_SPEED      1   // IDF 5.5 has no transaction translator for HS hubs
#define RG_ENABLE_USB_MSC           1

#define RG_TASK_AFFINITY_MAIN       0
#define RG_TASK_AFFINITY_IO         1
#define RG_TASK_AFFINITY_AUDIO      1
#define RG_TASK_AFFINITY_AUDIO_IRQ  0
#define RG_TASK_AFFINITY_SYSTEM     -1

// J11 uses native slot 0. LDO4 powers the signal pull-ups and P4 I/O bank.
// The socket has a separate 3.3 V supply. The onboard C61 uses slot 1.
#define RG_STORAGE_ROOT             "/sd"
#define RG_STORAGE_SDMMC_HOST       SDMMC_HOST_SLOT_0
#define RG_STORAGE_SDMMC_SPEED      SDMMC_FREQ_HIGHSPEED
#define RG_STORAGE_SDMMC_RETRY_SPEED SDMMC_FREQ_DEFAULT
#define RG_STORAGE_SDMMC_WIDTH      4
#define RG_STORAGE_SDMMC_PULLUPS    1
#define RG_STORAGE_SD_IO_LDO_CHANNEL 4
#define RG_STORAGE_SD_IO_VOLTAGE_MV  3300
#define RG_STORAGE_SD_IO_RESET      1
#define RG_GPIO_SDMMC_CLK           GPIO_NUM_43
#define RG_GPIO_SDMMC_CMD           GPIO_NUM_44
#define RG_GPIO_SDMMC_D0            GPIO_NUM_39
#define RG_GPIO_SDMMC_D1            GPIO_NUM_40
#define RG_GPIO_SDMMC_D2            GPIO_NUM_41
#define RG_GPIO_SDMMC_D3            GPIO_NUM_42

#define RG_GPIO_LED                 GPIO_NUM_51
#define RG_GPIO_LED_WS2812          1

#define RG_AUDIO_USE_INT_DAC        0
#define RG_AUDIO_USE_EXT_DAC        1
#define RG_AUDIO_DMA_BUFFER_COUNT   8
#define RG_AUDIO_DMA_BUFFER_LENGTH  128  // 4 ms at 32 kHz
#define RG_AUDIO_QUEUE_LENGTH       2048
#define RG_AUDIO_VOLUME_RAMP_MS     5
#define RG_AUDIO_I2S_DMA_REFILL     1
#define RG_AUDIO_I2S_INTR_FLAGS     ESP_INTR_FLAG_LEVEL2

#define RG_GPIO_SND_I2S_BCK         GPIO_NUM_20
#define RG_GPIO_SND_I2S_WS          GPIO_NUM_21
#define RG_GPIO_SND_I2S_DATA        GPIO_NUM_22
#define RG_GPIO_SND_AMP_ENABLE      GPIO_NUM_50

#define RG_GPIO_LCD_CS              GPIO_NUM_28
#define RG_GPIO_LCD_DC              GPIO_NUM_31
#define RG_GPIO_LCD_RST             GPIO_NUM_32
#define RG_GPIO_LCD_BCKL            GPIO_NUM_33

#if RG_SCREEN_DRIVER == 2
// The SPI driver sets its IRQ affinity directly. LCD_CAM allocates on the calling core.
#define RG_LCD_INIT_ON_DISPLAY_CORE 1
// 8080 data pins D0 through D15. Use USB HID/XInput for controls.
#define RG_GPIO_LCD_DATA {\
    GPIO_NUM_3,  GPIO_NUM_4,  GPIO_NUM_5,  GPIO_NUM_6, \
    GPIO_NUM_9,  GPIO_NUM_10, GPIO_NUM_11, GPIO_NUM_23, \
    GPIO_NUM_26, GPIO_NUM_27, GPIO_NUM_29, GPIO_NUM_34, \
    GPIO_NUM_45, GPIO_NUM_46, GPIO_NUM_47, GPIO_NUM_49, \
}
#define RG_GPIO_LCD_WR              GPIO_NUM_30
#define RG_GPIO_LCD_TE              GPIO_NUM_48
#else
#define RG_GPIO_LCD_MISO            GPIO_NUM_NC
#define RG_GPIO_LCD_MOSI            GPIO_NUM_29
#define RG_GPIO_LCD_CLK             GPIO_NUM_30

#define RG_GAMEPAD_GPIO_MAP {\
    {RG_KEY_A,      .num = GPIO_NUM_9,  .pullup = 1, .level = 0}, \
    {RG_KEY_B,      .num = GPIO_NUM_3,  .pullup = 1, .level = 0}, \
    {RG_KEY_SELECT, .num = GPIO_NUM_4,  .pullup = 1, .level = 0}, \
    {RG_KEY_START,  .num = GPIO_NUM_5,  .pullup = 1, .level = 0}, \
    {RG_KEY_MENU,   .num = GPIO_NUM_6,  .pullup = 1, .level = 0}, \
    {RG_KEY_OPTION, .num = GPIO_NUM_11, .pullup = 1, .level = 0}, \
    {RG_KEY_UP,     .num = GPIO_NUM_10, .pullup = 1, .level = 0}, \
    {RG_KEY_DOWN,   .num = GPIO_NUM_23, .pullup = 1, .level = 0}, \
    {RG_KEY_LEFT,   .num = GPIO_NUM_26, .pullup = 1, .level = 0}, \
    {RG_KEY_RIGHT,  .num = GPIO_NUM_27, .pullup = 1, .level = 0}, \
}

#define RG_AUDIO_USE_HEADPHONE_JACK 1
#define RG_GPIO_SND_HP_ENABLE       GPIO_NUM_46
#define RG_GPIO_VIBRATOR            GPIO_NUM_34

// Optional 100k/100k battery divider on P4 ADC2 channel 0.
#define RG_BATTERY_DRIVER           1
#define RG_BATTERY_ADC_GPIO         GPIO_NUM_49
#define RG_BATTERY_ADC_UNIT         ADC_UNIT_2
#define RG_BATTERY_ADC_CHANNEL      ADC_CHANNEL_0
#define RG_BATTERY_DIVIDER_RATIO    2.f
#define RG_BATTERY_CALC_VOLTAGE(mv) ((mv) * RG_BATTERY_DIVIDER_RATIO * 0.001f)
#define RG_BATTERY_CALC_PERCENT(mv) (((mv) * RG_BATTERY_DIVIDER_RATIO - 3300.f) * (100.f / 900.f))
#define RG_BATTERY_IS_PRESENT(mv)   ((mv) >= 1000)
#endif

#define RG_GAMEPAD_VIRT_MAP {\
    {RG_KEY_MENU, .src = RG_KEY_START | RG_KEY_SELECT}, \
}
#define RG_RECOVERY_BTN             RG_KEY_MENU

#define RG_UPDATER_ENABLE           1
#define RG_UPDATER_APPLICATION      RG_APP_FACTORY
#define RG_UPDATER_DOWNLOAD_LOCATION RG_STORAGE_ROOT "/retro-go/firmware"
