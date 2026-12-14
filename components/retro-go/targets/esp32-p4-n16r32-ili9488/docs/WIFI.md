# ESP32-C6 SuperMini Wi-Fi for the parallel P4 targets

The `esp32-p4-n16r32-ili9488` and `esp32-p4-n16r32-st7796s` targets use ESP-Hosted
2.13.1 over 1-bit SDIO at 10 MHz. The C6 uses the fixed SDIO slave pins shown
below. GPIO21 is on an inner pad on common SuperMini layouts. [ESP-IDF C6 SDIO pinout](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32c6/api-reference/peripherals/sdio_slave.html)
· [SuperMini pinout](https://deepbluembedded.com/esp32-c6-super-mini-pinout-datasheet-schematic/)

| Signal | WT9932P4-TINY | ESP32-C6 SuperMini |
|---|---|---|
| CLK | GPIO49 | GPIO19 |
| CMD | GPIO50 | GPIO18 |
| DAT0 | GPIO52 | GPIO20 |
| DAT1 interrupt | GPIO53 | GPIO21 |
| Companion software reset | GPIO54 | GPIO3 |
| Ground | GND | GND |

Use short 3.3 V signal wiring. Fit 10 kΩ pull-ups to 3.3 V on CMD, DAT0 and
DAT1, and on C6 GPIO22/DAT2 and GPIO23/DAT3. In 1-bit mode DAT2 and DAT3 connect
only to their pull-ups on the C6 side. The P4's onboard microSD stays on slot 0.
For initial testing, power each board through its USB port and connect grounds.
[Espressif SDIO pull-up requirements](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32c6/api-reference/peripherals/sdio_slave.html)

Flash the companion from an ESP-IDF 5.5.5 PowerShell, using its USB serial port.

```powershell
./tools/wifi-companion/build.ps1 -Chip esp32c6 -Flash -Port COM9
```

After booting both boards, open **Wi-Fi options** in the launcher, enter a
2.4 GHz station profile and enable Wi-Fi. A successful connection shows a
DHCP address. The same companion firmware works with either parallel display.
[ESP-Hosted v2.13.1](https://github.com/espressif/esp-hosted-mcu/tree/v2.13.1)
