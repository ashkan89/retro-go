# PlayStation on Retro-Go

The `psx` app ships in the default ESP32-P4 N16R32 and P4X N16R32 firmware. It runs PCSX ReARMed with the RV32 recompiler and UNAI renderer from the local ESP32_P4_Launcher port. The launcher shows Sony PlayStation when it finds the `psx` partition.

## Setup

1. Copy disc images into `/roms/psx/` on the SD card. The browser accepts `.cue`, `.chd`, `.pbp`, `.m3u`, `.iso`, `.img`, `.bin` and `.mdf`. Keep the tracks beside their CUE file and launch the CUE for multi-track games. CHD keeps the tracks in a single file.
2. For a multi-disc title, put one relative filename per line in an M3U playlist. Launch the playlist and use **Options → Emulator options → Disc** to change discs. The playlist shares one memory card and set of save slots.
3. For a real BIOS, copy a 512 KiB dump into `/retro-go/bios/psx/`. PCSX looks for `scph5500.bin`, `scph5501.bin`, `scph5502.bin`, `psxonpsp660.bin`, `scph101.bin`, `scph7001.bin` and `scph1001.bin`. It uses its built-in HLE BIOS when no suitable dump is available.

Retro-Go stores the first memory card in `/retro-go/saves/psx/` as the game filename plus `.sram`. It checks for changes every five seconds and when opening a menu or exiting. The normal game menu handles save states, screenshots, reset and resume.

With a real BIOS, a fresh launch or **Reset** runs the Sony startup and PlayStation disc screens. The second screen needs the disc's original system area, including the logo data in sectors 5–11. HLE starts the game directly. Resuming a save state restores the saved point. For a disc that stalls during the BIOS sequence, enable **Options → Emulator options → Fast boot** and reset. This setting applies to the PSX app. [PlayStation disc format](https://psx-spx.consoledev.net/cdromformat/#system-area-prior-to-volume-descriptors)

## Controls

The two digital pads use Retro-Go's player assignments and game mappings. A is Circle, B is Cross, X is Triangle and Y is Square. L and R are L1 and R1. Hold Select with L or R for L2 or R2. On a two-button board, use **Options → Game controls** to map the other buttons or connect a gamepad.

## Build

Use the repository's ESP-IDF 5.5.5 setup. Build a full image to add the new partition to an existing installation.

```sh
python rg_tool.py --target esp32-p4-n16r32-st7796 release
python rg_tool.py --target esp32-p4x-n16r32-st7796 release
```

Use the target matching your board and display. For an existing firmware layout with a PS1 partition, `build psx` builds the app alone.

The main task runs the RV32 recompiler with a 4 MiB executable PSRAM cache. The GPU runs on core 1. Each target builds its own PIE instruction encoding. The core checks the recompiler and optimized kernels at startup and has interpreter and C fallbacks. The frontend sends 44.1 kHz stereo to Retro-Go and uses the game's PAL or NTSC rate.

**Auto frameskip** starts at 0 and adjusts between 0 and 5. The FPS overlay shows the current interval. A level of 1 allows one skipped render per drawn frame. The controller measures work over complete render cycles, excluding time spent waiting for audio queue space. Sustained overload raises the interval sooner when less than two frames of audio remain. Three windows with enough headroom lower it one step. A single long disc read cannot raise the level by itself. Manual mode uses the chosen interval, with 0 disabling frameskip. Games that draw directly into the visible area can require every render.

## Frame rate on P4 and P4X

The target is one emulated frame every 16.67 ms at 60 Hz NTSC or 20 ms at 50 Hz PAL. Some games use fractional timing or draw a new image only every second or third refresh. A missed LCD update and an emulation slowdown have different causes.

