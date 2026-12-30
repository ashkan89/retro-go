# Bluetooth validation

The test bench is a Windows build host. No serial ports were enumerated. The firmware was built locally without flashing either board. Controller pairing, radio coexistence and gameplay measurements require hardware.

## Reproducing the checks

Use an ESP-IDF 5.5.5 environment for the P4 images and WROOM build. Use ESP-IDF 6.0.2 for C61. See [Bluetooth setup](BLUETOOTH.md) for the companion commands.

```powershell
python tools/test_gamepad.py --cc cc
python tools/test_bluepad.py --cc cc
python tools/test_p4_board.py --cc cc
python tools/test_multiplayer.py --cxx c++
python tools/test_nestopia.py --cxx c++
python tools/performance/test_profile.py --cc cc
python tools/check_gamepad_build.py esp32-p4-n16r32-ili9341
python tools/check_gamepad_build.py esp32-p4x-n16r32-ili9341
```

The host tests accept a path to Zig in place of the compiler name. The DualShock test uses the Bluepad32 checkout installed by the WROOM builder. The ELF checker uses the IDF RISC-V toolchain and checks each launcher and emulator for the linked controller manager and selected transport. This catches builds in which the SDK configuration is correct but an application excludes the backend.

| Check | Result |
| --- | --- |
| Board profiles | Four WROOM, six C61 and two C6 Wi-Fi configurations |
| Controller manager | Synthetic reports, four players, explicit reassignment, physical input reservations, short presses, reconnect, profile round trips, concurrent snapshots and link loss passed |
| HID | Generic signed axes and hats, Xbox BLE buttons, triggers and output, truncated descriptors and invalid reports passed |
| Classic HID | Bluepad32 DualShock 4 input parsing, malformed length and WROOM packet normalization passed |
| Transport | Valid packet types, truncated lengths, individual byte corruption, protocol mismatch and sequence loss with stale key release and resync passed |
| Existing board tests | SDMMC, USB initialization and failure cleanup passed |
| Existing multiplayer tests | Independent P1/P2 mappings, turbo and FDS selection passed |
| Nestopia | Independent NES ports, video/audio/state fingerprints and 60,480 stress frames passed |
| Performance instrumentation | Timed replay, warmup, frame ownership, DMA completion, CPU migration and cycle wrap passed |

## Build measurements

Both companion applications linked. The WROOM image is 1,254,096 bytes and the C61 image is 1,244,144 bytes, excluding bootloaders, partition tables and OTA data. The WROOM build needed smaller BTstack and Bluepad32 buffers after a 13,072-byte DRAM overflow. The companion command retains the original Wi-Fi-only profiles.

The WROOM companion ELF uses 110,452 bytes of initialized DRAM and BSS and 128,311 bytes of IRAM text. The C61 companion uses 60,988 bytes of initialized DRAM and BSS and 99,742 bytes of IRAM text. These are total static section sizes for the radio applications, including Wi-Fi. Both companion builds use the 4 MiB partition layout. The generated `flash_args` files place the application at 0x10000 and the bootloader at 0x1000 for WROOM or 0x0 for C61.

The two ILI9341 production images each include the factory utility, launcher and six game applications. The build checks compare each packed application against its binary and verify the revision, clocks, partition capacity and selected backend. The launcher checks also cover the other three WROOM displays and the other five C61 displays. The P4 ILI9488 C6 launcher was checked for the absence of the Bluetooth manager. A separate P4X ILI9341 profiling launcher compiled with the Bluetooth counters.

| ILI9341 application | P4 with WROOM (bytes) | P4X with C61 (bytes) |
| --- | ---: | ---: |
| factory | 692,672 | 686,048 |
| launcher | 1,658,544 | 1,750,800 |
| retro-core | 3,249,616 | 3,340,032 |
| prboom-go | 1,564,240 | 1,657,264 |
| gwenesis | 1,734,288 | 1,827,296 |
| fmsx | 1,360,608 | 1,453,504 |
| retro-legacy | 2,395,680 | 2,489,376 |
| gbsp | 1,778,976 | 1,872,752 |
| Complete image | 15,692,032 | 16,376,064 |
| Remaining space in 16 MiB | 1,085,184 | 401,152 |

