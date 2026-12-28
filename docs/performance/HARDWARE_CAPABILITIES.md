# Hardware capabilities

The [startup probe](../../components/retro-go/rg_p4.c) reads the chip
revision, IDF CPU clock, initialized PSRAM capacity and configured cache
geometry. It combines these with the selected IDF SoC capabilities.
The firmware uses the [revision policy](REVISION_COMPATIBILITY.md) to
choose register layouts and instruction sets at build time. The runtime
check protects the display and emulator paths against a mismatched image.

| Facility | Rev 1.x | Rev 3.1 and later | Use in Retro-Go |
| --- | --- | --- | --- |
| HP CPU | Two RV32 cores, experimental 400 MHz | Two RV32 cores, stock 400 MHz | Guest execution on CPU 0, I/O on CPU 1 |
| PIE | 128-bit vector operations | Revised saturation and rounding | Pre-v3 RGB565 byte swap with explicit alignment handling |
| Zbb | Scalar byte swap | Bit manipulation | Scoped `rev8` and `rori` on pairs of RGB565 pixels |
| L2 | 128 KiB, 64-byte line | 128 KiB, 64-byte line | Align DMA spans and JIT slots to cache lines |
| PSRAM | 32 MiB at 200 MHz | 32 MiB at 250 MHz | XiP, large surfaces, caches and external BSS |
| PPA and 2D-DMA | SRM, 16×16 macroblocks | SRM, 32×32 reset setting | IDF schedules scaling, rotation and mirroring for supported geometry |
| LCD | SPI or 16-bit 8080 | SPI or 16-bit 8080, revised FIFO | Panel-specific timing and buffering |
| I²S | DMA with external DAC | DMA with external DAC, additional clock option | Completion-driven PCM refill |

The silicon comparison follows the revision guide and datasheets. The
configuration values come from the selected board sdkconfigs. Peripheral
drivers use the IDF 5.5.5 APIs for the selected revision.
[Rev 1.3 datasheet](https://documentation.espressif.com/esp32-p4-chip-revision-v1.3_datasheet_en.pdf)
[Rev 3.x datasheet](https://documentation.espressif.com/esp32-p4_datasheet_en.pdf)
[Revision guide](https://documentation.espressif.com/esp32-p4-chip-revision-v3.x_user_guide_en.pdf)
[Technical reference manual](https://documentation.espressif.com/esp32-p4_technical_reference_manual_en.pdf)

The v3.0 MSPI errata cover overlapping PSRAM accesses. The board profiles
require v3.1 or later for P4X. Keep the existing pre-v3 cache and drain
workarounds. The IDF SRM driver manages the corresponding DMA descriptors.
[Errata matrix](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32p4/02-errata-summary/index.html)
[IDF 5.5.5 SRM driver](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_driver_ppa/src/ppa_srm.c)

## Acceleration boundaries

The [pixel routines](../../components/retro-go/drivers/display/p4_pixels.h)
select the pre-v3 PIE path or scoped Zbb. The earlier
[rev 3.2 board comparison](../../components/retro-go/targets/wt9932p4c61-tiny/PERFORMANCE.md)
found 521,224 mismatches in 524,288 comparisons for the old PIE routine.
Keep the Zbb path on P4X until a replacement passes alignment, tail and
color checks on actual silicon. QEMU virt can test RV32 instruction counts
and generated blocks. It lacks P4 PIE, PPA, PSRAM timing and LCD peripherals.

ESP-DSP offers optimized vector and filter routines. The audio kernels here
require exact signed rounding, saturation and state updates. Compare these
against the scalar PCM and save-state references before considering an
additional library. Hardware JPEG already accelerates supported launcher
artwork. Camera, ISP, DSI and H.264 blocks have no input in the RGB565
emulator path on these boards.
[ESP-DSP](https://github.com/espressif/esp-dsp)
[IDF speed guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-guides/performance/speed.html)