| Target | CPU and PSRAM | PSX execution |
| --- | --- | --- |
| P4 rev 1.x | 360 MHz rated, 400 MHz with the repository's qualified-board override. 200 MHz HEX PSRAM. | Legacy PIE encoding and scalar substitutes for Zb instructions. |
| P4X rev 3.1+ | 400 MHz, 250 MHz HEX PSRAM. | Revised PIE encoding and native Zba, Zbb and Zbs. |

Both use two HP cores, 128 KiB of L2 with 64-byte lines in these builds, and executable PSRAM. The CPU runs the recompiler, GTE, SPU and synchronous disc reads. The second core renders UNAI commands. Scanout waits for rendering that overlaps the displayed VRAM. The PSX frontend alternates two RGB565 buffers in the existing video allocation and skips a presentation if the LCD still owns the previous buffer.

Espressif describes the revised SIMD, DMA, PPA, memory mapping and peripheral changes in its revision guide. The pre-v3 400 MHz override requires additional chip qualification. [Revision guide](https://documentation.espressif.com/esp32-p4-chip-revision-v3.x_user_guide_en.pdf) · [Datasheet](https://documentation.espressif.com/esp32-p4_datasheet_en.pdf) · [ESP-IDF clock and cache settings](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32p4/api-reference/kconfig-reference.html)

### Display scaling

Choose **Filter → Both** with **Scaling → Fit** or **Full** for PPA bilinear scaling. Retro-Go selects a viewport the hardware can produce in 1/16 steps. For 512- and 640-pixel PSX modes, the display task receives the full horizontal RGB565 grid and uses a logical width of 320 for layout and screenshots. The GPU still selects alternate rows for interlaced modes. The PPA can reduce these wider frames to 320 pixels even with **Scaling → Off**. Unsupported geometry and failed transfers use the software renderer. [ESP-IDF PPA driver](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/ppa.html)

The ST7796 SPI target defaults to centered native output when the game fits. A native 320×240 frame goes straight to RGB565 byte packing and SPI DMA. At 80 MHz, 480×320 RGB565 takes at least 30.72 ms per update (32.55 FPS). A 320×240 image takes 15.36 ms, leaving only 1.31 ms for overhead at 60 Hz. These are wire-time limits. Actual LCD speed depends on the negotiated clock and transfer overhead.

The debug menu shows **Source res**, **Scaled res**, **PPA transfers** and **PPA fallbacks**. The counts are cumulative. On parallel i80 panels, the PPA can also rotate and mirror frames into panel scan order. The profiling log reports `ppa_transfers`, `ppa_fallbacks` and `ppa_us` per measurement window. A native SPI frame that needs no scaling leaves both counts unchanged.

Build a profiling app for the matching target using `python rg_tool.py --target esp32-p4-n16r32-st7796 --perf-profile profiling build psx`. For P4X use `esp32-p4x-n16r32-st7796`. Compare the same scene at normal speed with frameskip disabled. The serial log reports five-second windows.

- In `RG-PERF`, divide `frames` and `completed` by elapsed seconds for emulated and displayed rates. Compare `raster` with `submitted` to identify skipped presentations. Check `p99`, `misses`, `gaps` and `lcd_bytes` for stalls.
- In `RG-STAGE`, `guest` includes the entire core call. `ppu` measures GPU command execution on core 1, `wait` includes waits for the GPU worker and audio queue, `video` measures scanout, `apu` measures SPU work, `jit` measures code publication and `storage` includes sector reads and decompression. These timings overlap. Divide cycles by CPU MHz and frame count for microseconds per frame. Use `wait_us` in `RG-PERF` to identify audio backpressure.

## Source

The port uses midworld's pcsx-esp32 revision `dd84609` with PCSX ReARMed revision `8b6c163575e6ce9a0537553e0d4ed4225315955e`, from `ESP32_P4_Launcher/apps/psx`. See the [license](components/pcsx/COPYING) and [third-party notices](components/pcsx/THIRD_PARTY_NOTICES.md) for the core, UNAI, libchdr and codecs.
