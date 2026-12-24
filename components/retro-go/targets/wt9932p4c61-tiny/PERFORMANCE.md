# ESP32-P4 rev 1.x and rev 3.x in Retro-Go

The `esp32-p4-n16r32-*` profiles select the old silicon register layout. The chips are rated for 360 MHz and these profiles use the repository's experimental 400 MHz clock patch. The `esp32-p4x-n16r32-*` profiles select rev 3.1 and newer with the native 400 MHz clock. Both build with ESP-IDF 5.5.5. Rev 3.x moves the cached L2 region, changes peripheral registers, and requires the rev 3.x PCB power and USB wiring. The v3.2 advisory also covers changes to the ROM watchdog and flash power-up. [Revision guide](https://documentation.espressif.com/esp32-p4-chip-revision-v3.x_user_guide_en.pdf) · [v3.2 advisory](https://documentation.espressif.com/AR2026-004_Compatibility_Advisory_for_ESP32-P4_Chip_Revision_v3.2_EN.pdf) · [Hardware design guidelines](https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32p4/schematic-checklist-esp32p4.html)

| Area | Revision changes and effect on this project |
| --- | --- |
| CPU | Rev 3.x adds RISC-V bit manipulation and revises PIE rounding and saturation, interrupts, trace, hardware loops and clock gating. Retro-Go uses standard Zbb for P4X RGB565 conversion. The gpSP and Snes9x RV32 JITs keep their existing instruction sets. |
| Memory and DMA | P4 uses 200 MHz HEX PSRAM. P4X now selects the rated 250 MHz mode, with the IDF boot memory test enabled. Both put code and constants in PSRAM. Rev 3.x revises GDMA arbitration, bursts and interrupts. Its 2D-DMA has four transmit and three receive channels, larger tiles and additional JPEG output reordering. |
| PPA | Rev 1.x uses 16×16 SRM macroblocks. The rev 3.x reset setting is 32×32, which ESP-IDF 5.5.5 reads when configuring the corresponding 2D-DMA descriptor. Rev 3.x adds grayscale and YUV modes to SRM and BLEND. The renderer uses RGB565 SRM with scaling, rotation and mirroring. IDF selects the appropriate geometry and applies its macroblock ordering workaround. |
| Display and imaging | Rev 3.x widens the LCD FIFO and updates the camera input, ISP, MIPI CSI/DSI and JPEG/H.264 codecs. The current targets use SPI or LCD_CAM 16-bit 8080. JPEG accelerates supported artwork in the launcher. DSI, CSI, the ISP and H.264 are outside the emulator frame path. |
| Audio, USB and storage | Rev 3.x adds a 160 MHz I²S clock and updates the USB HS PHY and controller. Retro-Go already uses I²S DMA and USB HID or MSC. The onboard C61 and native microSD sharing SDMMC are board changes. |
| Other silicon changes | The revision guide also covers eFuse and access controls, cryptographic and random-number peripherals, brownout, sleep and wakeup, GPIO hold, Parallel IO and touch. See the current errata matrix for v3.0, v3.1 and v3.2 applicability. |

