#pragma once

// Video
#define RG_SCREEN_DRIVER            0   // 0 = ILI9341/ST7789 compatible SPI command driver
#define RG_SCREEN_HOST              SPI2_HOST
#define RG_SCREEN_SPEED             SPI_MASTER_FREQ_80M
#define RG_SCREEN_BUFFER_LINES      16
#define RG_DISPLAY_ASYNC_FRAMES     1
#define RG_DISPLAY_PPA_VIEWPORT     1   // Match Smooth/Fit and Full to hardware scale precision
#define RG_SCREEN_BACKLIGHT         1
// The ST7789V2 controller RAM is 320x240 in landscape. The 1.69-inch glass
// exposes 280x240 pixels, centered with a 20-pixel leading column offset.
#define RG_SCREEN_WIDTH             300
#define RG_SCREEN_HEIGHT            240
#define RG_SCREEN_ROTATE            0
#define RG_SCREEN_VISIBLE_AREA      {20, 0, 0, 0}
#define RG_SCREEN_SAFE_AREA         {20, 0, 0, 0}

#define ST7789_MADCTL_MV            0x20
#define ST7789_MADCTL_MY            0x80

#define RG_SCREEN_INIT()                                                                                         \
    ILI9341_CMD(0x36, ST7789_MADCTL_MY | ST7789_MADCTL_MV); /* Landscape RGB, rotated 180 degrees */            \
    ILI9341_CMD(0xB2, 0x0C, 0x0C, 0x00, 0x33, 0x33);       /* Porch control */                                  \
    ILI9341_CMD(0xB7, 0x35);                               /* Gate control */                                    \
    ILI9341_CMD(0xBB, 0x19);                               /* VCOM setting */                                    \
    ILI9341_CMD(0xC0, 0x2C);                               /* LCM control */                                     \
    ILI9341_CMD(0xC2, 0x01);                               /* VDV and VRH command enable */                      \
    ILI9341_CMD(0xC3, 0x12);                               /* VRH set */                                         \
    ILI9341_CMD(0xC4, 0x20);                               /* VDV set */                                         \
    ILI9341_CMD(0xC6, 0x0F);                               /* Frame rate control */                              \
    ILI9341_CMD(0xD0, 0xA4, 0xA1);                         /* Power control */                                   \
    ILI9341_CMD(0xE0, 0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F, 0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23);       \
    ILI9341_CMD(0xE1, 0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F, 0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23);       \
    ILI9341_CMD(0x21);                                     /* Display inversion on */