The local `build/performance/<target>/performance/report.json` files include per-app sizes and SHA-256 digests. ELF checks exposed stale game-app networking flags and an old ESP32-H2 profile in the P4X ILI9488 launcher. The affected builds were regenerated with the intended board defaults. The checker now compares the built SDK configuration with the target before checking symbols.

The comparison uses ILI9341 launchers built with ESP-IDF 5.5.5 and the same production settings. The baseline uses commit `28263a87`. DRAM is the sum of initialized data and BSS in internal DRAM sections. IRAM is `.iram0.text`. These numbers exclude task stacks, heap, Wi-Fi allocations and loaded XiP code. The baseline and revised launchers both have zero bytes of external BSS.

| Board | Baseline binary | Bluetooth binary | Flash delta | DRAM delta | IRAM delta |
| --- | ---: | ---: | ---: | ---: | ---: |
| P4 with WROOM | 1,638,688 | 1,658,544 | +19,856 | +1,216 | 0 |
| P4X with C61 | 1,633,984 | 1,750,800 | +116,816 | +7,128 | +642 |

Both retro-core applications exceeded the original 3 MiB IDF build placeholder. The new 3.5 MiB placeholder only affects the IDF size check. The image packer calculates the actual OTA sizes from the binaries and checks the board's flash capacity. The original controller-free factory app remains separate.

## File inventory

The paths below are relative to the repository root. The companion scripts fetch the pinned radio sources into the local cache.

| Area | Created files |
| --- | --- |
| `components/retro-go/` | `Kconfig`, `rg_gamepad.c`, `rg_gamepad.h`, `rg_gamepad_map.c`, `rg_gamepad_menu.c`, `rg_gamepad_wire.h`, `rg_gamepad_wroom.c`, `rg_gamepad_c61.c`, `rg_gamepad_hid.c`, `rg_gamepad_hid.h` |
| `tools/wifi-companion/` | `gamepad.patch`, `gamepad/CMakeLists.txt`, `gamepad/gamepad.c`, `sdkconfig.gamepad.esp32`, `sdkconfig.gamepad.esp32c61` |
| `tools/` | `test_gamepad.py`, `test_bluepad.py`, `check_gamepad_build.py` |
| `docs/` | `BLUETOOTH.md`, `BLUETOOTH-VALIDATION.md` |