[Rev 3.x datasheet](https://documentation.espressif.com/esp32-p4_datasheet_en.pdf) · [Rev 1.3 datasheet](https://documentation.espressif.com/esp32-p4-chip-revision-v1.3_datasheet_en.pdf) · [Technical reference manual](https://documentation.espressif.com/esp32-p4_technical_reference_manual_en.pdf#page=116) · [Espressif errata matrix](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32p4/02-errata-summary/index.html) · [IDF 5.5.5 SRM driver](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_driver_ppa/src/ppa_srm.c)

The v3.0-only MSPI errata include stale data on overlapping unaligned PSRAM DMA reads and timing errors during overlapping reads and writes. P4X targets start at v3.1, where those fixes are in silicon. The stock PPA and LCD drivers handle DMA and cache synchronization for the selected silicon profile. [Espressif errata matrix](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32p4/02-errata-summary/index.html)

## Rendering path

Smooth filtering uses SRM bilinear scaling in steps of 1/16. Indexed frames are expanded at emulator resolution so the PPA can interpolate the resulting colors. For cropped RGB565 input the driver is given the horizontal block offset so its cache writeback covers the original rows. SPI compares the scaled RGB565 rows before staging a dirty stripe, converts each dirty span in bulk, and skips DMA buffer acquisition for clean stripes. The 8080 targets let SRM write directly into a scan-order buffer and retain the TE-synchronized transfer. Nearest-neighbour resizes and unsupported geometries continue through software. [ESP-IDF PPA guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/ppa.html)

P4X software scaling also checks aligned indexed source rows before expanding them and invalidates the affected display rows when the palette changes. Cropped viewports retain the fractional phase of the original source map. The 8080 targets use 64-byte DMA bursts for aligned pixel transfers. P4X ILI9341 and SPI ST7796 start at native size for games whose first raster fits the screen. Saved Scaling choices retain priority.

An earlier rev 3.2 board trace found that the original PIE routine differed from the RGB565 reference in 521,224 of 524,288 comparisons. The subsequent scalar path matched all comparisons and took 1.928 ms for 320 conversions of a 480-pixel aligned row. P4X now uses the documented Zbb byte-reversal and rotate instructions. gpSP also submits its existing double-buffered raster on SPI, removing the additional 76,800-byte snapshot for each accepted GBA frame when the second buffer is available. The NES and SNES frontends retain their asynchronous presentation policies. [ESP32-P4 bit manipulation support](https://documentation.espressif.com/esp32-p4_technical_reference_manual_en.pdf#page=116)

In an RV32 QEMU test built with the ESP-IDF compiler, the new and previous scalar implementations agreed on all 65,536 RGB565 values at each tested alignment. The aligned conversion retired 47.5% fewer instructions. Inputs with matching halfword offsets retired 67.2% fewer, and buffers with different word alignment retired 12.5% fewer. The test measures retired instructions for conversion alone.

## Transfer budget

At 480×320, a full RGB565 frame needs 30.72 ms over 80 MHz SPI, 7.68 ms over a 20 MHz 16-bit bus, or 11.52 ms over a 13⅓ MHz 16-bit bus. At 320×240, it takes 30.72 ms at the ILI9341's 40 MHz or 15.36 ms at the ST7789's 80 MHz, close to the 16.67 ms frame period at 60 FPS. These times cover the pixel payload. Commands, DMA gaps and TE can increase elapsed time. Measure emulated FPS separately from presented FPS, especially during scrolling. [ESP-IDF SPI guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/spi_master.html)

P4X SPI builds measure `lcd_drain_us` while reclaiming DMA transactions. The corresponding time on the 8080 profiles is the wait for the previous LCD transfer to complete.

## I²S under load

Both board families originally ran emulation on CPU0 and display and I²S writes on CPU1. SPI completion interrupts also ran on CPU1. The 8080 LCD was initialized on CPU0, which put its interrupts on the emulator core. In ESP-IDF 5.5.5, P4 I²S uses AHB GDMA. The driver passes `intr_priority` to the dedicated DMA interrupt allocator on other chips, while its GDMA allocation takes the default priority. A high-priority audio task therefore still had to wake and reclaim a completed buffer after the interrupt. The P4X board routes stereo PCM over I²S0 with GPIO-controlled amplification. Its normal gamepad and audio paths have no I²C transactions. [ESP-IDF I²S driver](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_driver_i2s/i2s_common.c) · [FreeRTOS task affinity](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/system/freertos_idf.html)

P4X fills each completed I²S descriptor from an internal SRAM ring in the cache-safe EOF callback. Mixing and gain run in task context. The callback on CPU0 reads prepared PCM and returns the descriptor to the hardware. CPU1 runs the display worker and SPI or LCD_CAM interrupts. LCD_CAM and its TE handler are initialized from the display worker. Eight 128-frame DMA descriptors and a 2,048-frame software ring provide a combined capacity of 96 ms at 32 kHz. The 4 ms descriptor period lets a 60 FPS producer pace in 16 or 20 ms steps. The callback wakes a blocked producer when the ring has room for its pending batch.

On starvation, the callback pads the transfer with silence. Once PCM returns, playback resumes after six blocks accumulate or four callbacks pass, whichever comes first. Startup and short sounds use a two-block threshold and a two-callback limit. [ESP-IDF I²S guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/i2s.html)

ESP32-S3 and both P4 revisions record time spent blocked on the I²S PCM queue by the emulator's main task. S3 and P4 rev 1.x measure the wait in the existing task-fed I²S path. P4X measures it in the EOF-fed path. Frame budgets exclude that wait and include PCM mixing, gain and rendering. The producer can use queue backpressure to pace emulation without counting that wait as a slow raster. Sustained emulation below the game's sample production rate can still exhaust buffered PCM.

| Frontend | Scheduling on S3 and P4 I²S targets |
| --- | --- |
| Nestopia, full and legacy Snes9x, Gnuboy, SMS Plus, Handy, Gwenesis | Use frame work after subtracting audio queue waits in their existing automatic frameskip decisions. On targets with asynchronous display copies, Nestopia can omit one raster after accumulated deadline misses. |
| gpSP | Can omit one raster on the next frame in Auto when actual frame work misses its deadline. The emulator and PCM generation still advance. Manual frameskip retains its configured interval. |
| Nofrendo | Reports frame work with audio pacing removed. Auto continues running the raster for PPU sprite status and mapper callbacks and drops presentations when the display is busy. |
| Game & Watch and Retro Legacy (Stella, ProSystem, Spectrum) | Report frame work with audio pacing removed. Their presentation paths already skip work when the display is busy. |
| fMSX and PC Engine | Generate audio on separate tasks. fMSX already subtracts the time waiting to hand off audio work. PC Engine paces video independently. |
| PrBoom | Mixes audio on a separate task. On targets with asynchronous display copies, Auto checks for an available display slot before rasterizing. |

P4X `i2s_dma_gap_events` counts transitions into PCM starvation. `i2s_dma_silence_frames` counts samples padded after playback begins, including deliberate pauses. `i2s_dma_late_events` counts EOF callbacks separated by more than 1.5 descriptor periods. A rising silence count with timely EOF callbacks points to late PCM production. Late EOF callbacks point to interrupt service latency. `i2s_write_us` measures callback time on P4X. Compare the `.v3.csv` results for the same continuous replay in `normal` and `no-lcd` modes. The `core` mode measures emulation without audio pacing.

## Hardware validation

For board measurements, build the launcher with `-DRG_P4_SELFTEST=ON`. It logs the configured clocks, RGB565 conversion timing, JPEG and SRM readback, and timings for forced software and PPA rendering with completed LCD transfers. Compare matching panels, games, filter and viewport settings. Capture a scrolling scene and a static screen at the same settings. A 200 MHz P4X comparison build isolates the PSRAM setting. The latest CPU and display changes still need physical-board timing at 250 MHz.

## Nestopia

The supplied North American revisions of RoboCop 2 and Chip ’n Dale Rescue Rangers 2 use MMC1. Mapper 1 was missing from the direct RGB565 allowlist, so both games rendered to an indexed raster and converted the entire frame for presentation. Nestopia now selects direct RGB565 for cartridge and disk games using the supported pads and render format. Light-sensing controllers retain indexed pixels. Mapper register writes, PPU bus callbacks and their timing still run in either mode.

Both games also read PPU status at `$2002` frequently in opening replays. Nestopia can defer the read’s second PPU catch-up inside the visible pixel span when standard graphics memory has no mapper observers. It still polls the audio DMC for both samples, and it synchronizes the PPU before the next access. The open-bus decay check uses one timestamp when all five low bits were refreshed together and retains the individual timestamps in save states.

In four paired host runs per title, each 481-frame opening replay produced identical RGB565 pixels, PCM and final save-state bytes. Both games used direct RGB565 for all 481 timed frames. Median emulation and pixel conversion time combined fell by about 7% in each host replay. The expanded differential suite matched upstream across 59,520 cartridge stress frames and 1,440 FDS frames. Game FPS on a physical P4X remains unmeasured.

Nestopia uses native scaling as the initial default on P4 and P4X SPI targets, with saved Scaling choices taking precedence. The overscan-cropped 256×224 RGB565 raster takes at least 11.47 ms at 80 MHz or 22.94 ms at 40 MHz. For comparison, a 352×308 Fit viewport takes 21.68 ms at 80 MHz. NTSC emulation targets about 60.10 frames per second and PAL retains its own timing.

The ROM-adjacent `.bench` replay facility includes `normal`, `no-lcd`, and `core` modes. Its CSV records emulated frames, display submissions, changed LCD updates, frame-time percentiles, and audio waits. For an intro capture, use `warmup 0` to include startup and keep the same replay inputs for each mode.
