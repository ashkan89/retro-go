# Selecting a 400 MHz image

Use the chip revision printed by esptool and the panel wiring to select the
target. Both families use the ESP-IDF 5.5.5 `esp32p4` target. Each family
has its own register layout, peripheral initialization and bootloader.
The two ILI9488 builds use the same panel settings.

| Board | Target for 16-bit ILI9488 | Accepted revision | CPU | HEX PSRAM |
| --- | --- | --- | ---: | ---: |
| WT9932P4-TINY N16R32 | `esp32-p4-n16r32-ili9488` | 1.0–1.99 | 400 MHz experimental | 200 MHz |
| WT9932P4C61-TINY N16R32X | `esp32-p4x-n16r32-ili9488` | 3.1–3.99 | 400 MHz stock | 250 MHz |

The release builds set a minimum and maximum silicon revision. The application
also verifies the reported revision and CPU clock before starting the services.
The version range is a binary compatibility check. For rev 1.x, qualify the
individual board at 400 MHz before running games. The rev 1.3 datasheet specifies
360 MHz. The repository's 400 MHz setting is an experimental overclock.
[Rev 1.3 datasheet](https://documentation.espressif.com/esp32-p4-chip-revision-v1.3_datasheet_en.pdf)
[IDF 5.5.5 CPU configuration](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_system/port/soc/esp32p4/Kconfig.cpu)

The pre-v3 build sets `CONFIG_ESP_FORCE_400MHZ_ON_REV_LESS_V3` and substitutes
[rtc_clk.c](../../esp-idf-patch/v5.5.5/rtc_clk.c) through the
[component build](../../components/retro-go/CMakeLists.txt). This addresses the
stock pre-v3 clock driver's rejection of the 400 MHz selection during
`esp_clk_init`. The P4X build selects the unmodified rev 3.x driver. The
[firmware verifier](../../tools/performance/firmware.py) checks the source
choice in Ninja, the final sdkconfigs and the exact binary in each partition.

Use the [original P4 wiring](../../components/retro-go/targets/esp32-p4-n16r32-ili9488/docs/README.md)
or the [P4X wiring](../../components/retro-go/targets/wt9932p4c61-tiny/README.md).
The C61 companion, power, USB and GPIO assignments require the matching board.
Rev 3.0 falls outside the P4X image's minimum. Check rev 3.2 flash power-up
and watchdog behavior during repeated cold starts.
[Rev 3.x guide](https://documentation.espressif.com/esp32-p4-chip-revision-v3.x_user_guide_en.pdf)
[Rev 3.2 advisory](https://documentation.espressif.com/AR2026-004_Compatibility_Advisory_for_ESP32-P4_Chip_Revision_v3.2_EN.pdf)

## Physical validation pending

1. Record board, silicon revision, panel, power supply, storage, companion,
   firmware SHA-256 and ambient temperature. Preserve the existing flash and
   saves before using a test image.
2. Use the complete `.img` at offset zero on the matching board. Check the
   bootloader revision, PSRAM memory test, clock log, factory and launcher.
   Record at least three cold boots and three warm resets.
3. Exercise SDMMC, USB controllers, audio routing, panel initialization and
   the updater. Check the boot log for the clock, cache line and PSRAM size.
4. Run the [replay matrix](BASELINE_BENCHMARKS.md) on both families. Include
   cold and warm starts, audio-heavy games, idle-to-active transitions and
   repeated save/load. Record temperatures and boot failures separately.
5. Keep the hardware result pending until the stability and correctness
   checks pass on the specific board. Both images in this pass were built
   without access to physical boards.
