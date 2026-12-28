# Display pipeline

The [display worker](../../components/retro-go/rg_display.c) accepts a borrowed
source or copies a snapshot into an owned surface. It keeps a single entry
pending while the pixels are in use. A producer can skip a presentation when
the worker is busy. The guest continues to run and produce audio.

The [PPA path](../../components/retro-go/drivers/display/p4_ppa.h) uses IDF
scale, rotation and mirror operations for eligible RGB565 geometry. Smooth
scaling uses 1/16 steps. Indexed sources expand to RGB565 before
interpolation. For a horizontal crop, the driver receives the original row
base and block offset. This keeps cache writeback inside the row. The
worker waits for SRM on its own core. Unsupported geometry, nearest-neighbor
scaling and allocation failures use the software path.
[IDF 5.5.5 PPA](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/ppa.html)

The [packed palette routine](../../components/retro-go/rg_pixels.h) writes
two pixels per aligned word. It handles an odd leading halfword and a final
single pixel. It preserves the palette byte order. The RV32 test checks
both alignments, lengths from zero through 513, a guard pixel and a
65,536-pixel conversion. PPA staging, Stella and ProSystem share this code.

## Panel transfers

* [SPI](../../components/retro-go/drivers/display/ili9341.h) compares dirty
  stripes, reuses address windows, converts changed spans and reclaims
  transactions in order. Palette changes invalidate affected pixels.
  Pre-v3 boards drain at the end of the update.
* [LCD_CAM i80](../../components/retro-go/drivers/display/lcd_i80.h) uses
  double-buffered PSRAM scan surfaces. SRM can write the rotated result
  directly. The CPU fallback tiles the transpose and writes back aligned
  spans. An unaligned tail uses a small internal buffer. TE synchronization
  has a bounded wait. The panel lock covers DMA bookkeeping.
* `lcd_bytes` counts queued pixel payload. `completed` counts changed
  presentations after the relevant transfers are reclaimed. Source
  release can occur earlier. `drain_us` measures waiting for transactions
  and `ppa_us` measures work in the scaler. Input latency includes the
  interval until the associated transfer is reclaimed. Measure optical
  latency separately with a sensor.

## Full-frame transport bounds

These are payload calculations using the board clocks and 16 bits per
pixel. Commands, DMA setup, bus contention, TE and scanout add time.

| Panel | RGB565 bytes | Bus | Minimum transfer | Full upload ceiling |
| --- | ---: | --- | ---: | ---: |
| ILI9488 480×320 | 307,200 | 16-bit 20 MHz | 7.68 ms | 130.2/s |
| ST7796S 480×320 | 307,200 | 16-bit 13.33 MHz | 11.52 ms | 86.8/s |
| ST7796 480×320 | 307,200 | SPI 80 MHz | 30.72 ms | 32.6/s |
| ST7789 320×240 | 153,600 | SPI 80 MHz | 15.36 ms | 65.1/s |
| ST7789v2 300×240 | 144,000 | SPI 80 MHz | 14.40 ms | 69.4/s |
| ILI9341 320×240 | 153,600 | SPI 40 MHz | 30.72 ms | 32.6/s |

A full 480×320 raster at 60 Hz requires 18.432 MB/s. For a slower bus,
compare native-sized and scaled viewports with the same scrolling scene.
Determine the actual PPA crossover using end-to-end frame intervals and
the number of completed presentations on each board.
