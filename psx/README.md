# PlayStation on Retro-Go

The `psx` app ships in the default ESP32-P4 N16R32 and P4X N16R32 firmware. It runs PCSX ReARMed with the RV32 recompiler and UNAI renderer from the local ESP32_P4_Launcher port. The launcher shows Sony PlayStation when it finds the `psx` partition.

## Setup

1. Copy disc images into `/roms/psx/` on the SD card. The browser accepts `.cue`, `.chd`, `.pbp`, `.m3u`, `.iso`, `.img`, `.bin` and `.mdf`. Keep the tracks beside their CUE file and launch the CUE for multi-track games. CHD keeps the tracks in a single file.
2. For a multi-disc title, put one relative filename per line in an M3U playlist. Launch the playlist and use **Options → Emulator options → Disc** to change discs. The playlist shares one memory card and set of save slots.
3. For a real BIOS, copy a 512 KiB dump into `/retro-go/bios/psx/`. PCSX looks for `scph5500.bin`, `scph5501.bin`, `scph5502.bin`, `psxonpsp660.bin`, `scph101.bin`, `scph7001.bin` and `scph1001.bin`. It uses its built-in HLE BIOS when no suitable dump is available.

Retro-Go stores the first memory card in `/retro-go/saves/psx/` as the game filename plus `.sram`. It checks for changes every five seconds and when opening a menu or exiting. The normal game menu handles save states, screenshots, reset and resume.

## Controls

The two digital pads use Retro-Go's player assignments and game mappings. A is Circle, B is Cross, X is Triangle and Y is Square. L and R are L1 and R1. Hold Select with L or R for L2 or R2. On a two-button board, use **Options → Game controls** to map the other buttons or connect a gamepad.

## Build

Use the repository's ESP-IDF 5.5.5 setup. Build a full image to add the new partition to an existing installation.

```sh
python rg_tool.py --target esp32-p4-n16r32-st7796 release
python rg_tool.py --target esp32-p4x-n16r32-st7796 release
```

Use the target matching your board and display. For an existing firmware layout with a PS1 partition, `build psx` builds the app alone.

The main task runs the RV32 recompiler with a 4 MiB executable PSRAM cache. The GPU runs on core 1. Each target builds its own PIE instruction encoding. The core checks the recompiler and optimized kernels at startup and has interpreter and C fallbacks. The frontend sends 44.1 kHz stereo to Retro-Go and uses the game's PAL or NTSC rate. Auto frameskip responds to late frames and low audio reserves.

## Source

The port uses midworld's pcsx-esp32 revision `dd84609` with PCSX ReARMed revision `8b6c163575e6ce9a0537553e0d4ed4225315955e`, from `ESP32_P4_Launcher/apps/psx`. See the [license](components/pcsx/COPYING) and [third-party notices](components/pcsx/THIRD_PARTY_NOTICES.md) for the core, UNAI, libchdr and codecs.
