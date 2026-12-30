# Wireless-Tag WT9932P4C61-TINY

These targets use the ESP32-P4 host on the WT9932P4C61-TINY with 16 MB flash,
32 MB HEX PSRAM and an onboard ESP32-C61 radio. Build the P4 firmware with
ESP-IDF **5.5.5**. The targets select Espressif's v3.x hardware profile with
minimum revision **v3.1**, matching Wireless-Tag's example and covering the
retail **v3.2** board. The P4 profile selects 400 MHz CPU and 250 MHz HEX PSRAM.
Espressif changed the memory layout and several peripheral registers for v3.x,
so a separate firmware image is required for pre-v3 silicon.
[Espressif revision guide](https://documentation.espressif.com/esp32-p4-chip-revision-v3.x_user_guide_en.pdf) ·
[Wireless-Tag product page](https://shop.wireless-tag.com/products/wt9932p4c61-tiny-esp32-p4-c61-dev-board)

[Silicon revision comparison and rendering performance](PERFORMANCE.md)

| Target | External LCD | Visible pixels |
| --- | --- | --- |
| `esp32-p4x-n16r32-ili9341` | SPI ILI9341 | 320 × 240 |
| `esp32-p4x-n16r32-st7789` | SPI ST7789 | 320 × 240 |
| `esp32-p4x-n16r32-st7789v2` | SPI ST7789V2, 1.69 in | 280 × 240 |
| `esp32-p4x-n16r32-st7796` | SPI ST7796 | 480 × 320 |
| `esp32-p4x-n16r32-ili9488` | 16-bit 8080 ILI9488 | 480 × 320 |
| `esp32-p4x-n16r32-st7796s` | 16-bit 8080 ST7796S | 480 × 320 |

## Onboard connections

| Peripheral | Signals on the P4 |
| --- | --- |
| J11 microSD, four-bit SDMMC slot 0 at up to 40 MHz | CLK 43, CMD 44, D0 39, D1 40, D2 41, D3 42 |
| Onboard C61, four-bit SDIO slot 1 at 20 MHz | CLK 18, CMD 19, D0 14, D1 15, D2 16, D3 17, C61 EN/reset 13 |
| WS2812 status LED | GPIO51 |
| FUSB, J9 | USB Serial/JTAG for P4 flashing and logging, GPIO24/25 |
| HUSB, J10 | High-speed USB OTG data for USB controllers or SD card mass storage |
| P4 BOOT and UART0 | BOOT 35, TX 37, RX 38 |
| MIPI CSI/DSI | Dedicated lanes, I²C 7/8 and camera control 0/1 |

The card wiring matches the P4's native slot 0 pinout. Retro-Go uses the
slot-scoped SDMMC driver in ESP-IDF 5.5.5 so the card and Hosted SDIO can share
the controller. J11's VDD has a fixed 3.3 V supply. At startup Retro-Go resets
and enables LDO4 at 3.3 V for the P4 I/O bank and the card's signal pull-ups.
It requests 40 MHz high-speed mode and can retry at 20 MHz. Multi-block card
writes send an explicit CMD12 while holding both slots idle, following the
Wireless-Tag SDMMC workaround.
[Wireless-Tag schematic](https://res.8ms.xyz/wiki_assets/WT9932P4C61-TINY/WT9932P4C61-TINY_SCH_V1.0.pdf) ·
[Wireless-Tag SDMMC example](https://github.com/Wireless-TAG-Maker/WT_BSP/blob/main/examples/peripherals/sdmmc/README.md) ·
[Wireless-Tag SDMMC benchmark](https://github.com/Wireless-TAG-Maker/WT_BSP/blob/main/examples/benchmark/sdmmc/README.md) ·
[Espressif dual-slot example](https://components.espressif.com/components/espressif/esp_hosted/versions/2.13.1/examples/host_sdcard_with_hosted)

For USB controllers, the V1.0 schematic shows fixed sink resistors on J10's
CC pins and VBUS wired as a power input. Host mode therefore requires a
powered setup that supplies the peripheral's VBUS externally and routes USB
data and ground to J10. [Wireless-Tag schematic](https://res.8ms.xyz/wiki_assets/WT9932P4C61-TINY/WT9932P4C61-TINY_SCH_V1.0.pdf)

## External wiring

Numbers below refer to **P4 GPIOs** on J3 and J4. The C61 pins on J3 belong to
the radio. Connect peripheral grounds to board ground. This firmware drives the
external SPI or 8080 panel listed above. [Wireless-Tag header pinout](https://wiki.wireless-tag.com/docs/zh/WT9932P4C61-TINY/board_features.html)

| Signal | P4 GPIO |
| --- | --- |
| LCD CS, D/C, RESET, backlight control | 28, 31, 32, 33 |
| SPI LCD MOSI, SCK | 29, 30 |
| Parallel LCD WR, TE | 30, 48 |
| Parallel LCD D0–D7 | 3, 4, 5, 6, 9, 10, 11, 23 |
| Parallel LCD D8–D15 | 26, 27, 29, 34, 45, 46, 47, 49 |
| I²S BCLK, LRCLK, DATA, speaker amp enable | 20, 21, 22, 50 |

The parallel LCD's RD stays high. USB HID/XInput provides controls for the two
8080 targets. This pinout allocates the remaining GPIOs to the 16-bit bus,
TE and speaker audio.

The SPI targets also support active-low GPIO buttons and the optional
headphone DAC mute, haptic driver and battery divider.

| SPI target inputs and accessories | P4 GPIO |
| --- | --- |
| A, B, Select, Start, Menu, Option | 9, 3, 4, 5, 6, 11 |
| Up, Down, Left, Right | 10, 23, 26, 27 |
| Headphone DAC enable, haptic driver | 46, 34 |
| Battery sense through a 100 kΩ/100 kΩ divider | 49 |

## Build and flash

Use the P4 FUSB serial port in place of `COM3` and select the target for the
wired LCD. Use the esptool installed by ESP-IDF 5.5.5, which includes the
revision v3.2 flash power-up fix.
[Espressif v3.2 compatibility advisory](https://documentation.espressif.com/AR2026-004_Compatibility_Advisory_for_ESP32-P4_Chip_Revision_v3.2_EN.pdf)

```powershell
python rg_tool.py --target esp32-p4x-n16r32-st7796 --release-build build-img
python rg_tool.py --target esp32-p4x-n16r32-st7796 --release-build --port COM3 install
```

### C61 radio firmware

For BLE gamepads, use the [Bluetooth profile](../../../../docs/BLUETOOTH.md)
with the same bridge procedure below. The Wi-Fi-only profile disables HCI.

The P4 image includes the ESP-Hosted host only. Wi-Fi needs the C61 to be
running compatible ESP-Hosted firmware in four-bit SDIO mode. The C61's SDIO
pins are CLK 26, CMD 25 and D0–D3 27, 28, 22 and 23. If boot reports a 2.12.x
co-processor or a missing transport size, update the radio to ESP-Hosted
2.13.1. Wireless-Tag's procedure uses FUSB to load a P4 bridge,
then HUSB to access the C61 serial port. Program the C61 before installing
Retro-Go on the P4 because the bridge temporarily replaces the P4 firmware.
[Wireless-Tag C61 flashing procedure](https://github.com/Wireless-TAG-Maker/WT_BSP/tree/main/examples/wifi/esp-hosted/wt9932p4c61-tiny#esp32-c61-slave-firmware)

With the bridge running, the repository's companion builder can flash the
matching ESP-Hosted 2.13.1 firmware. In an ESP-IDF **6.0.2** PowerShell
environment, replace `COM9` with the bridge's HUSB serial port.

```powershell
./tools/wifi-companion/build.ps1 -Chip esp32c61 -Port COM9 -Flash
```

Reconnect FUSB and use the ESP-IDF 5.5.5 environment for the P4 install.
