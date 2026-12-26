#pragma once

// Video: ST7796S, 8080 16-bit parallel, RGB565
#define RG_SCREEN_DRIVER            2
#define RG_LCD_INIT_ON_DISPLAY_CORE 1
#define RG_LCD_I80_ST7796S          1
#define RG_SCREEN_SPEED             13333333  // PLL160M / 2 / 6, 75 ns WR period (66 ns minimum)
#define RG_SCREEN_BUFFER_LINES      24
#define RG_DISPLAY_ASYNC_FRAMES     1
#define RG_DISPLAY_PPA_VIEWPORT     1
#define RG_SCREEN_BACKLIGHT         1
#define RG_SCREEN_WIDTH             480
#define RG_SCREEN_HEIGHT            320
#define RG_SCREEN_ROTATE            0
