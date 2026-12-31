# Retro-Go

![Retro-Go wordmark and a pixel-art handheld displaying a mountain sunset](assets/retro-go-hero.png)

Retro-Go turns an ESP32 handheld into a game console, music player and local file manager. Browse games on a microSD card, resume from a save slot, and manage the library from a phone or computer on the same network.

**PlayStation** runs on ESP32-P4 and P4X. **Game Boy Advance** runs on those boards and the 16 MB ESP32-S3. The launcher shows the systems installed in your firmware.

[Releases](https://github.com/ashkan89/retro-go/releases) · [Installation](#installation) · [Boards](#boards) · [Game formats](#games-and-bios-files) · [Controls](#launcher-and-controls) · [Media player](#media-player) · [Web manager](#web-manager) · [Build from source](#build-from-source)

## Screenshots

| System carousel | Game library |
| --- | --- |
| ![Sony PlayStation in the default theme](assets/screenshots/launcher-carousel.png) | ![PlayStation library with a selected CHD image](assets/screenshots/launcher-list.png) |

These 480×320 screens and the player below use Retro-Go's drawing code on a host framebuffer with sample titles. The web screenshot uses the embedded page with sample device data.

## Installation

1. Match the **board, flash size, PSRAM, chip revision and display** to the target in [the release list](tools/release-targets.json). For a new installation, get the complete image for that target from [Releases](https://github.com/ashkan89/retro-go/releases).
2. Extract `sdcard_structure.zip` at the SD card root. Merge its folders with your existing files. This installs the themes and creates the game, save and BIOS folders.
3. Copy games into `/roms/<system>/` using the [folder table](#games-and-bios-files). Put music in `/media/`.
4. Flash the matching firmware, insert the SD card and start the launcher. After adding games, use **Menu → Scan Game List** if the list needs refreshing.

For a first USB installation on a modern board, write the full `.img` at address `0x0`. Replace the filename and port with yours.

```sh
esptool.py --port COM3 write_flash --flash_size detect 0x0 retro-go_<version>_<target>.img
```

The [build guide](BUILDING.md) covers serial setup and the [board guides](#boards) describe boot and USB connections. Adding a new emulator partition requires a full image. A single app update requires a matching installed partition.

**ODROID-GO** uses a `.fw` file in `/odroid/firmware/`. Hold **B** at power-on to open its installer. **MyRetroGameCase G32** uses `/espgbc/firmware/` and **Menu** at power-on.

### SD card layout

```text
/
├── roms/
│   ├── nes/
│   ├── gba/
│   └── psx/
├── romart/
├── media/
└── retro-go/
    ├── bios/
    ├── borders/
    ├── cache/
    ├── config/
    ├── firmware/
    ├── saves/
    └── themes/
```

On supported boards, **Options → SdCard Manager → Install data** installs release assets on an existing card. **Prepare SD card** formats the card and downloads the matching release archive. Back up games, saves and settings before using that option.

## Boards

| Target family | Hardware | Game Boy Advance | PlayStation |
| --- | --- | --- | --- |
| `esp32-p4-n16r32-` | P4 v1.x, 16 MB flash, 32 MB PSRAM, external ESP32-WROOM-32D radio | RV32 JIT | RV32 JIT |
| `esp32-p4x-n16r32-` | P4 rev 3.1 or later, 16 MB flash, 32 MB PSRAM, onboard ESP32-C61 | RV32 JIT | RV32 JIT |
| `esp32-s3-n16r8-` | S3, 16 MB flash, 8 MB octal PSRAM | Xtensa LX7 JIT | — |
| `esp32-s3-n8r2-` | S3, 8 MB flash, 2 MB quad PSRAM | — | — |

Select the display suffix for your panel. The [release matrix](tools/release-targets.json) lists all 20 combinations.

| Display suffix | Resolution | Families |
| --- | --- | --- |
| `ili9341`, `st7789` | 320×240 | P4, P4X, S3 |
| `st7789v2` | 300×240, 280×240 visible | P4, P4X, S3 |
| `st7796` | 480×320 | P4, P4X, S3 |
| `st7796s`, `ili9488` | 480×320 | P4, P4X |

- **P4 v1.x** uses the project's 400 MHz clock patch. See the [ST7796 board guide](components/retro-go/targets/esp32-p4-n16r32-st7796/docs/README.md) and [ILI9488 wiring](components/retro-go/targets/esp32-p4-n16r32-ili9488/docs/README.md).
- **P4X** uses the v3 instruction set. See the [Wireless-Tag WT9932P4C61-TINY guide](components/retro-go/targets/wt9932p4c61-tiny/README.md).
- **S3** uses separate SPI buses for the display and microSD. See the [S3 wiring guide](docs/ESP32-S3.md).
- **Other devices** include ODROID-GO, MRGC-G32 and community targets. Check the [device list](components/retro-go/README.md) for board-specific support.

### ESP32-S3 N16R8 / N8R2 (DIY builds)

The [wiring diagram and GPIO table](docs/ESP32-S3.md#wiring-diagram) cover the display, microSD, controls, I2S, battery measurement, status LED and vibration motor. Both memory variants use the same pin assignments. The smaller N8R2 uses a reduced memory profile and Nofrendo for NES.

### Headphone jack (optional)

The [S3 headphone circuit](docs/ESP32-S3.md#headphone-jack-optional) uses a separate PCM5102A stereo DAC sharing the I2S bus with the speaker amplifier. Select **Options → Audio out → Headphones** on boards without jack detection. Speaker and headphone volumes are remembered separately. See [audio routing](AUDIO.md), [battery measurement](BATTERY.md) and the [ODROID-GO audio HAT](https://github.com/backofficeshow/odroid-go-audio-hat).

## Games and BIOS files

The folder names below are relative to `/roms/`. ZIP support depends on available memory. Put a single game in each ZIP.

| System | Folder | Extensions | Firmware app |
| --- | --- | --- | --- |
| NES, Famicom, FDS, NSF | `nes` | nes, fc, fds, nsf, zip | retro-core |
| Super Nintendo | `snes` | smc, sfc, zip | retro-core |
| Game Boy | `gb` | gb, gbc, zip | retro-core |
| Game Boy Color | `gbc` | gbc, gb, zip | retro-core |
| Game Boy Advance | `gba` | gba, zip | gbsp |
| Game & Watch | `gw` | gw | retro-core |
| Master System | `sms` | sms, sg, zip | retro-core |
| Game Gear | `gg` | gg, zip | retro-core |
| Mega Drive / Genesis | `md` | md, gen, bin, zip | gwenesis |
| ColecoVision | `col` | col, rom, zip | retro-core |
| PC Engine | `pce` | pce, zip | retro-core |
| Atari Lynx | `lnx` | lnx, zip | retro-core |
| Atari 2600 | `a26` | a26, bin | retro-legacy |
| Atari 7800 | `a78` | a78 | retro-legacy |
| ZX Spectrum 48K | `spectrum` | sna, z80 | retro-legacy |
| DOOM | `doom` | wad, zip | prboom-go |
| MSX | `msx` | rom, mx1, mx2, dsk | fmsx |
| Sony PlayStation | `psx` | cue, chd, m3u, pbp, iso, img, bin, mdf | psx |

**NES** uses Nestopia on P4, P4X and 16 MB S3 builds. Nofrendo is the default on 8 MB S3 and other targets. Features include PAL support, palettes, FDS and NSF playback. **Game Boy** supports color palettes, real-time clock settings and battery-backed saves. Use [LCD-Game-Shrinker](https://github.com/bzhxx/LCD-Game-Shrinker) to prepare Game & Watch files. The [legacy systems guide](retro-legacy/README.md) covers Atari and Spectrum.

### PlayStation

Keep all tracks together and launch the `.cue` for a multi-track disc. A CHD keeps the tracks in one file. For multi-disc games, list one relative disc filename per line in an M3U playlist. Open the playlist and switch discs through **Options → Emulator options → Disc**.

PCSX ReARMed uses a 4 MiB executable PSRAM cache, a GPU worker on the second core, and revision-specific SIMD routines. It supports digital pads for two players, PAL and NTSC timing, 44.1 kHz stereo, memory cards and Retro-Go save slots. [PlayStation setup and controls](psx/README.md)

### Game Boy Advance

gpSP caches cartridge data in PSRAM and pages larger games from the card. Raw `.gba` files let the emulator page directly from storage. [GBA setup and memory limits](gbsp/README.md)

### BIOS locations

Use your own BIOS dumps. Paths below are under `/retro-go/bios/`.

| System | File or folder |
| --- | --- |
| Game Boy / Color | `gb_bios.bin` / `gbc_bios.bin` |
| Game Boy Advance | `gba_bios.bin` |
| Famicom Disk System | `disksys.rom` or legacy `fds_bios.bin` |
| MSX | `msx/` with the ROMs for your selected machine |
| PlayStation | `psx/` with a supported 512 KiB BIOS such as `scph5501.bin` |

The PlayStation core uses its built-in HLE BIOS when no suitable file is available. The [PS1 guide](psx/README.md) lists accepted BIOS filenames.

## Launcher and controls

| Input | Action |
| --- | --- |
| Left / Right on the carousel | Choose a system |
| Up / Down in a library | Move one row and wrap at the ends |
| Left / Right in a library | Page through games. Hold to jump by initial in sorted lists |
| Select / Start | Change visible tabs |
| A | Enter a folder or open the selected game's menu |
| B | Go back to the parent folder or carousel |
| Option | Open settings |
| Menu | Open system tools or the in-game menu |

Press **A** on a game to resume, start fresh, add a favorite or view file properties. Recently played games and favorites have their own tabs. Long names scroll when the selection rests. Set **Preview → None** for a full-width list.

The in-game menu offers **Save & Continue**, **Save & Quit**, **Load game**, **Reset** and **Options**. Supported emulators expose four save slots, screenshot previews, per-game controls, scaling, filtering, borders, speed and frameskip. Battery saves and PlayStation memory cards live alongside save states in `/retro-go/saves/`.

**Options → Game controls** changes mappings. USB HID and XInput gamepads support player assignment on the P4 and S3 families. P4 and P4X also support Bluetooth through their respective radio companions. Games with multiple controller ports can use separate local players. [Player assignments and turbo buttons](MULTIPLAYER.md) · [Bluetooth pairing and radio firmware](docs/BLUETOOTH.md)

### Themes and covers

Choose **Options → Theme** to switch artwork and dialog colors. **Launcher options** controls the start screen, boot animation, hidden tabs, previews, color variant, startup app and screen timeouts. The launcher also supports selectable fonts, languages, clocks and menu sounds.

| Default | Classic | Clean | Pixel | Noir |
| --- | --- | --- | --- | --- |
| ![Default](themes/default/preview.png) | ![Classic](themes/classic/preview.png) | ![Clean](themes/clean/preview.png) | ![Pixel](themes/pixel/preview.png) | ![Noir](themes/noir/preview.png) |

The 15 included themes contain backgrounds, icons and banners for 24 tabs. [Open the theme gallery](themes/PREVIEW.html) locally to compare systems or [make a theme](THEMING.md). The selector previews use sample library layouts.

Put PNG covers in `/romart/<system>/`. For example, `/roms/nes/Adventure.nes` uses `/romart/nes/Adventure.png`. CRC32 covers use `/romart/nes/A/ABCDE123.png`. Find the checksum under **Properties** or use **Menu → Build CRC cache**. [Cover packs](https://github.com/ashkan89/retro-go-covers)

## Media player

![Now Playing with lighthouse album art, track details and playback controls](assets/screenshots/media-player.png)

Open **Media Player** to browse MP3, WAV and FLAC files in `/media/`. The player indexes tracks in the background and remembers the queue, favorites, play counts and resume positions. It supports M3U playlists, embedded and folder artwork, synchronized LRC lyrics, a seven-band equalizer, visualizers, gapless playback and adjustable crossfade.

Use **A** to play or pause, **Left / Right** to change tracks, hold to seek, and **Start / Select** to change pages. Music can continue while browsing the launcher. Starting an emulator hands audio to the game.

Network playback supports HTTP and HTTPS links, radio streams and browsable HTTP or WebDAV folders. [Player controls, formats and network setup](components/media/README.md)

## Web manager

![Retro-Go web manager showing SD space, memory, uptime, battery and library shortcuts](assets/screenshots/web-manager.png)

Connect the console and browser to the same network. In **Options → Wi-Fi options**, use **Manage networks** and enable Wi-Fi. Turn on **Options → Launcher options → Web manager** and open the console's IP address in a browser while the launcher is running.

The embedded interface works on desktop and mobile. Browse games, transfer ROMs and saves, manage themes and BIOS files, change brightness and volume, and download diagnostics. A firmware upload can be staged for installation through the factory updater with confirmation on the device. [Web manager guide](WEBUI.md)

On supported boards, **USB SD card** lets a computer access the card directly from the launcher. Use the [SD backup tool](tools/retro_go_sd_backup.py) to keep a separate copy of your files.

## Build from source

Use **ESP-IDF 5.5.5** for the current P4, P4X and S3 targets. Follow [BUILDING.md](BUILDING.md) for the toolchain, submodules and board setup.

```sh
git clone --recursive https://github.com/ashkan89/retro-go.git
cd retro-go
python rg_tool.py --target esp32-p4-n16r32-st7796 --release-build build-img
python tools/gen_images.py --output build/sdcard-assets
```

Copy `build/sdcard-assets/retro-go/` to the SD root. For the P4X version choose `esp32-p4x-n16r32-st7796`. For S3 choose the memory and display suffix that matches your board. The build tool selects the apps and sizes the partitions from their binaries.

| Task | Command or guide |
| --- | --- |
| Compile only the PlayStation app | `python rg_tool.py --target esp32-p4-n16r32-st7796 build psx` |
| Check theme artwork | `python tools/theme_assets.py --check` |
| Rebuild all bundled art | `python tools/theme_assets.py --refresh` |
| Validate a release image | `python tools/release.py check <image> <version> <target>` |
| Port an emulator | [Porting guide](PORTING.md) |
| Add a language | [Localization guide](LOCALIZATION.md) |
| Inspect frame timing and memory use | [Performance guide](PERFORMANCE.md) |

### Troubleshooting

- **Missing system** — Check that the firmware contains the app and that the tab is visible. A first-time PS1 installation needs the full P4 or P4X image.
- **Missing artwork** — Check `/retro-go/themes/default/` and the selected theme. Low-memory mode uses text and simpler backgrounds. [SD assets](assets/SD_ASSETS.md)
- **Game fails to open** — Check the folder and extension. Try the raw game file for a large ZIP. For a disc, check track names and relative paths in the CUE or M3U.
- **Boot loop** — Hold **Down** during power-on to return to the launcher on supported boards. Consult your board guide for recovery controls.
- **SD card sharing** — Eject the card on the computer before returning ownership to Retro-Go.



## Acknowledgements
- The NES/GBC/SMS emulators and base library were originally from the "Triforce" fork of the [official Go-Play firmware](https://github.com/othercrashoverride/go-play) by crashoverride, Nemo1984, and many others.
- The NES core on P4 and 16 MB S3 is [Nestopia Libretro](https://github.com/ashkan89/nestopia-liberto).
- The original launcher drew inspiration from [pelle7's go-emu](https://github.com/pelle7/odroid-go-emu-launcher).
- PCE-GO is a fork of [HuExpress](https://github.com/kallisti5/huexpress) and [pelle7's port](https://github.com/pelle7/odroid-go-pcengine-huexpress/) was used as reference.
- The Lynx emulator is a port of [libretro-handy](https://github.com/libretro/libretro-handy).
- The SNES emulator is a port of [Snes9x 2005](https://github.com/libretro/snes9x2005).
- The DOOM engine is a port of [PrBoom 2.5.0](http://prboom.sourceforge.net/).
- The Genesis emulator is a port of [Gwenesis](https://github.com/bzhxx/gwenesis/) by bzhxx.
- The Game & Watch emulator is a port of [lcd-game-emulator](https://github.com/bzhxx/lcd-game-emulator) by bzhxx.
- The MSX emulator is a port of [fMSX](https://fms.komkon.org/fMSX/) by Marat Fayzullin.
- The PlayStation port combines [PCSX ReARMed](https://github.com/notaz/pcsx_rearmed) with [midworld’s pcsx-esp32](https://github.com/midworld/pcsx-esp32) and the ESP32_P4_Launcher adaptations. See the [third-party notices](psx/components/pcsx/THIRD_PARTY_NOTICES.md).
- The Game Boy Advance port uses [midworld’s gpSP integration](gbsp/README.md).
- PNG support is provided by [lodepng](https://github.com/lvandeve/lodepng/).
- The media player's MP3 decoding uses [minimp3](https://github.com/lieff/minimp3) by lieff (CC0).
- The media player's FLAC decoding uses [dr_flac](https://github.com/mackron/dr_libs) by David Reid (public domain).
- JPEG album art is decoded with TJpgDec by ChaN, which is present in the ESP32-S3 ROM.
- PCE cover art is from [Christian_Haitian](https://github.com/christianhaitian).
- Earlier icons came from [Rokey](https://iconarchive.com/show/seed-icons-by-rokey.html).
- Earlier backgrounds came from [es-theme-gbz35](https://github.com/rxbrad/es-theme-gbz35).
- Special thanks to [RGHandhelds](https://www.rghandhelds.com/) and [MyRetroGamecase](https://www.myretrogamecase.com/) for sending me a [G32](https://www.myretrogamecase.com/products/game-mini-g32-esp32-retro-gaming-console-1) device.
- The [ODROID-GO](https://forum.odroid.com/viewtopic.php?f=159&t=37599) community for encouraging the development of retro-go!

## License

The repository includes the [GNU GPL version 2 text](COPYING). Individual components retain their own licenses and notices. The [PlayStation](psx/components/pcsx/COPYING) and [GBA](gbsp/components/gpsp/COPYING) ports include GPLv3 code. See the [Lynx license](retro-core/components/handy/license.txt), the fMSX source notices and the media codec headers for their terms.
