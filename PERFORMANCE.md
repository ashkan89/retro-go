# Retro-Go performance audit

## December 18, 2026 follow-up

### What changed in this pass

The starting point for these comparisons is `b35b4d52`. The test harnesses
also compare against the upstream core. Those upstream comparisons include
earlier Retro-Go optimizations. Compare the **optimized** output from each
revision to isolate this pass. All counts below are retired RV32 instructions
on QEMU's virt machine with Espressif GCC 14.2. They exclude the physical
board's cache misses, PSRAM contention, DMA deadlines and scheduler.

| Workload | Before | After | Reduction |
| --- | ---: | ---: | ---: |
| SPC700, 6,279,897 input clocks | 235,081,337 | 221,194,041 | 5.9% |
| DSP, Gaussian, silent | 68,159,899 | 66,550,575 | 2.4% |
| DSP, Gaussian, three voices | 69,030,630 | 67,344,445 | 2.4% |
| DSP, Gaussian, eight voices with shared echo | 74,358,566 | 72,672,381 | 2.3% |
| DSP, Gaussian, eight voices with separate echo | 73,992,478 | 72,526,229 | 2.0% |

For the DSP baseline use the new 30-case harness with the
`rg_snes_prepare_dsp_header(header)` call omitted. Both runs retain the
same mixer patches. The test hashes PCM, serialized state, shared RAM and
the entire separate echo store. The older harness tested 25 cases.

The RV32 tile benchmark compares 4,096 rows per scene against a scalar
pixel loop in the same image. This is a comparison of kernels. It does
not measure an entire frame or include the tile cache lookup.

| Horizontally flipped rows | Scalar | Packed input | Reduction |
| --- | ---: | ---: | ---: |
| Opaque | 479,244 | 368,651 | 23.1% |
| Mixed transparency and depth | 352,894 | 239,947 | 32.0% |
| Fully covered | 217,100 | 155,659 | 28.3% |
| Transparent | 380,940 | 24,587 | 93.5% |

To reproduce, put the ESP RV32 compiler, QEMU and CMake on PATH and run
the following commands from the repository root.

```sh
python tools/test_snes_rv32.py
python tools/test_snes_smp.py --cxx riscv32-esp-elf-g++ --qemu qemu-system-riscv32
python tools/test_snes_dsp_mix.py --cxx riscv32-esp-elf-g++ --qemu qemu-system-riscv32
```

### Implementation and verification

* **SPC700.** The old dispatch loop re-entered the 256-way opcode switch
  between bus accesses in 36 MOV instructions and one CMP. The P4 port now
  continues inside the selected opcode while clocks remain. It still returns
  on the same phase when the 65C816 needs control, including during a move.
  Timer reads, port writes and DSP synchronization keep their timestamps.
  The host test also checks 4,736 combinations of opcode, I/O address and
  first deadline, including the state after resuming.
