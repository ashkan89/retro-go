#pragma once

// Video
#define RG_SCREEN_DRIVER            0   // 0 = ILI9341/ST7789 compatible SPI command driver
#define RG_SCREEN_HOST              SPI2_HOST
#define RG_SCREEN_SPEED             SPI_MASTER_FREQ_80M
#define RG_SCREEN_BUFFER_LINES      16
#define RG_DISPLAY_ASYNC_FRAMES     1
#define RG_SCREEN_PREFER_NATIVE_SCALING 1  // Full-screen RGB565 takes 30.72 ms at 80 MHz
#define RG_DISPLAY_PPA_VIEWPORT     1   // Match Smooth/Fit and Full to hardware scale precision
#define RG_SCREEN_BACKLIGHT         1
#define RG_SCREEN_WIDTH             480
#define RG_SCREEN_HEIGHT            320
#define RG_SCREEN_ROTATE            0
#define RG_SCREEN_VISIBLE_AREA      {0, 0, 0, 0}
#define RG_SCREEN_SAFE_AREA         {0, 0, 0, 0}

#define ST7796_MADCTL_MY            0x80
#define ST7796_MADCTL_MX            0x40
#define ST7796_MADCTL_MV            0x20
#define ST7796_MADCTL_BGR           0x08

#define RG_SCREEN_INIT()                                                                                         \
    ILI9341_CMD(0xF0, 0xC3);                 /* Command Set Control */                                           \
    ILI9341_CMD(0xF0, 0x96);                                                                                     \
    ILI9341_CMD(0x36, ST7796_MADCTL_MY | ST7796_MADCTL_MX | ST7796_MADCTL_MV | ST7796_MADCTL_BGR); /* 180 deg */ \
    ILI9341_CMD(0xB4, 0x01);                 /* Display inversion control */                                     \
    ILI9341_CMD(0xB6, 0x80, 0x02, 0x3B);     /* Display function control */                                      \
    ILI9341_CMD(0xE8, 0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33);                                           \
    ILI9341_CMD(0xC1, 0x06);                 /* Power control 2 */                                               \
    ILI9341_CMD(0xC2, 0xA7);                 /* Power control 3 */                                               \
    ILI9341_CMD(0xC5, 0x18);                 /* VCOM control */                                                  \
    ILI9341_CMD(0xE0, 0xF0, 0x09, 0x0B, 0x06, 0x04, 0x15, 0x2F, 0x54, 0x42, 0x3C, 0x17, 0x14, 0x18, 0x1B);       \
    ILI9341_CMD(0xE1, 0xE0, 0x09, 0x0B, 0x06, 0x04, 0x03, 0x2B, 0x43, 0x42, 0x3B, 0x16, 0x14, 0x17, 0x1B);       \
    ILI9341_CMD(0xF0, 0x3C);                                                                                     \
    ILI9341_CMD(0xF0, 0x69);
