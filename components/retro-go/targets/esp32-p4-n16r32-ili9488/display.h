#pragma once

// Video: ILI9488, 8080 16-bit parallel, RGB565
#define RG_SCREEN_DRIVER            2
#define RG_LCD_INIT_ON_DISPLAY_CORE 1
#define RG_SCREEN_SPEED             20000000  // 50 ns WR period from the 80 MHz LCD clock
#define RG_SCREEN_BUFFER_LINES      24
#define RG_DISPLAY_ASYNC_FRAMES     1
#define RG_DISPLAY_PPA_VIEWPORT     1
#define RG_SCREEN_BACKLIGHT         1
#define RG_SCREEN_WIDTH             480
#define RG_SCREEN_HEIGHT            320
#define RG_SCREEN_ROTATE            0
