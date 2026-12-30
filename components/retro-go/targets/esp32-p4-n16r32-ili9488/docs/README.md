# WT9932P4-TINY with a 16-bit ILI9488

This target uses the original **WT9932P4-TINY N16R32** (ESP32-P4 revision 1.x,
16 MB flash, 32 MB HEX PSRAM) at 400 MHz with the repository's ESP-IDF 5.5.5
clock patch. The Retro-Go component selects the patch at build time. The display is the
3.5-inch, 40-pin LCD-01-181, driven at 480×320 in landscape. The write-only
8080 bus transfers one RGB565 pixel per write strobe. [The Cafe Robot product page](https://thecaferobot.com/store/3-5-inch-parallel-spi-plug-in-tft-lcd-with-ili9488-driver-and-capacitive-touch) ·
[LCD-01-181 specifications](https://electropeak.com/3-5-inch-parallel-spi-plug-in-tft-lcd-with-ili9488-driver-and-capacitive-touch)

## Wiring

Use a 0.5 mm pitch FPC breakout. Match the signals below to the pinout of
your exact LCD flex before applying power. The table is a GPIO map by LCD
signal name. FPC contact numbering and orientation depend on the panel and
breakout. [WT9932P4-TINY header pinout](https://wiki.wireless-tag.com/docs/en/WT9932P4-TINY/board_features.html)

| LCD signal | ESP32-P4 GPIO or connection |
|---|---|
| DB0 | 2 |
| DB1 | 3 |
| DB2 | 4 |
| DB3 | 5 |
| DB4 | 6 |
| DB5 | 9 |
| DB6 | 10 |
| DB7 | 11 |
| DB8 | 12 |
| DB9 | 13 |
| DB10 | 14 |
| DB11 | 15 |
| DB12 | 23 |
| DB13 | 26 |
| DB14 | 27 |
| DB15 | 29 |
| CSX | 28 |
| WRX | 30 |
| D/CX or RS | 31 |
| RESX | 32 |
| RDX | LCD I/O supply (high) |
| FMark / TE (LCD FPC pin 8) | GPIO48 (right header pin 18, labeled IO48) |
| IM2 / IM1 / IM0 | GND / LCD I/O supply / GND |
| Backlight driver PWM input | 33, active high |
| LCD power and logic | 3.3 V and common ground, per panel pinout |

Fit the interface straps before resetting the panel. The ILI9488 samples
commands and parameters on DB0–DB7 and pixel data on DB0–DB15 in this mode.
Use a backlight driver sized for the module's LEDs. GPIO33 supplies the PWM
control signal. [ILI9488 datasheet](https://files.waveshare.com/upload/2/2d/ILI9488_Data_Sheet.pdf)

Disconnect any physical button wiring on the reused pins. Plug a supported
USB HID or Xbox/XInput controller into **HUSB** in host mode with 5 V VBUS
available to the controller. Start + Select opens the Retro-Go menu. The
capacitive touch signals are unused by this firmware.

The onboard microSD slot, audio and battery monitor follow the existing P4 wiring.
Connect the vibration motor driver's active-high input to GPIO18 (left header pin 3).
Haptics are enabled by default with a 50 ms input pulse and can be adjusted or tested
in **Options → Haptic feedback**. [Board peripherals](../../esp32-p4-n16r32-st7796/docs/BOARD.md#external-peripherals)

Choose the build target for your companion. Both use the same P4 display and SDIO pins.
The [ESP32-C6 SuperMini](WIFI.md) provides Wi-Fi. The [ESP32-WROOM-32D](../../../../../docs/BLUETOOTH.md#esp32-wroom-32d)
supports Wi-Fi and Bluetooth gamepads with the Bluepad32 companion firmware.

## Transfer speed and tearing

The firmware uses a 20 MHz WR clock. One 480×320 RGB565 image takes 7.68 ms
on the wire, plus address-window, rendering and DMA overhead. ILITEK specifies
a 40 ns minimum for the DBI Type B write cycle. The 80 MHz LCD peripheral clock
divided by four gives a 50 ns period. The next faster integer division gives
37.5 ns. With **Smooth** filtering, the P4 pixel accelerator scales and writes
the game image directly in the panel's native scan order. The renderer compares
source pixels to skip repeated frames. DMA sends a full screen in one transfer
while the display task can prepare the next frame in a second buffer. [ILI9488
datasheet, §17.4.1](https://device.report/m/d9d7ecd61ed69c845bc34c4a8c4acb2bd75b099fb0ff49efdecfa827b4e33469#page=329)
· [ESP-IDF i80 driver](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_lcd/i80/esp_lcd_panel_io_i80.c)

With power off, wire the LCD flex's FMark output on pin 8 to IO48 on
right header pin 18. Use 3.3 V LCD logic and a shared ground. Right header
pin 27 is GND. This target's 4-bit SD bus leaves GPIO48 free, and the
firmware sets its I/O bank (LDO4) to 3.3 V. The driver requests one pulse
per vertical blank and sets FRMCTR1 to `B0 11`, which gives a nominal scan
rate of about 65.65 Hz with the TE porch. The display prepares the pixels and
address window before waiting for TE. If the pulse times out, updates continue
asynchronously until an edge returns. [ILI9488 datasheet, §§5.3.2
and 7](https://files.waveshare.com/upload/2/2d/ILI9488_Data_Sheet.pdf#page=221)

In landscape, the hardware scans along logical columns. Writing in native
scan order from the start of vertical blank lets the transfer stay ahead of
scanout. Check WRX and TE together on the actual panel to confirm timing and
whether the bottom-right tearing is gone. [Espressif guide to LCD
tearing](https://docs.espressif.com/projects/esp-iot-solution/en/latest/display/lcd/lcd_screen_tearing.html)

## Build

```sh
python rg_tool.py --target esp32-p4-n16r32-ili9488 build-img
```

For the ESP32-WROOM-32D, use a separate build directory with its 1 MHz SDIO profile.

```sh
python rg_tool.py --target esp32-p4-n16r32-ili9488-32d --perf-profile performance build-img
```
