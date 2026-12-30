# WT9932P4-TINY with a 16-bit ST7796S

`esp32-p4-n16r32-st7796s` drives the 320×480 Sitronix panel in 480×320 landscape.
It uses the [ILI9488 target's LCD ribbon and GPIO map](../../esp32-p4-n16r32-ili9488/docs/README.md#wiring),
including FMark/TE on GPIO48. Fit the ST7796S interface straps `IM[2:0] = 010`
for 16-bit 8080 operation. The driver selects RGB565 for one pixel per WRX
strobe on D15–D0. [Sitronix ST7796S datasheet, §§7.4.1 and 8.2.3](https://files.waveshare.com/wiki/common/ST7796S_Datasheet.pdf#page=63)

Input uses USB HID/XInput. Start + Select opens the menu. For haptics, connect
the vibration motor driver's active-high input to P4 GPIO18 (left header pin 3).
The default input pulse is 50 ms. **Options → Haptic feedback** has enable,
strength and test controls. [Board peripherals](../../esp32-p4-n16r32-st7796/docs/BOARD.md#external-peripherals)

Wi-Fi and Bluetooth gamepads use the ESP32-WROOM-32D on the second SDMMC slot. [Companion wiring and firmware](../../esp32-p4-n16r32-ili9488/docs/WIFI.md)

## Transfer speed and tearing

The ST7796S specifies a minimum 66 ns WRX cycle. With the 80 MHz ESP-IDF i80
base clock, divide-by-six gives 13.33 MHz and a 75 ns cycle. The next divider
would give 16 MHz and a 62.5 ns cycle. A 480×320 transfer takes approximately
11.52 ms on the wire. [Sitronix timing table](https://files.waveshare.com/wiki/common/ST7796S_Datasheet.pdf#page=51)

The driver prepares changed frames in native scan order before the vertical
blank pulse. With **Smooth** filtering, the P4 pixel accelerator scales and
rotates the game image directly into the DMA buffer. A second PSRAM buffer
lets rendering overlap the current transfer. The firmware continues updating
if the TE wire is absent.
Check TE and WRX on the actual panel to confirm refresh and tear performance.
[Sitronix tearing-effect guidance, §10.8](https://files.waveshare.com/wiki/common/ST7796S_Datasheet.pdf#page=251)

## Build

```powershell
python rg_tool.py --target esp32-p4-n16r32-st7796s --release-build build-img
```