* **S-DSP.** The port has one DSP. Splitting its optional 64 KiB echo array
  from the register, voice and filter state shrinks the P4 DSP object from
  67,284 to 1,748 bytes. This puts the hot object within reach of short
  RISC-V load/store offsets and lets the linker place it in internal RAM.
  The echo array stays in external RAM. The [upstream DSP phase schedule](https://github.com/snes9xgit/snes9x/blob/master/apu/bapu/dsp/SPC_DSP.cpp)
  and sample arithmetic are unchanged.
* **65C816 and PPU.** A cached interpreter-only block can return before
  computing the next IRQ, NMI or scanline budget. Executable blocks still
  check that deadline. The packed 1×1 tile path now handles X and Y flips
  and both together. The 8,192 additional cases check subranges, row
  pitch, transparent pixels, priority and untouched padding. Clipped,
  unaligned, color-math and high-resolution paths retain their fallbacks.
* **Software RGB565 scaling on both chips.** When widening uncropped rows,
  the display task now hashes the source before horizontal expansion.
  A 256-to-480 enlargement hashes 512 bytes instead of 960 per distinct
  row within a stripe. Clean stripes avoid expansion entirely. A changed
  vertically filtered stripe still renders its neighbors. Indexed surfaces
  keep checking final colors to catch palette animation. PPA output and
  changes of source byte order cannot reuse incompatible checksums.
* **Auto frameskip.** Asynchronous frame-copy targets can now return to
  zero skipped frames after temporary load, a switch back from Manual,
  or a return to 1× speed. The original one-frame minimum could leave a
  60 Hz emulator at 30 draws/s. The conservative initial setting remains
  for apps that do not explicitly select zero. Manual cadence and the
  independent full Snes9x render budget are unchanged.

Targeted ESP-IDF 5.5.5 compiles and links used the P4 ST7796S and S3
N8R2 ST7796 configurations with previously built libraries. The P4 link
placed `SNES::dsp` at `0x4ff72024` and its external echo buffer at
`0x483d2c34`. These checks did not produce a clean release build or
measure physical frame rates. No board was connected.

### Where to look next on the device

Use the frame budget and profiling procedure below. Record emulated,
drawn, submitted and changed frames separately. A static scene may have
very few uploads even at full emulation speed. Test motion with sound
enabled. For a 60 Hz target, record frames over 16.67 ms as well as the
mean. A native PAL game should remain near 50 Hz.

| Frontend or task | Distinguishing a CPU cost from an output limit |
| --- | --- |
| Full SNES on P4 | Start with the same Hagane state. Compare SPC and DSP scopes, PPU cycles per **draw**, and render debt. High LCD skips with low debt point to display occupancy. High debt with few draws calls for a CPU, DMA and cartridge-chip trace. |
| Legacy SNES on S3 | Compare the existing scanline mixer, PPU and I2S timings. Check single-buffer and borrowed double-buffer operation separately on N8R2 and N16R8. |
| Nestopia and Nofrendo | Separate mapper/PPU execution from frame availability. Only Nestopia's RGB output uses the new source checks. Nofrendo submits indexed pixels. |
| GB/GBC, Game & Watch, Lynx, Atari 7800 and Spectrum | Compare the number of RGB rows changing in scrolling and static scenes. Include the cost of copying an owned frame before scaling. |
| SMS, Game Gear, ColecoVision, PC Engine and Mega Drive | Profile palette expansion and scanline rendering. Keep the PC Engine PSG worker and Mega Drive YM2612/PSG checkpoints running while measuring missed audio deadlines. |
| gpSP | Compare CPU translation misses and ROM paging separately from the 240×160 RGB presentation path. Keep executable cache maintenance in both architecture ports. |
| fMSX and PrBoom | Measure MSX refresh periods and Doom display starts separately from emulated time or game tics. Check mixer starvation during SD reads. |
| Launcher, media and factory | Profile list artwork decoding, SD reads, buffered codec output and audio low-water events separately. Factory boot and recovery have no sustained emulator frame loop. |

Espressif's [P4](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-guides/performance/speed.html)
and [S3](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/performance/speed.html)
optimization guides explain cache variability and SRAM placement. The
[PIE instruction overview](https://developer.espressif.com/blog/2024/12/pie-introduction/)
describes vector processing on both chips. Independent aligned pixel
operations are candidates. The DSP's per-voice saturation, pitch feedback
and interleaved register writes constrain batching. Keep the [P4 cache
synchronization rules](https://docs.espressif.com/projects/esp-idf/en/latest/esp32p4/api-reference/system/mm_sync.html)
for DMA and generated instructions. No clock, cache-size or audio-quality
settings changed in this pass.

## ESP32-P4 full Snes9x frame budget

An NTSC SNES frame takes about 16.64 ms, or 6.66 million P4 cycles at 400 MHz
and 5.99 million at 360 MHz. PAL games run at about 50 Hz. Faster emulation
provides headroom to draw every native frame and absorb load spikes. The
historical Hagane capture in this audit took about 8.1 million cycles per
emulated frame while drawing roughly one frame in six. The APU alone took
about 3.3 million cycles. Those captures predate the latest SPC700, DSP, PPU
and display changes. [SNES timing](https://snes.nesdev.org/wiki/Timing).

| Source path | Cost and current change |
| --- | --- |
| `cpuexec.cpp`, `getset.h`, `cpuops.cpp` | The main loop checks interrupt and horizontal events around every opcode. P4 skips repeated empty iterations during `WAI` and arrives on the same 65C816 cycle at the next event. SA-1 keeps its per-iteration schedule. The read and write maps occupy 32 KiB of internal SRAM, so mapped accesses avoid a PSRAM lookup before reading or writing the actual data. The existing RV32 translator handles short, immutable ROM sequences. |
| `dma.cpp`, `sa1cpu.cpp`, `fxinst.cpp` | DMA and HDMA can consume both CPU time and memory bandwidth. Their byte timing, register effects, and interruption rules constrain bulk transfers. SA-1 and Super FX add separate instruction streams and need separate benchmarks from ordinary LoROM and HiROM games. |
| `gfx.cpp`, `tileimpl.h`, `tileimpl-n1x1.cpp` | Sprites, layer clipping, tile conversion, Mode 7, depth and color math are emulated before the LCD sees an RGB565 frame. Normal-width frames with color math disabled skip clearing the subscreen depth buffer, about 120 KiB per progressive frame. Aligned, unclipped tiles without color math load four indices at a time. |
| `apu.cpp`, `smp/core.cpp`, `SPC_DSP.cpp`, `resampler.h` | The SPC700 interpreter, BRR decode, Gaussian interpolation, envelopes and echo run in software. The APU clock converter now derives the remainder from its quotient with one division. The existing batched SPC700 clock path used 235.1 million RV32 instructions in the test, compared with 266.5 million for a register-local alternative. The port keeps batching. |
| `main_snes_full.cpp`, `rg_display.c`, `p4_ppa.h`, the P4 panel drivers | The emulator packs the finished SNES raster once. The display task reuses the PPA and DMA paths where supported. The CPU fallback still handles unsupported scale geometry and filters. `RG_SNES_PROFILE` reports SPC work, DSP work, LCD updates and drain time, and audio queue pressure alongside emulation and render counts. |

### What the P4 hardware can accelerate

| Feature | Application to Retro-Go |
| --- | --- |
| Dual RV32 HP cores, hardware multiply/divide, single-precision FPU and PIE | Emulation runs on core 0. Display and I2S already run concurrently on core 1. The emulator's SPC700, DSP, CPU ports, and PPU registers have cycle-level dependencies. Parallelizing them would require a timestamped synchronization design and differential timing tests. PIE's 128-bit integer lanes are better suited to independent pixel conversion, planar expansion or specific audio kernels. Existing PIE code already handles pixel conversion. Profile each new kernel against the scalar path. [P4 datasheet](https://documentation.espressif.com/esp32-p4_datasheet_en.pdf), [Espressif PIE guide](https://developer.espressif.com/blog/2024/12/pie-introduction/). |
| SRAM, L2, PSRAM XiP, and the 8 KiB scratchpad | Current P4 targets use 200 MHz PSRAM, XiP, and 128 KiB L2 with 64-byte lines. Use SRAM for hot CPU data and DMA bookkeeping. A 256 KiB cache build is worth comparing against the default because the larger cache consumes SRAM and can reduce space for audio RAM and DMA. The small on-chip scratchpad is a candidate for a measured kernel. Compare 360 and 400 MHz only on the appropriate silicon revision and keep the board's current clocks during software A/B runs. Espressif specifies 360 MHz for v1.x and 400 MHz for v3.x. [Revision guide](https://documentation.espressif.com/esp32-p4-chip-revision-v3.x_user_guide_en.pdf), [external RAM](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-guides/external-ram.html), [speed guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-guides/performance/speed.html). |
| PPA, GDMA, LCD and PARLIO | PPA scales, rotates and blends completed RGB frames. Its fractional scaling steps and shared PSRAM bandwidth matter. The parallel boards already send RGB565 by DMA. A MIPI DSI or RGB panel is a separate hardware path for sustained scanout. Its refresh still depends on the panel timings and DMA bandwidth, which must be checked with the emulator running. [PPA](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/ppa.html), [PARLIO](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32p4/api-reference/peripherals/parlio/index.html), [MIPI DSI](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32p4/api-reference/peripherals/lcd/dsi_lcd.html). |
| I2S DMA | I2S shifts PCM independently of the emulator. Queue depth, producer waits, and DMA gaps distinguish audio pacing from CPU cost. Tuning DMA buffer lengths requires testing real I2S clocks and underruns after the emulator has sufficient headroom. A direct callback design would also change buffer ownership and interrupt work. [I2S transport](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32p4/api-reference/peripherals/i2s.html#data-transport). |
| SDMMC, USB, Ethernet and the Wi-Fi companion | Four-bit SDMMC helps loading ROMs, save states and streamed data such as MSU-1. The frame loop normally reads loaded cartridge data from PSRAM. USB HID and companion networking add interrupt and task load during play. Hardware JPEG can accelerate compressed assets. Camera, H.264, cryptographic engines and the LP core address separate workloads. [SDMMC](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/storage/sdmmc.html), [P4 peripherals](https://documentation.espressif.com/esp32-p4_datasheet_en.pdf). |

For a 480×320 RGB565 update, 16-bit parallel ST7796S at 13.33 MHz has an
11.52 ms payload floor. ILI9488 at 20 MHz has a 7.68 ms floor. Both leave wire
time for 60 uploads per second. ST7796 over single-lane 80 MHz SPI needs
30.72 ms. ILI9341 over 40 MHz SPI also needs 30.72 ms at 320×240. Smaller or
partially dirty viewports can go faster. These calculations exclude command
gaps, rendering, panel scanout, and time waiting for a tearing-effect pulse.

In four isolated RV32 QEMU runs of 4,096 aligned rows each, packed tile
drawing retired 22% fewer instructions for opaque pixels, 3% fewer with
mixed transparency and priority, 40% fewer for covered pixels, and 78%
fewer for transparent pixels. Pixel and depth hashes matched the scalar
renderer. The host test covers 16,384 additional palette and priority cases.
The WAI differential test matches 192 traces of interrupt and horizontal
event ordering, including SA-1 scheduling. Across those traces, main-loop
iterations fell from 3,604 to 2,540. Physical PSRAM contention and game FPS
require a board run.

ESP-IDF 5.5.5 built the ST7796S release app and the ILI9488 profiling app.
Both fit the generated 3 MiB app partition. Their linker maps put both
16 KiB CPU address maps in internal SRAM. Host checks also passed for PPA
viewport geometry and I2S DMA queue order and wraparound.

For on-board A/B, build `retro-core` with `-DRG_SNES_PROFILE=ON`. Run the same
save state and input sequence with the same panel, scaler, audio route and
frameskip. Compare native emulation speed, PPU draws, changed LCD uploads,
audio gaps and per-stage time. Include an ordinary NTSC title, Hagane, a
Mode 7 scene, a hi-res or interlaced scene, and one SA-1 and one Super FX game.
Check PAL separately. Use the NTSC frame budget above for the core and verify
presentation independently on the panel. The first profile line reports
cycles per emulated frame. APU, SPC, DSP and audio submission scopes can
overlap. The second line reports three-second display and audio counter
increments, with software audio queue occupancy shown in stereo PCM frames.

## Legacy Snes9x and SMS Plus

On ESP32-S3, the legacy Snes9x renderer uses separate decoded tile ranges for
2-, 4-, and 8-bit formats. A draw can reuse a transparent tile, and a different
bit depth can reuse the same tile index without evicting it. VRAM writes
invalidate the affected tiles in each format. The combined cache and tags use
61 KiB less memory, and the tags prefer internal SRAM. The CPU's mapped
byte and word reads take the direct path before checking DMA and device
register conditions.

In an ESP32-S3 QEMU comparison of 8,192 repeated tile requests per case, the
legacy renderer used 29–91% fewer guest cycles across blank, sparse, and
mixed-depth workloads. The compared pixel hashes matched. The focused host
test exercises all VRAM invalidation addresses and verifies 24,576 tile
decodes against a scalar model. A 360-frame host replay matched baseline
video, PCM, and CPU state in NTSC and PAL.

SMS Plus uses 5 KiB of SRAM lookup tables for Mode 4 tiles and sprite
priority. The former tables occupied 320 KiB. The background renderer expands
packed bitplanes directly into scanline words, handles vertical scroll locking
once per span, and uses aligned stores where possible. Sprites shift packed
pixels through the priority and collision logic. The Z80 fetches both bytes
of a word from one page when possible and resolves each side of a page
boundary independently. The PSG computes routing per batch and mixes once
when all channels feed both outputs.

In RV32 QEMU with the Espressif compiler, 1,024 Mode 4 scanlines per case used
13–23% fewer background instructions and 3.5–4.2% fewer sprite instructions.
The word-read tests retired 18–21% fewer instructions, including cross-page
operands. The Xtensa QEMU renderer used 5.6% fewer guest cycles across the six
scanline cases combined. Scanline output, collision flags, CPU address
progression, and PCM matched the reference runs. A separate host replay
matched video, PCM, and state across 1,080 synthetic Master System,
Game Gear, and SG-1000 frames in NTSC and PAL. These workloads measure core
execution. Hardware game FPS also depends on memory and display timing.

## NES emulation hot paths

On ESP32-P4, Nestopia batches the background bus work for complete tiles when
standard CHR and nametable accessors are active. The batch resolves the nametable
once and only publishes the bus latches observed at the next CPU boundary. The
MMC3-style IRQ timer still receives the A12 transitions at their original dots.
Cartridges with other PPU callbacks keep the interleaved fetches. Background
reloads copy adjacent four-pixel groups, and a tile without visible sprites can
choose its background mask once for all eight pixels.

An A/B run of the tile-fetch and composition routines with Espressif GCC at
`-O3` in RV32 QEMU used 65,536 tiles per case. It retired 22–26% fewer
instructions in the visible-background cases, including sprites, IRQ callbacks,
and discarded output. Fully clipped backgrounds used 37–40% fewer instructions.
Pixel hashes and A12 edge timestamps matched in all six cases.
These counts exercise the tile routines in isolation. After the core renders the
frame, the P4 display task uses the PPA for supported scaling modes and DMA for
transfers. End-to-end game and LCD frame rates require a board measurement.

On ESP32-S3, Nofrendo resolves the nametable once per horizontal run and fetches
both bitplanes through one CHR page pointer. It shares palette selection between
adjacent tiles and avoids scanning the rest of OAM on a skipped raster when no
mapper latch can observe it. The memory read path handles ordinary mapped pages
directly. The APU advances fast noise periods four shifts at a time and avoids a
division for samples with one or two shifts. The scanline, sprite, memory
dispatch, and noise comparisons are in `tools/test_nes_timing.py`.

An ESP32-S3 QEMU A/B run with Espressif GCC at `-O3` measured 4,096 scanlines
per case. The guest cycle counter read 19.6% lower for background drawing,
15.8% lower for sprite drawing, and 82.8% lower for skipped sprite scanlines
without mapper latches. A separate noise-channel run used 0.7–52% fewer guest
cycles across 8,192 samples each at periods of 4–256 CPU clocks. The output
hashes matched in both runs.
These isolated workloads measure PPU and APU compute.

## ESP32-P4 and ESP32-S3 display pipeline

Emulators submit RGB565 or indexed surfaces through `rg_display_submit()`.
On the P4 and S3 N16R8 DIY targets, the producer typically snapshots into PSRAM when
the single display slot is free. Callers with their own stable buffers can use
the borrow path. The display task owns the source until it finishes reading it,
then releases it while the LCD finishes sending the queued DMA buffers. A full
present queue can reduce presentations without pacing every emulator frame.

The display task maps and filters the viewport, converts pixels to the panel's
big-endian RGB565 byte order, and compares row checksums. On the P4, supported
smooth scaling runs through the PPA, with palette expansion at source resolution
for indexed surfaces and PIE byte swapping on the resulting RGB565. The S3
and unsupported P4 scaling modes use the software renderer. The driver streams
dirty rows through aligned internal SRAM buffers on SPI2.

- The renderer recycles completed transfers on demand using ESP-IDF's FIFO,
  removing the per-transaction wake-up of a dedicated completion task. The
  panel lock serializes each command sequence with its pixel data, including
  direct GUI writes. Shutdown drains the queue before removing the device.
- The LCD reuses its column and row address ranges when they match and sends
  the RAM-write command for each newly opened window. Short command and parameter
  bytes travel in the hardware address phase, which skips DMA setup. An
  inactive battery indicator leaves a contiguous frame's write window open.
- S3 holds three eight-line stripes on ESP-IDF 5.5.5 when the bus permits, halving
  full-width pixel transactions from 80 to 40 on 480x320 and from 60 to 30 on
  320x240. On 480x320 the pool grows from 18.75 to 22.5 KiB. P4 keeps its
  sixteen-line stripes and drops from five buffers to three, freeing 30 KiB
  on ST7796 or 20 KiB on ILI9341. Shared LCD and SD buses keep their existing
  transfer limits.
- For unfiltered and horizontally filtered images, partial updates trim clean
  rows at the edges of each dirty stripe. Vertical filtering keeps neighboring
  rows together. The software scaler precomputes horizontal blend positions
  when the viewport changes. Packed GUI writes copy or byte-swap whole stripes.

| SPI2 signal | P4 Wireless-Tag TINY | S3 DIY N16R8/N8R2 |
| --- | ---: | ---: |
| CS | GPIO28 | GPIO10 |
| MOSI / LCD DIN | GPIO29 | GPIO13 |
| SCLK | GPIO30 | GPIO14 |
| D/C | GPIO31 | GPIO11 |
| RESET | GPIO32 | GPIO12 |
| Backlight control | GPIO33 | GPIO21 |

The current write-only, single-data-lane path uses GPIO-matrix routing with
these pins. Both boards leave LCD MISO disconnected. Storage is separate on
P4 (SDMMC slot 0) and S3 (SDSPI on SPI3). See the
[P4 board wiring](components/retro-go/targets/esp32-p4-n16r32-st7796/docs/BOARD.md),
[S3 DIY wiring](README.md#esp32-s3-n16r8--n8r2-diy-builds), and Espressif's
[P4 SPI](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/spi_master.html)
and [S3 SPI](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32s3/api-reference/peripherals/spi_master.html) guides.

| Panel | Configured SCLK | Full-screen RGB565 wire time | Wire ceiling |
| --- | ---: | ---: | ---: |
| ST7796 480x320 | 80 MHz | 30.72 ms | 32.6 frames/s |
| ILI9341 320x240 | 40 MHz | 30.72 ms | 32.6 frames/s |
| ST7789 320x240 | 80 MHz | 15.36 ms | 65.1 frames/s |
| ST7789v2 300x240 | 80 MHz | 14.40 ms | 69.4 frames/s |
| ILI9488 480x320 (16-bit i80) | 20 MHz | 7.68 ms | 130.2 frames/s |

These bounds use the configured clocks and exclude command gaps, rendering,
and panel scanout. The SPI driver logs the actual ESP-IDF clock at boot. The existing 80 MHz
ST7796 setting exceeds the controller's published 4-wire write timing, so
its margin is specific to the module and harness. A 480x320 RGB565 panel
needs at least 147.5 Mbit/s of payload bandwidth for 60 full-screen updates
per second. That requires a different interface and compatible panel module,
such as an 8080 parallel panel or a P4 MIPI-DSI panel.
[Sitronix ST7796S timing, section 7.4.3](https://orientdisplay.com/wp-content/uploads/2020/11/ST7796S.pdf).

## Full Snes9x on ESP32-P4

Snes9x measures its frame budget on the emulation core. Auto mode skips
progressive rendering when the LCD is still reading a frame or the emulator
has fallen behind, then resumes rendering as the budget recovers. Manual
frameskip stays available. The render path leaves interlaced field pairing
under the core's control.

The 65C816, PPU and SPC700 hot state use internal SRAM. The SPC700 and DSP
prefer internal SRAM for their shared audio RAM, with a PSRAM fallback.
The port batches audio submissions, SPC700 timer updates and DSP clock
accounting. It also reduces sprite-list and progressive depth-buffer writes.
It uses the original Gaussian DSP interpolation.

### Snes9x-full and Nestopia hot paths

The P4 targets enable full Snes9x, its RV32 JIT, and Nestopia. A 60 Hz game
has about 6.67 million cycles per frame at 400 MHz. The earlier slow Hagane
capture spent roughly 8.1 million cycles per frame with only about one in six
frames rendered. The APU accounted for roughly 3.3 million cycles per frame,
and the measured PPU renderer accounted for about 0.6 million at that render
cadence. The rest includes 65C816 instruction dispatch, mapped memory, DMA,
events and work outside the PPU and APU scopes. The earlier FDS capture spent
17.18 ms per frame in Nestopia execution alone. Both captures predate these
changes and show why the LCD and emulation budgets need separate measurements.

- **Snes9x APU.** The DSP checks the envelope and noise counters up to nine
  times per output sample. P4 uses a multiply and comparison to check the
  original divider's zero remainder. Counter phases and the Gaussian mixer
  retain their upstream arithmetic. The original DSP object included a 64 KiB
  echo buffer. The December follow-up separates this buffer from hot state.
- **Snes9x presentation.** Following the reported FPS regression, Snes9x uses
  its original renderer buffer and render budget again. It copies completed
  pictures to a separate, tightly packed display buffer and keeps the display
  queue busy through LCD staging. Early release after PPA scaling can otherwise
  admit another PPU render while the display is still busy. The packed
  256x224 RGB565 source uses 112 KiB for the PPA input cache writeback, down
  from 224 KiB with a 512-pixel pitch. A 512-wide frame copies in one pass.
- **Snes9x SPC700.** The P4 interpreter publishes timer and DSP clock changes
  before each MMIO access and when it returns to the 65C816. This removes
  timer updates and DSP clock writes from ordinary SPC700 bus cycles while
  retaining the original MMIO timestamps, timer latches, and save-state format.
  The 6.28-million-clock synthetic differential run matched SPC700 registers,
  RAM, timer values, CPU ports and DSP access timing. In RV32 QEMU with the
  ESP toolchain at `-O2`, the same test retired 235.1 million instructions,
  down from 348.6 million with the per-cycle clock updates. These are retired
  guest instructions from the test, and gameplay FPS needs a board measurement.
- **Nestopia PPU.** CPU/mapper synchronization, background fetches and OAM
  evaluation still advance during a dropped presentation. Batched rendering
  now bypasses the sprite scratch raster for spans with no relevant sprites.
  When the RGB raster is discarded, only sprite zero's pixels can matter to
  the status register. Other sprites still advance their shifters. The
  indexed path still updates the screen for light sensors.
- **P4 display.** Once a blocking PPA scale completes, the display can release
  the emulator's RGB or indexed input immediately. The display task continues
  staging the PPA output and sending it over the LCD bus while the emulator
  can reuse its input or queue the next frame. Nearest-neighbor and unsupported
  scaling use the software renderer and release the input when that renderer
  finishes reading it. Snes9x holds its queue entry through staging even on
  the PPA path. The PPA accelerates RGB565 scaling. The 65C816, NES PPU
  and audio emulators still execute their timing and state transitions on the
  CPU. [Espressif PPA driver](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/ppa.html)

The Nestopia host replay matched upstream video, PCM and save states across
57,600 cartridge frames and 1,440 FDS frames. The Snes9x counter test covered
all 2,097,152 combinations of rate and saved counter value. The packed Snes9x
framebuffer path passed pixel and borrow checks for 256/512-pixel widths and
224/478-line heights.

Build `retro-core` with `-DRG_SNES_PROFILE=ON` to log emulated frames,
rendered frames, display submissions, and frame, PPU, APU and presentation
timings on UART. `budget_skips` counts frames skipped by Auto's CPU budget.
`lcd_skips` counts render starts refused by the busy display queue.

### Snes9x CPU, renderer and resampler follow-up

- The 65C816 interpreter reads the opcode length only within four bytes of a
  mapping boundary. The RV32 translator handles immediate CMP, CPX and CPY
  in both widths. It emits the final N/Z flags and open-bus byte once per
  block, since these translated instructions have no intervening readers or
  hardware events.
- The PPU uses one cache-entry status read to decide whether a tile needs
  conversion or is blank. A 1 KiB table expands two bitplanes per lookup for
  normal 2-bit and 4-bit tiles. The normal-width backdrop without color math
  checks four depth pixels at a time and writes only uncovered pixels.
- The audio resampler advances the stereo ring with a single cursor read
  and write. Its wrap no longer needs a modulo for each input sample. The
  Hermite path uses single-precision constants for the same PCM arithmetic.

RV32 QEMU instruction counts for isolated, repeatable workloads with the
Espressif compiler at `-O2`:

| Workload | Fewer retired instructions |
| --- | ---: |
| Cached six-instruction translation | 15.1% |
| 2-bit tile conversion, blank through dense | 31.3–42.0% |
| 4-bit tile conversion, blank through dense | 25.7–38.8% |
| Normal backdrop, covered/mixed/empty depth | 22.2–56.8% |
| Stereo audio ring and resampler, four rates | 3.9–6.2% |

The candidate 8-bit plane-pair decoder regressed on sparse tiles. The table
above reflects the paths selected for the firmware. Host checks cover 32,768
tiles, 16,384 backdrop spans and exact PCM at six rates. A native full-core
comparison matched video and PCM through 720 synthetic LoROM frames and
save-state reloads, covering modes 0, 1 and 3, sprites and subscreen math. The
RV32 JIT test checks flags, open bus, instruction timing and event boundaries.
The QEMU counts exclude a physical P4's cache contention, LCD transfer time
and FreeRTOS scheduling. Gameplay FPS still needs a board measurement.

The 40 MHz ILI9341 path needs at least 25.9 ms to transfer Hagane's 272×238
viewport when every pixel changes, or at most 38.6 such updates per second
before transfer overhead. Emulated frames and LCD updates are separate rates.

### SNES execution and ILI9488 follow-up

| Hot path | ESP32-P4 full core | ESP32-S3 legacy core |
| --- | --- | --- |
| 65C816, memory and DMA | Native blocks include accumulator shifts and rotates in both widths, with dispatch metadata in internal SRAM. Interrupt, event and map boundaries still select the interpreter as needed. DMA, HDMA and enhancement chips use the core's timed handlers. | Mapped writes take the direct IRAM path. Writes to ROM and hardware registers retain their side effects and timing. |
| SPC700 and DSP | Silent envelopes and noise avoid unused interpolation. Muted contributions avoid unnecessary mixing. Whole 32-clock samples bypass per-phase countdown tests, and partial samples keep the original phase schedule. | Ordinary SPC700 RAM reads bypass the MMIO tests. The 64 KiB audio RAM prefers internal SRAM on S3. The mixer computes the next audio batch's SNES scanline directly, preserving the original PCM batch boundaries and sample count. |
| PPU and frame delivery | The core still owns the sprite, Mode 7, clipping, color-math and interlace work. The ILI9488 path can send aligned PPA output without a CPU staging copy or byte swap. | Packed tile indexes let a transparent four-pixel group skip all depth and palette accesses. Sprite setup computes the flip mask per sprite. With asynchronous display, a second 256-pixel-wide render surface lets the display borrow the finished frame. |

With Espressif GCC at `-O3` in RV32 QEMU, the five Gaussian DSP fixtures
retired 27–32% fewer instructions. Each fixture ran 36,000 batches of 1–64
DSP clocks. PCM, echo RAM and serialized DSP state matched across those and
all four other interpolation modes. On Xtensa S3 QEMU at `-O2`, the packed
pixel writer took 29–60% fewer guest cycles across five video cases with
49,152 four-pixel draws each. Pixel and depth hashes matched. The host test
covered 65,536 combinations of priority, transparency, clipping offsets
and flips. The legacy audio test matched every mix call and sample count at
PAL and NTSC scanline boundaries.

Mode 7, heavy color math, mid-frame register writes, and Super FX or SA-1
games add workload that these microbenchmarks do not represent. At nominal
60 Hz, the CPU has about 6.67 million cycles per frame on a 400 MHz P4 and
4 million on a 240 MHz S3. An NTSC emulation rate around 60 FPS and a PAL
rate around 50 FPS preserve original game speed. LCD scan rate, GRAM write
rate and emulator frame rate are separate measurements. [Espressif P4
performance guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32p4/api-guides/performance/speed.html)
· [Espressif S3 performance guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-guides/performance/speed.html)

`-DRG_SNES_PROFILE=ON` records emulated, drawn and submitted frames on both
cores. P4 includes DSP cycles alongside APU scanline time, so those scopes
can overlap. S3 reports core, PPU, PCM mix, I2S submission and presentation
time in microseconds per frame. The [ILI9488 target
notes](components/retro-go/targets/esp32-p4-n16r32-ili9488/docs/README.md#transfer-speed-and-tearing)
describe scanout synchronization and the panel wiring requirement.

## FDS rendering and program-memory follow-up (November 14, 2026)

FDS with ordinary pads can now use the same direct-RGB raster as supported
cartridges. Screen-sensitive controllers and unsupported output formats retain
indexed rendering. The display still borrows a separate completed RGB surface;
the validated CPU memcpy path and Auto presentation policy are unchanged.

On P4, the pure FDS RAM readers at $8000-$DFFF and BIOS reader at $E000-$FFFF
register with the existing verified-page cache. The three RAM page references
follow the fixed arrays, so disk loading and self-modifying program writes are
immediately visible. Reader replacement revokes the page, and resets revalidate
it. The $6000-$7FFF callbacks remain in use and move to IRAM alongside the FDS
RAM/BIOS wrappers. Cartridge read dispatch and its cache layout are unchanged.
FDS disk registers, timer clocks, IRQ delivery, side changes and expansion audio
keep their existing implementations. The memory/register separation follows
[NESdev's FDS reference](https://www.nesdev.org/wiki/Family_Computer_Disk_System).

A generated BIOS and two-sided disk fixture compares 1,440 frames with upstream,
including video, PCM and byte-for-byte final states. It exercises FDS expansion
sound/modulation, IRQ acknowledgement, RAM code including self-modification,
disk ejection/side changes, a mid-run state reload, the Zapper fallback, and page
revocation/reset. RGB and indexed runs match. The existing 57,600-frame cartridge
suite, callback traces, final states and 2,400 audio guard frames also match;
these establish correctness, not a hardware FPS guarantee. S3 compiles with its
original CPU map and omits the P4 FDS read-cache additions.

The live baseline for `Super Mario Bros. 2 (Japan) (En).fds` on COM3 uses
240x224, Filter OFF, Auto and Sprite limit OFF. After startup exclusions, 86
300-frame windows have 52.755 median FPS (51.92-55.17), 17,180 us execution,
1,719.5 us video and 28,088.4 PCM samples/second. No presentations were omitted
in the retained baseline windows. An optimized hardware capture is still pending
the SD-card recovery/power cycle; no new FDS FPS result is asserted yet.

The live flash-table check rejected the older cached diagnostic before writing:
this firmware layout now gives retro-core `0x20a000` bytes. Cold XML/ROM-set
parsers use size optimization to fit diagnostics; emulator hot paths remain -O3.

## Nestopia scaling backpressure correction (November 14, 2026)

The previous every-presentation wait also paced emulation from the LCD. This was
a regression for large viewports: a complete 480x320 RGB565 frame takes at least
30.72 ms over the configured single-lane 80 MHz SPI link, before command and
queue overhead ([ESP-IDF SPI driver documentation](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/spi_master.html)).
Partial updates can avoid unchanged rows, but scrolling games
cannot rely on that saving. Filter OFF uses the software nearest-neighbor path;
PPA does not remove the panel's transfer budget.

Nestopia Auto now checks source-buffer release without waiting. If the display
still owns the previous RGB surface, CPU/PPU/APU execution and audio continue,
and that presentation is omitted. The next available presentation uses the
newly completed frame; no backlog of old frames accumulates. It does not restore
the old escalating Auto frameskip ladder. Manual 0 still presents every frame
and waits when necessary, and explicit manual skip values retain their cadence.

The production-path regression test covers 600 native-rate presentations, a
35-ms display consumer, unchanged pixels/metadata during a borrow, Manual 0/2,
menu crop redraws and Auto/Manual switches. The slow-display simulation advances
600 emulated frames in about 10 seconds in Auto rather than over 21 seconds
under the previous blocking policy. Existing renderer, scaler and frameskip
checks pass, and the S3 release builds successfully.

Live Mario 3 checks on COM3 cover Fit (342x320), Full (480x320) and OFF (240x224),
with Filter OFF, Sprite limit ON and Auto. Full-scaling windows mostly remain
around 58-60 emulated FPS while the number of submitted presentations varies
with dirty rows and display availability. Scaling OFF had no busy-display
omissions. These are live inputs, not identical-input replay; some unscaled
windows still exceed the CPU frame budget, so this is not a locked-60 claim.

A vector-copy experiment averaged 301 us for memcpy and 231 us for PIE across
48 alternating, poisoned copies into the actual RGB destination. Those initial
frame checks passed, but an expanded synthetic-pattern test over 256 hardware
alignment/length/guard cases failed. The experiment and diagnostic were removed;
normal RGB output retains memcpy. The failed benchmark is not a supported copy
path or a measured whole-frame FPS improvement. The direct-RGB 57,600-frame
comparison, 2,400 audio guard frames, traces and final states match upstream
exactly; the existing indexed/RGB paths and their ownership rules are retained.

During diagnostic installation, an earlier saved partition table proved stale:
at that point the device had a `0x210000`-byte retro-core partition at `0x2d0000`,
not `0x214000`. A 2,163,216-byte diagnostic exceeded it by 528 bytes and the launcher
correctly rejected app switching. The overlapping write also affected Doom's
first sector. Doom was rebuilt from current sources and its app-only restoration
was hash-verified. The helper now reads the live table before every write and
checks the sector-rounded image extent. Flashing commands targeted app partitions
only. Size-optimizing the cold UNIF parser and cartridge database makes room for the
diagnostics without reducing optimization of emulation hot paths.
The user subsequently installed release 5.8.9 with a `0x20c000`-byte retro-core
partition; subsequent app-only diagnostic writes read and honor that new limit.
The final normal P4 image is 2,136,752 bytes with profiling and the failed RGB
copy diagnostic absent, leaving 9,552 bytes in that installed partition.
It was app-only flashed and hash-verified on COM3; the user confirmed the game
running afterward. The final startup log shows the native 240x224 viewport;
the scaled measurements above came from the earlier profiling build.

## Nestopia RGB and sprite follow-up (November 14, 2026)

The no-frameskip follow-up removes the second palette lookup from normal
16-bit output: eligible cartridges render RGB directly into the internal PPU
working screen, then copy that completed frame into the separate surface
borrowed by the display. Palette writes, emphasis and decoder changes update
the small cached output palette. Light sensors and other screen observers keep
indexed output. Off/Auto now waits for display ownership instead of dropping a
completed presentation when the display is busy.

Two further PPU paths group secondary-OAM evaluation and complete sprite fetches
between CPU access boundaries. They require standard memory accessors and
either no address observer or the known IRQ-only MMC3 observer. Other callbacks
retain the interleaved path. Both pattern addresses, 8x16-sprite address changes,
nametable opens and their dot timestamps remain intact. This follows the
observable OAM phases described by [NESdev's sprite-evaluation documentation](https://www.nesdev.org/wiki/PPU_sprite_evaluation)
and avoids replacing [MMC3's address-edge behavior](https://www.nesdev.org/wiki/MMC3)
with a fixed one-interrupt-per-line approximation.

The P4 PRG read path verifies all 256 readers and their components in a page
before following a standard bank pointer directly. Reader replacements and
cheat links revoke that page's permission. Writer-only mappings do not revoke
it, and bank changes remain visible through the live pointers. A broader cache
of uniform read callbacks was slower in the live Mario 3 trial and was removed.
S3 omits the PRG transformation to retain its original CPU map memory usage.

Both indexed and direct-RGB paths pass the 57,600-frame upstream comparison,
including per-frame video, PCM audio, final save states and callback traces.
Additional checks exercise RGB opt-in, controller/format fallbacks, mode changes,
and unaligned/padded output with byte guards. Live performance remains a separate
measurement; passing these comparisons does not establish locked 60 FPS.
The sprite fixture now alternates the 8x16 pattern-table bit across adjacent
slots. A separate 200,000-span randomized test compares grouped OAM evaluation
against the pinned per-dot phases, including misaligned addresses, both sprite
limits, overflow and corruption. It reproduced and guards the first-byte latch
ordering when corruption occurs at the start of a grouped span.

Diagnostic builds now report generated PCM samples per wall-clock second and
I2S delivery timing. Slow gameplay windows supply fewer than 32,000 samples per
second to a 32 kHz output. The delivery-gap counters are not hardware underrun
interrupt counts. The existing complete-DMA-block queue is retained: increasing
its reserve cannot eliminate a sustained sample deficit. Driver review uses the
installed SDK's [ESP-IDF 5.5.5 I2S documentation](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/i2s.html).
The user reported improved jitter on the first RGB build; heavy-scene slowdown
still requires further optimization.

Live captures use Sprite limit ON, frameskip Off/Auto and the 240x224 viewport.
The first two 300-frame windows after each ROM load are excluded, as are windows
whose emulated, rendered and submitted rates differ. Both mapper-4 games report
all 128 direct PRG pages active. These are different live scenes, without an
identical-input replay, so small differences cannot isolate individual changes.

| Game / capture | Steady 300-frame windows | Median emulated/submitted FPS | Range |
|---|---:|---:|---:|
| Mario 3, first two level runs | 27 | 58.71 | 58.18-60.24 |
| Tournament Fighters | 29 | 60.22 | 56.54-60.58 |
| Mario 3, later capture | 250 | 60.22 | 60.09-60.34 |

The later Mario capture does not establish full speed in every level. The user
confirmed an active Tournament Fighters fight and good graphics/audio in both
games. Full-speed windows often have zero late audio-delivery gaps; slower
windows still produce fewer samples than the output consumes. **Heavy scenes
can still fall below 60 FPS.** An incidental FDS capture remained around 55 FPS;
disk images retain indexed rendering and do not use the direct PRG path.

A final copy experiment used a cache-line-aligned RGB destination and the
installed SDK's [AXI GDMA memory-copy API](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/system/async_memcpy.html).
It poisoned and flushed the destination before each DMA trial, checked every
byte and included submission/completion waits. At 400 MHz, CPU copy plus cache
writeback averaged 270,094 cycles (~675 us), versus 290,948 cycles (~727 us) for
DMA. DMA verification passed, but the trial did not improve the live Mario
capture (58.6 median FPS). Both the DMA and framebuffer-allocation experiments
were removed; the tested PRG/OAM/RGB sources were restored byte-for-byte.

The normal P4 release is app-only flashed and hash-verified on COM3, with
profiling disabled (2,160,688 bytes). It fits the installed `0x214000`-byte
partition. The final S3 release links at 1,858,416 bytes with its original CPU
port layout. The user confirmed game startup, graphics and sound on the installed
normal release. A local rebuild after the source commit is 2,160,704 bytes, also
within the installed partition, with profiling disabled. The upstream submodule
and managed dependencies are unchanged.

## Nestopia mapper callback paths (November 14, 2026)

Tournament Fighters on the COM3 P4 exposed an exclusion in the earlier tile
optimization: any cartridge PPU callback forced scalar execution. Eight live
300-frame baseline windows recorded 39.93 median emulated/submitted FPS,
39.24-40.56 FPS range, and 23,507 microseconds median execution time. Detailed
core profiling was disabled, so the zero `NES-CORE` counters in these captures
do not measure execution-path coverage. This is a live-game comparison, not
a deterministic input replay.
Both reported slow games identify as mapper 4 (MMC3). Contra identifies as
mapper 2 and provides a check of the earlier path without an A12 timer.

Complete callback tiles alone did not produce a useful Tournament Fighters
speedup. A subsequent partial-tile sprite attempt measured around 35 FPS and
was discarded. Detailed profiling put approximately 17-18 milliseconds of each
23-millisecond frame inside the PPU; audio integration/sampling was under one
millisecond.

Earlier whole-scheduler direct reads, a general A12 notification filter and a
scanline sprite cache were measured without a useful game speedup and discarded.

The retained implementation defers MMC3's per-instruction PPU synchronization
while an IRQ cannot occur. Bounds use IRQ enable/count state, the filter's hold
interval and the current background fetch pattern. Low-table fetches cannot
raise A12 before sprite fetching; repeated high-table edges remain rejected
throughout a background run when the hold interval exceeds eight dots and the
next edge is already blocked. IRQ clocks and delivery boundaries are retained.
CPU PPU/mapper accesses synchronize before register changes, and
deferral stops at scanline boundaries. Other timer unit types use the original
instruction hook.

An initial version delayed frame-end NMI scheduling until after the CPU's final
audio update. It matched video but changed audio filter state, so it was never
flashed. The scanline boundary and pre-render guards fix that ordering, and the
full video/audio/state comparison now passes.

Complete callback tiles retain their original fetches. Verified standard
accessors can additionally use direct reads with the known MMC3 IRQ-only
address callback; only A12 transitions need notification to that timer. Replacing
the address hook clears this permission. Other callbacks keep every notification.
With standard accessors and no arbitrary callback, eight-pixel composition
commits pixels and sprite-zero status after that tile's bus operations. These
callbacks cannot observe the intermediate writes; CPU access boundaries and the
special final tile keep their original handling. Empty sprite tiles use a
background-only loop.

ELF inspection found that marking the outer tile function for SRAM had left
compiler-generated inner functions in cached memory. Their P4 sections are now
explicit; S3 forces them inline into the SRAM parent to avoid a template section
conflict. P4 also places the CPU dispatcher, common handlers, addressing helpers
and small memory callbacks in executable SRAM. The machine and PPU working
screen still reside in internal SRAM on the tested P4; the larger RGB surface
can fall back to PSRAM.

Final profiling uses normal input and the 240x224 viewport, with frontend
counters enabled and detailed core scopes disabled. Startup/menu windows whose
converted/submitted counts differ are excluded. Captures are live gameplay,
not an identical-input replay; small differences between intermediate builds
are not established speedups.

| Game | 300-frame windows | Median emulated/submitted FPS | Range | Median execution |
|---|---:|---:|---:|---:|
| Tournament Fighters, previous speedup | 8 | 39.93 | 39.24-40.56 | 23,507 us |
| Tournament Fighters, mapper follow-up | 24 | 52.71 | 48.07-57.22 | 17,409 us |
| Super Mario Bros. 3, mapper follow-up | 12 | 50.76 | 49.33-52.51 | 17,991 us |
| Contra, mapper follow-up | 3 | 60.16 | 58.85-60.19 | 14,501 us |

Tournament Fighters' median FPS increased approximately 32%. Mario 3's earlier
profiling iteration measured about 36-37 FPS; that is not an untouched-release
baseline. The later eight-pixel iteration measured 49.46 FPS before the final
CPU/memory placement and background-loop changes. A short Sprite limit ON trial
did not establish locked 60 FPS. **Tournament Fighters and Mario 3 still fall
below 60 in heavy scenes.** No universal full-speed claim is made.

All callback installation sites in the pinned core were reviewed:

| Mechanism | Affected board implementations | Execution |
|---|---|---|
| A12 address IRQ timer | MMC3/derivatives, RAMBO-1, JY Company, Future Media, TF1201, Batlab SRRX, Dragon Ninja | MMC3 uses transition-only notifications with matching IRQ clocks; other units keep every fetch |
| Nametable address banking | Bandai Oeka Kids | Original address callback before the fetch |
| Custom CHR access | MMC2/MMC4, MMC5, JY Company, Waixing SH2, CNROM open bus | Original CHR accessor, including bank/latch side effects |
| Custom nametable access | MMC5 | Original nametable accessor |
| Visible/blank scanline hooks | MMC5, JY Company, Nanjing | Original scheduler hook outside the batched visible span |

The native differential suite now checks 57,600 PAL/NTSC frames across 15 real
mapper IDs and all 15 combinations of address, CHR, nametable and scanline
callbacks. Every video/audio fingerprint, final state, per-frame video digest,
and callback trace digest matches the original pinned core. Callbacks change
banks while recording their order, addresses and pixel-dot timestamps. A second
execution of the previous callback-tile implementation also matched all 600
state, trace and per-frame artifact files. The 262,144 scalar/batched/eight-pixel
comparisons cover 8-184-dot spans, clipping changes, private shift state
and clock wrap. The A12 scheduling unit checks 600,000 CPU instruction boundaries
with identical IRQ clocks and delivery boundaries for NTSC/PAL, hold 0/8/16,
delayed IRQs, register writes, irregular address bursts and both pattern layouts.
The video comparison renders two warm-up frames before measuring: upstream
leaves background shift bytes uninitialized at power-on. This avoids comparing
allocator-dependent pixels in the first NTSC visible frame. A second heap
allocation pattern produces identical post-boot fingerprints.
This checks the shared mechanisms; it does not establish compatibility or
full speed for every game and mapper register implementation.

Cartridge detection/factory functions are marked cold, preserving normal
optimization of runtime mapper handlers. Images are checked against the actual
installed `retro-core` partition at `0x2d0000`, capacity `0x214000`, rather than
the build's larger generic partition. The device partition table was read and
the existing emulator partition was backed up. Only the emulator application
was written; esptool verified its hash.
The final P4 release is 2,156,512 bytes; profiling strings are absent. The S3
N16R8 ILI9341 release also links (1,853,856 bytes). Only P4 hardware was measured.
After the final app-only flash, release serial captures reached NES startup and
the gameplay viewport without a panic. The upstream submodule is unchanged.

## Nestopia execution and presentation (November 13, 2026)

The COM3 device is an ESP32-P4 revision 1.3, built for
`esp32-p4-n16r32-st7796` at 400 MHz with 200 MHz HEX PSRAM. A Contra serial
capture with the original core recorded 27 steady 300-frame windows: median
46.34 emulated FPS and 7.72 submitted FPS, with 21,266 microseconds median
execution time. Observed emulation ranged from 39.33 to 52.52 FPS across game
scenes. These are live-game observations, not a deterministic input replay.

The retained implementation was measured again with per-core cycle scopes
disabled: 31 steady 300-frame Contra windows had a median of **58.92 emulated
FPS and 58.92 submitted FPS**, versus 46.34/7.72 originally. Median execution
time fell from 21,266 to 15,308 microseconds. Every steady window converted and
submitted all 300 frames. The measured range was 55.60-60.42 FPS: this is a
substantial improvement, but **a locked 60 FPS in every scene is not established**.
The current viewport is 240x224 on the 80 MHz SPI ST7796; larger scaled viewports
have different display bandwidth costs. Normal firmware disables all profiling.
The 2,177,680-byte P4 release was written only to the installed `retro-core`
partition at `0x2d0000` (capacity `0x214000`). Esptool verified the flash contents;
a 70-second release serial capture reached NES rendering without a panic.
Profiling/replay strings are absent from the release image. The device's
bootloader and partition table were preserved.
After benchmarking, the saved test ROM boot selection was cleared and startup
was set to Launcher. The diagnostic replay hook was removed from the source;
two subsequent resets loaded the launcher with the optimized emulator restored.

An independent RGB worker, a CPU callback cache, deferred pixel composition and
a paired RGB lookup were tested and discarded after slower or unchanged hardware
results. The ESP32-S3 N16R8 ILI9341 release also links successfully (1,871,808-byte
application), with its PPU loop/tile path in IRAM. Only the P4 is connected, so
there is no S3 hardware FPS claim.

The embedded port separates the large CPU callback map from hot state, requests
internal SRAM for the machine and PPU working screen, uses direct opcode
dispatch, and inlines the no-DMA path. Sprite X counters use dot deadlines to
avoid per-sprite counter writes at every pixel. Uninterrupted complete tile spans
batch sprite shifters, OAM clearing and completed evaluation. Standard PPU fetches
avoid indirect dispatch; cartridge callbacks used scalar execution in that
iteration. The mapper follow-up above removes this restriction. The PPU
loop, tile path and sprite evaluation phases use IRAM on S3/P4; the cold P4 FDS
BIOS uses external BSS to leave executable SRAM for these paths. Aligned RGB
conversion groups output stores. The original mixer, resampler,
filters, CPU instructions, PPU sprite shifters and bus timing remain in use.
The first memory/dispatch iteration alone did not materially improve Contra;
the complete port also includes the sprite and presentation changes.

Nestopia's automatic presentation policy now follows the asynchronous display
queue. Unlike Nofrendo's scanline renderer, skipping RGB output in Nestopia
does not avoid its PPU simulation. Adaptive skip increasing to five therefore
removed five of every six presentations while leaving most of the work.
Manual frameskip and other emulators' adaptive policies remain available.
The frontend uses one source surface on asynchronous display targets and
converts the completed screen after audio submission when the display is free.
The display borrows this surface until consumption completes, eliminating an
extra RGB frame copy. P4 PPA/PIE rendering and
the existing display/audio task affinities are retained.

Native differential validation compares the original pinned core with the
prepared port: 7,680 PAL/NTSC stress frames have identical complete video/audio
fingerprints and identical final state bytes. The generated ROMs exercise
backgrounds, sprites, emphasis, NMI, OAM/DMC DMA, controllers, state reloads,
all base audio channels, rendering toggles during pixels and sprite fetches,
and crowded limited/unlimited sprites. Another 131,072 randomized cases compare
the actual scalar and batched sprite code over 8-184 dots, including clock wrap,
changing clipping and priority. OAM latch-read checksums and all five decoder
presets also match upstream.
Generated NROM, UxROM, CNROM and MMC3 programs cover PRG/CHR bank changes and
MMC3 IRQ state, including the scalar path used for cartridge PPU callbacks.
The unfiltered RGB conversion matches upstream in 256 additional checks with
16/32-bit output, different alignments, row padding and buffer guards.
Another 2,400 frames check audio counts/buffer guards, ZIP/plain loading and
persistence. The runner enables assertions explicitly when using Zig.

Additional checks passed for manual/automatic frameskip, saved emulator
options, display snapshot ownership, 240 renderer cases, 63 audio producer
schedules, and Nofrendo's timing/sprite regression suite. Build-local core
preparation leaves the pinned submodule unchanged and fails if source anchors
change. See `retro-core/components/nestopia/README.md` for profiling and
differential-test commands.

## Additional hot-path fixes (November 10, 2026)

- The I2S producer now notifies the writer only when the queue crosses from
  less than one DMA block to at least one block. The writer already drains
  complete blocks until none remain. This avoids waking a priority-9 task for
  sub-block scanline audio, without changing the queue capacity, sample clock,
  backpressure or DMA block size. Notification eligibility is computed under
  the existing queue lock. The notification remains pending if the writer has
  not yet entered its wait. Shutdown still sends an unconditional wakeup.
  In the reverse direction, the writer signals queue space only after draining
  a previously full queue, which is the only condition that blocks a producer.
  This also avoids stale space signals and redundant semaphore calls.
- The software display path now converts little-endian RGB565 palettes to SPI
  byte order once per frame (256 entries), preserving a plain lookup in the
  pixel loop. Previously those palettes had incorrect colors whenever PPA was
  unavailable or bypassed. Conversion uses a 512-byte temporary palette on the
  display task's stack; the task's stack allocation remains 4 KiB.
- fMSX keeps its frame timestamp in 64 bits, matching the system timer. This
  avoids truncating absolute microsecond timestamps at long uptimes and signed
  overflow when accounting for audio-queue waits near the 32-bit boundary.
- GBA's initial backup-signature search uses `memchr` to find candidate first
  bytes before calling `memcmp`. The old path compared at every ROM byte for
  each signature. Byte-aligned and unaligned matches are both preserved;
  backup-type precedence, ROM preload size and paging are unchanged.

New host checks exercise 126 producer schedules (including concurrent drain
before notification, ring wrap, full-queue backpressure and stop), 240 renderer
cases across software/PPA/fallback and both palette byte orders, 10000 MSX
frames across 32-bit boundaries and a 24-hour uptime, and 209254 signature
cases against the original bytewise search. With 8192 single-sample submissions
and 192-frame DMA blocks, the producer test observes 42 notifications instead
of the previous 8192. This is a scheduler-call count, not a measured device
speedup. The new tests run in CI and release validation.

Validation for these additional changes: nine packaging/release unit tests and
the existing frame ownership, frameskip, audio conversion and DMA checks passed.
ESP-IDF 5.5.5 app builds passed for `retro-core` and `fmsx` on S3 N16R8/ILI9341,
and `fmsx` and `gbsp` on P4 N16R32/ST7796. The generated renderer function stack
frames are 688 bytes on S3 and 704 bytes on P4; these are individual function
frames, not measurements of total task stack use. No device was flashed and no
new on-device load-time, FPS or scheduling-latency measurements were made.

## Loading and scheduling follow-up (November 10, 2026)

The four N16R8 defaults now restore flash execution: `SPIRAM_XIP_FROM_PSRAM`,
`SPIRAM_FETCH_INSTRUCTIONS` and `SPIRAM_RODATA` are disabled. The recent XiP
default copies each application's code and constants at boot, including every
launcher-to-emulator switch. This is separate from loading a ROM from SD.
Restoring the previous policy removes that boot copy and leaves more PSRAM for
ROMs and framebuffers. It may trade away instruction-fetch performance; no S3
before/after hardware timings are available. N8R2 already used flash execution.
P4 keeps XiP: its faster memory interface and larger RAM budget are different,
and its existing PPA/PIE/JIT paths are retained.

Shared `rg_storage_read_at()` now seeks only at entry and after a failed chunk
is reopened. Successful 16 KiB chunks stay sequential, preserving libc buffering
and avoiding redundant FatFs seeks. Absolute-offset semantics, bounded transfers,
short-read detection and sticky-error recovery are preserved. Fault injection
covers a failure after a successful first chunk and a subsequent random read.

Other storage limits found during the review:

- S3/P4 SDSPI starts at at most 10 MHz. A failed data command enables
  single-sector reads until remount and may reduce the clock repeatedly, down to
  1 MHz. A mount recovered at probing speed also stays slow. These protective
  paths can dominate ROM load time; inspect the SD recovery/clock messages
  before attributing a slow load to PSRAM.
- The explicit SD formatter chooses 512-byte clusters. FatFs cannot combine
  file data across cluster boundaries into one contiguous disk read, so large
  files on such cards have more command/FAT overhead. This change does not
  reformat existing media or alter that storage contract.
- IDF 5.5.5's `SDSPI_HOST_DEFAULT()` already selects 16-sector bounce-buffer
  chunks for non-DMA destinations. Setting that field again is unnecessary.
- GBA eagerly fills its ROM cache (up to 24 MiB on P4, 4 MiB on S3, subject to
  free memory). Reducing this preload moves SD page misses into gameplay.
  Keep the larger cache for smoothness; startup and sustained FPS are separate
  measurements. Large compressed GBA games also incur unpacking/cache-file I/O.

### Emulator and task paths reviewed

| Application / emulators | Timing and execution path | Decision |
|---|---|---|
| retro-core: NES | scanline audio, native refresh timing, bounded audio submission | retain existing timing and sprite optimizations |
| retro-core: GB/GBC, SMS/GG/Coleco, SNES | per-frame emulation, audio backpressure, adaptive presentation skipping | retain native simulation/audio rate and stable frame ownership |
| retro-core: PC Engine | timed vsync plus dedicated PSG task on audio core | retain separate synthesis; needs hardware latency profiling before moving it |
| retro-core: Game & Watch / Lynx | frontend/core timing and shared display/audio | covered by shared loader and renderer changes; game benchmarks remain needed |
| gwenesis: Mega Drive | incremental FM/PSG audio and nonblocking presentation | retain CPU overlap and frame skipping |
| fmsx: MSX | core refresh/UPeriod and batched stereo audio | retain core-specific scheduling |
| prboom-go: Doom | game tic clock, asynchronous mixer/output and display ownership | retain independent simulation/render clocks |
| retro-legacy: Atari 7800 / Spectrum | core step, audio-paced producer and display availability | retain presentation skipping without skipping audio |
| gbsp: GBA | Xtensa LX7 on S3 and RV32 on P4, with interpreter fallback and ROM paging | retain executable-cache publication and ROM reserve |

Emulator main tasks use CPU0; display/SPI completion and audio workers use
CPU1. Audio priority 9 exceeds SPI reclamation 7 and rendering 6; input is 6,
system monitor 5, main 1. The PC Engine synthesis worker is priority 8. These
workers block on queues/DMA, allowing the main task to execute. Raising main
above device service tasks can increase underruns and queue stalls. Launcher
dual-core media builds have their own topology and must be assessed separately.
There is no hardware benchmark evidence here that reversing these affinities
improves emulator throughput.

### Hardware opportunities and limits

S3 is a dual-core **Xtensa LX7**, whereas P4's application cores are **RISC-V**.
S3 SIMD requires S3-specific kernels; the P4 PIE assembly cannot be reused on
it. P4 already dispatches RGB565 conversion through PIE and scale/rotation
through PPA with software fallback and explicit buffer/cache handling.
PPA accelerates scale/rotate/mirror, blending and fill; hardware JPEG assists
compressed images, not raw emulator pixels. Camera ISP, CSI, H.264 and neural
image inference do not accelerate console instruction emulation or an SPI LCD.
AI upscaling would add work and memory traffic and needs its own measured budget.
The LP core is not another application core for these FreeRTOS emulator tasks.

PPA, CPU frame snapshots, JIT and instruction/data fetches can compete for PSRAM
bandwidth. Keep frequently accessed state and DMA bookkeeping internal where
memory permits; measure cache changes instead of maximizing every cache or
allocating all RAM. SPI panel payload ceilings below remain binding even if
emulation reaches full speed. Aim for native game speed, bounded audio latency
and consistent presentation deadlines, rather than forcing busy loops to show
100% utilization.

Primary references: [S3 speed and task placement](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32s3/api-guides/performance/speed.html),
[S3 external RAM and XiP](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32s3/api-guides/external-ram.html),
[P4 PPA and memory contention](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/ppa.html),
[P4 datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-p4_datasheet_en.pdf).

Host fault, timing and renderer tests validate functional behavior, not device
load time, FPS, cache contention, electrical stability or actual RTOS deadlines.
An A/B run on each board with the same SD card, ROM, save state and settings is
still required before claiming a measured speedup or optimal affinity.

Follow-up host validation passed: storage fault injection (including the new
sequential/reopen cases), 120 renderer cases, frame snapshot ownership, PPA
geometry/conversion dispatch, 150 audio FIFO/DMA scenarios, exhaustive int16
gain/mute/ramp checks, 32 NES timing scenarios and 262144 sprite cases,
Auto/Manual frameskip checks, and all eight release tests. Storage tests now
support Windows directory APIs and explicitly keep C assertions enabled.
ESP-IDF 5.5.5 app builds passed for `retro-core` on N16R8/ILI9341
(1,181,200 bytes) and `fmsx` on P4 N16R32/ST7796. The generated S3 config
confirms all three XiP/code/rodata relocation options are disabled. These are
representative app builds, not complete release images or every board variant.
No device was flashed and no new on-device performance measurements were made.

## P4 changes reviewed for S3 (November 2026)

The N16R8 ILI9341, ST7796, ST7789 and ST7789V2 targets enable PSRAM
frame snapshots (`RG_DISPLAY_ASYNC_FRAMES`). The earlier S3 XiP default is
reverted in the follow-up above.
Snapshots let emulation continue while the display task reads a stable copy;
they cost an extra source framebuffer in PSRAM. XiP copies flash instructions
and rodata to octal PSRAM at boot. These changes require hardware benchmarking
before claiming a speed improvement.

N8R2 retains its smaller memory configuration: copying app code/data and adding
another framebuffer would compete with ROM loading in its 2 MiB quad PSRAM.
Both memory variants already use the recent shared bulk frame-copy path,
software JPEG fallback fixes, display wakeups, audio optimizations and quiet
release logging. P4 PPA scaling, PIE assembly, hardware JPEG, RV32 JIT and
ESP-Hosted companion settings cannot be transferred to S3 as board options.
S3 continues to use its native Wi-Fi and software scaling/JPEG paths.

Both S3 memory variants also drop obsolete defaults for the bootloader and
FreeRTOS mutex checks. IDF 5.5 derives those values. The image header flash-mode
string is corrected to `dio`, as required by IDF for booting QIO flash; the
`CONFIG_ESPTOOLPY_FLASHMODE_QIO` selection still enables QIO at runtime. This
prevents the build tool repeatedly deleting valid builds because generated
SDK settings disagree with those legacy defaults.

N16R8 includes GBA with a separate 2 MiB app partition. The app opts out of
firmware XiP to preserve PSRAM for its ROM cache and Xtensa JIT. N8R2 has neither
flash space for that additional partition nor sufficient PSRAM for this port's
runtime reserve. See [GBA setup and limitations](gbsp/README.md).

Validation: ESP-IDF 5.5.5 built GBA for all four N16R8 display variants
(approximately 948 KB each, within the 2 MiB partition) and the ILI9341
launcher with XiP enabled (1,546,560 bytes, within its 0x1C0000 partition).
Eight release tests, 120 host renderer cases and the frame-ownership harness
passed. No S3 device boot, game compatibility or FPS measurement was performed.

Scope: N16R8 and N8R2 target definitions, shared display/audio drivers, emulator
frontends and compiler options. These are source-level findings; no physical board
or game benchmark was available. Do not interpret build/test success as measured
FPS, audio underrun, power, or wiring validation.

## Existing hardware configuration

Both variants already select dual-core operation, 240 MHz CPU, QIO flash at
80 MHz, and PSRAM at 80 MHz. N16R8 selects 16 MB flash and octal PSRAM (8 MB);
N8R2 selects 8 MB flash and quad PSRAM (2 MB). They have the same CPU capability;
extra memory does not itself raise emulator execution speed. Their different
PSRAM interfaces can affect bandwidth and cache-miss costs, so benchmark both
variants independently. Most emulation
cores already explicitly use -O2 or -O3, independently of the SDK's -Os default.

Emulation runs on core 0. Display and audio helpers run on core 1. Audio has a
higher task priority than display, a bounded internal-RAM software queue, and
8 DMA buffers of 192 stereo frames. At 32 kHz the software queue holds 48 ms
and DMA holds another 48 ms. These are capacity figures, not measured latency.
Reducing the queues needs an underrun/latency measurement on demanding games.

## Changes

- Display source-buffer release wakes blocked callers through a FreeRTOS event
  group. Previously `rg_display_sync(true)` polled with a minimum one-tick sleep;
  the configured 100 Hz tick could delay detecting completion by almost 10 ms.
  Nonblocking checks and source-buffer ownership rules are preserved. Completion
  means the renderer has finished reading the source, not that the LCD has scanned
  out the frame. SPI still uses its independent DMA staging buffers.
- Native-width RGB565 BE rows copy directly into DMA staging buffers, avoiding
  per-pixel map loads. Native-width indexed and RGB565 LE rows also bypass the
  x map. Scaled rows retain their existing mapping. Partial updates and
  repeated-row handling remain active.
- At full volume external I2S output sends the consumer's samples directly to
  the legacy driver's DMA write. It avoids a second stack-buffer copy and redundant
  sample gain operations. Other volume levels keep the original integer rounding;
  short writes and errors still propagate.
- SPI transaction descriptors explicitly allocate internal RAM, avoiding PSRAM
  access from the completion ISR. The SPI bus transfer limit explicitly matches
  the allocated staging buffer length. On S3 with IDF 5.5+, the SPI completion
  interrupt also runs on the configured display core instead of inheriting
  the emulator core that initializes the bus.
- Mega Drive and Doom frontend components now explicitly use -O2, matching the
  other emulator frontends. Their emulation cores already specify optimization.

## Display bandwidth limit

For RGB565 over single-lane SPI, payload-only maximum FPS is
`SPI_clock / (width * height * 16)`. Command transfers, interrupt/queue overhead,
scaling, checksums, and LCD timing lower actual full-screen throughput.

| Panel target | Configured SPI | Pixels sent for a full screen | Payload ceiling |
|---|---:|---:|---:|
| ILI9341 | 40 MHz | 320 x 240 | 32.55 FPS |
| ST7789 | 80 MHz | 320 x 240 | 65.10 FPS |
| ST7789V2 | 80 MHz | 300 x 240 | 69.44 FPS |
| ST7796 | 80 MHz | 480 x 320 | 32.55 FPS |

Partial updates can exceed these full-screen rates when much of the image is
unchanged. A 60 Hz emulation rate does not imply 60 complete LCD updates per
second. Forcing 100% CPU use cannot remove this bus limit, and would waste power
when the game is already keeping its intended timing. Keep audio and simulation
at their native rate while allowing automatic display frame skipping under load.

## Wiring review

The eight N16R8/N8R2 display variants use the following bus assignments:

| Function | GPIOs |
|---|---|
| LCD SPI2 | MOSI 13, CLK 14, CS 10, DC 11, reset 12, backlight 21 |
| SD SPI3 | MISO 39, MOSI 41, CLK 40, CS 42 |
| Shared I2S | BCLK 5, WS 4, DATA 6 |
| Audio output enables | speaker 9, headphones 46 |
| Battery ADC | 1 |
| USB | native USB pins 19/20 |

LCD and SD use separate SPI hosts. No assigned external peripheral uses the
N16R8's octal-memory pins 33-37. GPIO3 (Down), GPIO45 (A), and GPIO46 (headphone
enable) are strapping pins: verify external pulls, attached DAC modules, and
button states during reset against the module datasheet. Firmware cannot repair
an incorrect electrical strap. Keep LCD clock/data wiring short, use a solid
ground return and local decoupling, and verify signal integrity before increasing
any clock. Physical wiring, supply stability, amplifier loading, and panel
revision cannot be established from the target files alone.

## Verification and next measurements

Local ESP-IDF 5.5.5 app builds passed for all five emulator applications
(`retro-core`, `prboom-go`, `gwenesis`, `fmsx`, `retro-legacy`) on
N16R8/ILI9341, and for `retro-core` on N8R2/ST7796. These are app builds against
the build tool's temporary 3 MB partition, not a complete release image or a
validation of every display variant's full-image layout. No device was flashed.
The two new host tests also run in CI and release validation.

Host checks:

```sh
python tools/test_display_render.py --cc cc
python tools/test_i2s_gain.py --cc cc
python tools/test_audio_dma.py --cc cc
python tools/test_frameskip.py --cc cc
python tools/test_nes_timing.py --cc cc
```

The rendering check exercises the actual production function for native/scaled
BE/LE/indexed surfaces, padded strides, offsets, repeated rows, and unchanged
frames. The gain check exhausts all int16 values at every volume from 0 to 100,
all three external routes and mute states, and tests short/error DMA writes.
The DMA check exercises FIFO order, ring wrap, and complete-buffer batching.
These tests do not verify physical DMA deadlines or FreeRTOS wakeup latency.

On each board, compare identical game/save-state/settings scenes before and after:
emulation FPS, displayed full/partial frames, display busy/block time, audio write
errors and underruns, and free/largest internal heap block. Include NES scrolling,
SNES audio-heavy games, Mega Drive FM-heavy games, and large ROM loads on N8R2.
Check menu entry, save/load, speed changes, mute and headphone routing. Run for
at least 10 minutes per demanding scene with the normal controller attached.
Cache-size changes, further IRAM placement, higher clocks, SIMD kernels, and
smaller audio queues need these measurements and RAM/partition checks before
being made defaults.

References: [ESP-IDF speed optimization](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/api-guides/performance/speed.html),
[SPI driver](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32s3/api-reference/peripherals/spi_master.html),
[hardware schematic checklist](https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32s3/schematic-checklist.html).
