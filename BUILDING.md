# Table of contents
- [Building Retro-Go](#prerequisites)
- [Porting Retro-Go](#porting-retro-go)
- [IDE Support](#ide-support)


# Building Retro-Go

## Prerequisites
You will need a working installation of [esp-idf](https://docs.espressif.com/projects/esp-idf/en/release-v4.4/esp32/get-started/index.html#get-started-get-prerequisites). The automated ESP32-S3 builds use ESP-IDF **5.5.5**. Older ports support versions 4.4 onward, subject to their target configuration.

_Note: As of retro-go 1.44, I use 4.4.8. I used 4.3 for 1.35 to 1.43. ESP-IDF 4.1 was used for 1.20 to 1.34 versions._

The `esp32-p4-n16r32-st7796` target uses ESP-IDF **5.5.5**, P4 **v1.x**,
16 MB flash and 32 MB HEX PSRAM. Both P4 display targets support an external
ESP32-WROOM-32D ESP-Hosted Wi-Fi companion over SDIO. See the
[Wi-Fi wiring and flash-voltage guide](components/retro-go/targets/esp32-p4-n16r32-st7796/docs/WIFI.md).
See its [wiring and revision guide](components/retro-go/targets/esp32-p4-n16r32-st7796/docs/README.md)
before connecting the existing S3 peripherals.

For the WT9932P4C61-TINY with P4 v3.x silicon and onboard C61 Wi-Fi, use the
[`esp32-p4x-n16r32-*` targets](components/retro-go/targets/wt9932p4c61-tiny/README.md)
with ESP-IDF 5.5.5.

### Bluetooth gamepads

See the [Bluetooth setup and compatibility guide](docs/BLUETOOTH.md) for the
WROOM-32D and C61 board profiles, companion builds, pairing and diagnostics.
The [validation guide](docs/BLUETOOTH-VALIDATION.md) covers host tests and
on-device performance measurements.

### P4 performance builds

Both P4 families target **400 MHz**. Rev 1.x uses the repository's experimental
clock patch for qualified hardware. Rev 3.1 and later uses the stock IDF clock.
The [revision guide](docs/performance/REVISION_COMPATIBILITY.md) covers the hardware checks.

With the ESP-IDF 5.5.5 environment active, build and verify both ILI9488 targets
with production and profiling settings.

```sh
python tools/performance/firmware.py --build --version 2a745797-perf
```

For a single image use `python rg_tool.py --target esp32-p4-n16r32-ili9488 --perf-profile performance build-img`.
Use `profiling` for the diagnostic build. The images, application ELFs, maps and
configuration files go under `build/performance/<target>/<profile>/`. The
[benchmark guide](docs/performance/BASELINE_BENCHMARKS.md) covers replay and comparisons.
After rebuilding selected applications, use `firmware.py --pack --version 2a745797-perf`
to reassemble and verify the four complete images from the existing binaries.

### ESP-IDF Patches
Patching esp-idf may be required for full functionality. Patches are located in `tools/patches` and can be applied to your global esp-idf installation, they will not break your other projects/devices.
- `sdcard-fix`: This patch is mandatory for the ODROID-GO (and clones).
- `panic-hook`: This is to help users report bugs, see `Capturing crash logs` below for more details. The patch is optional but recommended.


## Obtaining the code

Using git is the preferred method, but you can also download and extract a zip from the project's front page. ESP-IDF's component manager resolves the USB dependencies and, for P4, the Espressif JPEG decoder. The first build may require Internet access.

There are generally two active git branches on retro-go:
- `master` contains the code form the most recent release and is usually tested and known to be working
- `dev` contains code in development that will be merged to master upon the next release and is often untested

`git clone -b <branch> https://github.com/ashkan89/retro-go/`

From the checkout, run `git submodule update --init` to fetch the emulator cores.
The experimental Nestopia backend uses the pinned revision of
[ashkan89/nestopia-liberto](https://github.com/ashkan89/nestopia-liberto).
Select the NES backend under **Retro-Go > NES emulator** in menuconfig.
The S3 release targets select Nofrendo. P4 targets select Nestopia by default.
Enabling Nestopia on an 8 MB target requires
reducing the set of apps or changing the flash layout.
Only the selected NES core is compiled. Nestopia states are incompatible with
Nofrendo states; use separate state slots when switching backends. Battery RAM,
EEPROM and FDS patches use separate `.nestopia.*` files alongside SRAM saves and
are written on normal exit. Abrupt power loss cannot flush these files.

### SNES on ESP32-P4 and ESP32-S3

Both P4 display targets select the full [Snes9x fork](https://github.com/ashkan89/snes9x)
for the existing Super Nintendo launcher entry. The fork is pinned as a submodule.
ESP32-S3 continues to use the legacy Snes9x core. To build the legacy core on P4,
select **Retro-Go > SNES emulator > Snes9x (legacy)** in menuconfig. Use separate
save-state slots for the two cores because they use different snapshot formats.
On the stock ten-button P4 handheld, hold Menu with Start, Select, B, or A
for SNES X, Y, L, or R respectively.

The full core's RV32 JIT translates short sequences of 65C816 immediate loads,
bitwise operations, register transfers, increments, decrements, and flag operations
from cartridge ROM.
Snes9x's interpreter handles the rest of the instruction set, SRAM or WRAM code,
and the SA-1 and BS-X paths. The JIT uses a 160 KiB executable PSRAM cache and
stops before scheduled IRQ, NMI, and horizontal events. The P4 retro-core defaults
allow the executable PSRAM arena, as gpSP does in its own app. Disable **Snes9x
65C816 RV32 JIT** in menuconfig for interpreter-only comparisons.
With the ESP RISC-V compiler and QEMU on PATH, run `python tools/test_snes_rv32.py`
to exercise the generated instructions and event guards.

The full core increases the size of the P4 `retro-core` app. When upgrading an
installation with a smaller app partition, use a new target image so its
partition table reserves enough room for the binary.

### Other emulator cores

| Systems | ESP32-P4 | ESP32-S3 |
| --- | --- | --- |
| NES / Famicom Disk System | Nestopia, with a direct mapped-memory read path | Nofrendo |
| Game Boy Advance | gpSP ARM/Thumb-to-RV32 JIT with interpreter fallback | gpSP ARM/Thumb-to-Xtensa LX7 JIT with interpreter fallback on supported N16R8 targets |
| Game Boy / Color, PC Engine, Game & Watch, Master System / Game Gear / ColecoVision, Lynx | gnuboy, PCE-Go, GW Emulator, SMS Plus, Handy | Same cores |
| Mega Drive / Genesis, MSX, ZX Spectrum, Atari 2600, Atari 7800 | Gwenesis, fMSX, Spectrum, Stella, ProSystem | Same cores |
| Doom | PrBoom source port | PrBoom source port |


## rg_tool.py
ESP-IDF's `idf.py` isn't capable of managing multiple applications in one project by itself (building a multi-app image, flashing to the correct partition, single build command, etc). `rg_tool.py` must be used instead, which passes correct arguments to `idf.py` and other tools.

For brevity, all the commands listed in this document omit additional flags that you will likely need, such as `--target` and `--port`. Those two flags can also be specified in the environment as `RG_TOOL_TARGET` and `RG_TOOL_PORT`, respectively.

Run `python rg_tool.py --help` to see all available flags and commands.

Use `--release-build` with `build`, `build-img`, or `install` for release logging
and settings while retaining incremental builds. The `release` command still
cleans the selected applications before building.


## Build everything and generate a firmware image:
- Generate a .fw file to be installed with odroid-go-firmware or odroid-go-multi-firmware from SD Card:\
    `python rg_tool.py build-fw` or `python rg_tool.py release` (clean build)
- Generate a .img to be flashed with esptool.py (Serial):\
    `python rg_tool.py build-img` or `python rg_tool.py release` (clean build)

For the complete image required by the on-device updater, include the factory app explicitly:

```powershell
$env:PROJECT_VER = "4.5"
python rg_tool.py --target esp32-s3-n16r8-ili9341 release factory launcher retro-core prboom-go gwenesis fmsx retro-legacy
```

`build-all.ps1` builds complete images for every target in `tools/release-targets.json`.
The version is embedded in each app's ESP-IDF descriptor and Retro-Go version string,
the image footer, and the output filename.

## Automated releases and device updates

After committing and pushing the desired release changes, push a stable version tag:

```sh
git tag -a v4.5 -m "Retro-Go v4.5"
git push origin v4.5
```

Tags accept `vMAJOR.MINOR` or `vMAJOR.MINOR.PATCH`, without leading zeroes or prerelease suffixes.
The Release workflow removes the `v` for the build version, runs tests, and builds the
configurations in `tools/release-targets.json` using ESP-IDF 5.5.5.
All images contain the factory updater, launcher, and the emulator apps supported by the target.
The workflow checks targets, app versions, partition bounds, flash capacity, and image CRCs.
P4 and P4X use the performance profile. CMake selects the matching clock driver
within the build. The verifier checks 400 MHz, PSRAM settings, bootloader and
app revision headers, and the packed bytes against the original binaries.
Each P4 build uploads a separate JSON report with hashes and memory sizes.
CI also builds both ILI9488 profiling images. The release job collects only
`image-*` artifacts and rejects P4 apps containing the profiler.
Publication waits for every build to succeed. It creates a draft titled **Retro-Go v4.5**,
uploads the `.img` assets, `sdcard_structure.zip`, `SHA256SUMS`, and `release-manifest.json`, and publishes it as latest.
A failed upload leaves the draft unpublished; rerunning retries the upload. Already published
releases are protected from replacement. Use a new tag for corrections.

Release notes include GitHub's generated changelog and installation instructions. If
`CHANGELOG.md` has a matching `# Retro-Go 4.5` section, its contents are included too.
For tag `v4.5`, asset names are exactly `retro-go_4.5_<target>.img`; keep this convention because
devices use it to select their matching image. Regular branch/PR CI builds two representative
8 MB and 16 MB targets and runs the release tests without publishing.
GitHub's built-in workflow token supplies release permissions; no personal token is needed.

At launcher startup, once station Wi-Fi connects, a background task checks GitHub's latest
stable release. It retries transient failures up to three times, one minute apart, and draws
an upward-arrow update icon in the top-right status area when a newer matching image exists.
AP mode does not trigger an Internet check. A manual **Check for updates** always refreshes
the result, automatically selects the device's exact target image, and asks only to download
and reboot for installation. Older/same versions, prereleases, and incompatible assets are
excluded. Unknown development version strings cannot be compared; use `PROJECT_VER` for those builds.

Downloads require HTTPS certificate verification, reject unencrypted redirects and HTTP errors,
check the expected byte count and embedded release version, and verify image target and CRC before
preparing the factory updater. Failed or cancelled transfers are removed. A valid device clock
is needed for TLS; station Wi-Fi starts SNTP automatically. Devices with older firmware lacking
a factory partition need one complete image installed over USB first. Keep power connected
through installation; this multi-app updater does not provide automatic rollback after a power loss.

Local release checks:

```sh
python -m unittest discover -s tools/tests -v
cc -std=c99 -Wall -Wextra -Werror tools/tests/test_update_version.c -o test-update-version
./test-update-version
python tools/release.py package path/to/all/images v4.5
```

For a smaller build you can also specify which apps you want, for example the launcher + DOOM only:
1. `python rg_tool.py build-fw launcher prboom-go`

Note that the app named `retro-core` contains the following emulators: NES, PCE, G&W, Lynx, and SMS/GG/COL. As such, these emulators cannot be selected individually. The reason for the bundling is simply size, together they account for a mere 700KB instead of almost 3MB when they were built separately.

The `retro-legacy` app bundles ZX Spectrum 48K, Atari 2600, and Atari 7800.
It is included in default builds. See [its integration notes](retro-legacy/README.md)
for ROM folders, controls, source revisions, and implementation details.


## Flashing an image for the first time
Once we have successfully built an image file (`.img` or `.fw`), it must be flashed to the device.

To flash a `.img` file with `rg_tool.py`, run:
```
python rg_tool.py --target (target) --port (usbport) install (apps)
```

To flash a `.img` file with `esptool.py`, run:
```
esptool.py write_flash --flash_size detect 0x0 retro-go_*.img
```

To flash a `.fw` file:

Instructions depend on your device, refer to [README.md](README.md#installation).


## Build, flash, and monitor individual apps for faster development:
A full Retro-Go image must be flashed at least once (refer to previous section), but, after that, it is possible to flash and monitor individual apps for faster development time.

1. Flash: `python rg_tool.py --port=COM3 flash prboom-go`
2. Monitor: `python rg_tool.py --port=COM3 monitor prboom-go`
3. Flash then monitor: `python rg_tool.py --port=COM3 run prboom-go`


## Windows
Running `./rg_tool.py ...` on Windows might invoke the wrong Python interpreter (causing the build to fail)
or even do nothing at all. In such cases you should use `python rg_tool.py ...` instead.


## Changing the launcher's images
Launcher artwork is loaded from the SD card. Edit the files in `themes/default`
or another theme, then run `python tools/gen_images.py --output build/sdcard-assets`.
Copy the exported `retro-go/` folder to the SD root before flashing the firmware.
The export includes all themes and the web interface; rebuilding firmware is
not required for artwork or web-page changes. Refer to [THEMING.md](THEMING.md)
for image formats and [the embedded asset audit](assets/SD_ASSETS.md) for details.


## Updating translations
When adding new menu items or on-screen messages, they should be translated. Retro-Go uses a system similar to gettext where, as a developer, your only task is to wrap your strings in `_(...)`. Refer to [LOCALIZATION.md](LOCALIZATION.md) to learn how to add the actual translations.


## Capturing crash logs
When a panic occurs, Retro-Go has the ability to save debugging information to `/sd/crash.log`. This provides users with a simple way of recovering a backtrace (and often more) without having to install drivers and serial console software. A weak hook is installed into esp-idf panic's putchar, allowing us to save each chars in RTC RAM. Then, after the system resets, we can move that data to the sd card. You will find a small esp-idf patch to enable this feature in tools/patches.

To resolve the backtrace you will need the application's elf file. If lost, you can recreate it by building the app again **using the same esp-idf and retro-go versions**. Then you can run `xtensa-esp32-elf-addr2line -ifCe app-name/build/app-name.elf`.



# Porting Retro-Go

## ESP32
Instructions to port to new ESP32 devices can be found in [PORTING.md](PORTING.md).

## Other architectures
I don't want to maintain non-ESP32 ports in this repository, but let me know if I can make small changes to make your own port easier! The absolute minimum requirements for Retro-Go are roughly:
- Processor: 200Mhz 32bit little-endian
- Memory: 2MB
- Compiler: C99 (and C++03 for handy-go)

Whilst all applications were heavily modified or even redesigned for our constrained needs, special care is taken to keep
Retro-Go and ESP32-specific code exclusively in their port file (main.c). This makes reusing them in your own codebase very easy!



# IDE Support

## VS Code
Retro-Go comes with a VS Code workspace file that contains configuration for the C/C++ extension.

To get intellisense working properly you have to define some paths in your *global* configuration file:

````json
    "retro-go.sdk-path": "C:/espressif/frameworks/esp-idf-v5.0.4",
    "retro-go.tools-path": "C:/espressif/tools/xtensa-esp32-elf/esp-2021r2-patch3-8.4.0/xtensa-esp32-elf",
````

Clangd is not supported at this time because I have not found a way to make it work well in our multi-folder workspace.

### ESP32-S3 SD card manager

Open **Options → SdCard Manager**. **Format SD card** erases the
card using a quick FAT32 filesystem format with 512-byte allocation units. Only filesystem
metadata is recreated; the card's data area is not wiped. **Prepare SD card** performs the
same format, downloads `sdcard_structure.zip` from the `v<installed-version>` GitHub
release, and installs its folders and default theme. Connect to Wi-Fi with Internet
access before preparing. Development versions without a matching release cannot
prepare a card; the release and asset are checked before erasing anything.

Both actions ask for confirmation before deleting all card contents. The progress
modal shows elapsed time during formatting and percentages during download and
installation, then offers a reboot. Restart before using the new card. If download
or installation fails after formatting, preparation is incomplete; retry Prepare
SD card. Older published releases need a matching `sdcard_structure.zip` asset;
new releases generate and publish it automatically, including its SHA-256 checksum.
Games and copyrighted BIOS files are not included.

The tested N8R2 launcher needs a `0x180000`-byte app slot; an existing `0x170000`
slot is too small. Rebuild the full image so `rg_tool.py` regenerates the partition
layout and checks the complete image against the board's flash capacity.

**Install data** downloads `sdcard_data.zip` from the installed firmware's matching
GitHub release and installs its root-relative files onto the existing SD card.
It warns before replacing files with the same paths, keeps unrelated files, shows
progress, and offers a reboot. It does not format the card. Each replacement is
extracted and CRC-checked in a temporary file before replacing its destination.
If installation fails midway, completed replacements remain; retry Install data.
Publish the intended data as a release asset named exactly `sdcard_data.zip`;
the firmware does not substitute the structure archive when this asset is missing.

SD archive downloads support sizes up to 2 GiB minus one byte and stream to the
card. Extracted data is limited by available card space and FAT32's per-file
limit, rather than a fixed 512 MiB bundle limit. Release lookup distinguishes a
missing asset, a network/API failure, an unsupported firmware version, and a
download above the supported size limit.

### SD transfer recovery

ESP32-S3 SPI cards start at up to 10 MHz. Transient block-transfer errors get up
to five retries with progressively lower clocks (down to 1 MHz); reads switch to
single-sector transfers after an error, and writes use single-sector commands to
avoid leaving a failed multi-block write stream open. CRC checking remains enabled.
The slower setting persists until storage is mounted again.

Read retries reopen the file because FatFs retains disk errors inside a file
handle even after C `clearerr()`. Firmware verification retries up to three full
passes and always requires the expected image CRC. A failed image/flash comparison
aborts before erasing that range, and a failed update keeps its downloaded image
for another attempt. The launcher stops media and HTTP file activity during updates.
Both launcher and factory apps must be rebuilt to use the new recovery code.

Failed directory scans no longer overwrite complete ROM caches or media indexes.
The launcher preserves its previous list and lets **Scan Game List** or re-entering
a tab retry the scan. Older unchecked ROM caches are invalidated and rebuilt when
their tabs are opened. Atomic memory-backed file writes retry from a fresh stream
and keep a backup until the new file is published, restoring it if publication fails.

Run `python tools/test_storage_recovery.py --cc cc` for fault-injection checks of
poisoned streams, SPI retries and addressing, CRC verification, failed writes and
renames, directory errors, and preservation of ROM list snapshots.