| Area | Modified files |
| --- | --- |
| Repository root | `BUILDING.md`, `README.md`, `MULTIPLAYER.md`, `rg_tool.py` |
| `components/retro-go/` | `CMakeLists.txt`, `rg_gui.c`, `rg_input.c`, `rg_input.h`, `rg_network.c`, `rg_network.h`, `rg_perf.c`, `rg_system.c`, `rg_system.h` |
| `components/retro-go/targets/` | `sdkconfig` in the ten WROOM and C61 directories listed in the [board table](BLUETOOTH.md#board-selection), `esp32-p4-n16r32-st7796/docs/WIFI.md`, `wt9932p4c61-tiny/README.md` |
| Game applications | `CMakeLists.txt` in `fmsx`, `gbsp`, `gwenesis`, `prboom-go`, `retro-core` and `retro-legacy`, plus `gbsp/main/main.c` and `retro-core/main/main_snes_full.cpp` |
| Radio builder | `tools/wifi-companion/build.ps1` |

## Host processing measurements

The optional `python tools/test_gamepad.py --cc cc --benchmark` run measured the production HID decoder, manager, mapping and consuming player read on a Windows machine with an Intel Core i9-13980HX. Zig compiled the C test with `-O2`. Each pass used 5,000 warmup iterations and 100,000 timed iterations. Each iteration decoded one synthetic Xbox-style report and read one player. The test cycled through the active slots and verified each button result.

| Simulated pads | Mean per report | Median | p95 |
| ---: | ---: | ---: | ---: |
| 1 | 0.050 µs | 0.100 µs | 0.100 µs |
| 2 | 0.053 µs | 0.100 µs | 0.100 µs |
| 4 | 0.048 µs | 0.100 µs | 0.100 µs |

The mean uses batches of 100 reports. The individual timing pass uses QueryPerformanceCounter, which quantized these measurements to 0.1 µs. The short run and clock resolution limit comparisons between the three cases. The benchmark uses a simulated RTOS clock, host mutexes and immediate reads. It excludes radio, SDIO, task wakeup and emulator frame scheduling. P4 CPU overhead and report-to-frame latency remain pending.

## Hardware runs

Repeat the following matrix on both boards. Record the exact radio firmware, controller model, firmware, native display, emulator, game, region, audio sink and frame skip. Use the same save point or replay, a fixed workload, and at least three runs per condition.

| Condition | WROOM | C61 |
| --- | --- | --- |
| Disabled baseline, then enabled with no pads | Pending | Pending |
| One Xbox BLE, then a generic BLE pad | Pending | Pending |
| Xbox Classic, DualShock 4, DualSense, generic Classic | Pending | Classic unavailable |
| BLE Xbox One S and Series X/S, 8BitDo | Pending | Pending |
| Two mixed pads, then four if stable | Pending | Pending |
| Wi-Fi traffic, reconnect, disconnect during a held press | Pending | Pending |
| Missing radio, wrong firmware, reboot during play | Pending | Pending |
| Button remapping, calibration, turbo, battery, LEDs and rumble where supported | Pending | Pending |
| Sleep, wake, forget, clear bonds and persistence across app changes | Pending | Pending |
| USB and handheld input alongside Bluetooth, P1 sharing and SNES multitap | Pending | Pending |

During each run, check that a held direction remains active during idle report intervals. Disconnect while holding it and verify release on the next sample. Confirm that a brief tap between samples reaches the game. Compare local inputs before and after each radio fault. Record time to pair, reconnect attempts, successful reconnects, connection losses and invalid packets per run. Log the highest stable controller count for the selected game and Wi-Fi load.

Build using `--perf-profile profiling` and capture the FUSB console. The existing `RG-PERF` records include frame times, CPU per core, audio queue gaps, DMA silence, and internal and external heap. Use the repository's [performance guide](../PERFORMANCE.md) for the replay and reporting tools. For actual input tests, use live gameplay so that replay input does not replace physical input.

The additional `RG-BT` lines record the number of connected pads, normalized reports, total manager processing time and a p95 histogram for processing and press sampling. Processing uses 10 µs bins with a 1 ms overflow bucket. Sampling uses 250 µs bins with a 25 ms overflow bucket. Sampling is measured from the first pending press to the next consuming input read. This is a host-side estimate and excludes the radio link. The WROOM round-trip probe includes RPC scheduling. It is not a one-way transport measurement. On C61, use a logic analyzer to time SDIO bursts and a synchronized GPIO marker for HCI receipt and input sampling. A separate controller contact and display photodiode are needed for physical input-to-photon timing.

Record mean FPS, 1% lows, frame time percentiles, CPU, peak internal and external allocation, audio gaps, Bluetooth processing time, radio-to-host latency, end-to-end latency and connection errors. Compare against the disabled baseline. The engineering targets are under 1% FPS loss, zero additional underruns, under 1 ms host processing, under 2 ms transport, under 10 ms p95 report-to-sample where achievable and under 2% additional P4 CPU. None of the runtime thresholds has been verified. Static ELF sizes cannot establish gameplay performance or reliable connection counts.


