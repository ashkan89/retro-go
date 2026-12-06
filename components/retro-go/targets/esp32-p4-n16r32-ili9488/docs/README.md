# WT9932P4-TINY with a 16-bit ILI9488

This target uses the original **WT9932P4-TINY N16R32** (ESP32-P4 revision 1.x,
16 MB flash, 32 MB HEX PSRAM) at 400 MHz with the repository's ESP-IDF 5.5.5
clock patch. The release workflow applies the patch. The display is the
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

The onboard microSD slot, audio, battery monitor and optional ESP-Hosted
Wi-Fi companion follow the existing P4 wiring. [Board peripherals](../../esp32-p4-n16r32-st7796/docs/BOARD.md#external-peripherals) ·
[Wi-Fi wiring](../../esp32-p4-n16r32-st7796/docs/WIFI.md)

## Build

```sh
python rg_tool.py --target esp32-p4-n16r32-ili9488 build-img
```
