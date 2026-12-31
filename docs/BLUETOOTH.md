# Bluetooth gamepads on Retro-Go

The default P4 and P4X images currently omit Bluetooth to fit all nine apps in 16 MiB. The instructions below apply to custom builds with Bluetooth enabled. Keep the existing radio firmware if you only need Wi-Fi.

For a custom build, enable `CONFIG_RG_BLUETOOTH` in the board's `sdkconfig`. On P4X, also enable the ESP-IDF NimBLE host and ESP-Hosted NimBLE VHCI with the local Bluetooth controller and UART transport disabled. Rebuild with a fresh SDK configuration. Bluetooth starts off on first boot. The launcher and emulators use the same **Options → Controllers** menu.

## Board selection

The SDK configuration selects the radio. A display suffix alone cannot identify it.

| Target prefix | Display suffixes | Radio | Controller transport |
| --- | --- | --- | --- |
| `esp32-p4-n16r32-` | ili9341, ili9488, st7789, st7789v2, st7796, st7796s | ESP32-WROOM-32D external | Bluetooth Classic and BLE, Hosted peer data |
| `esp32-p4x-n16r32-` | ili9341, ili9488, st7789, st7789v2, st7796, st7796s | ESP32-C61 onboard | BLE HID over GATT, Hosted VHCI |

The first family uses pre-v3 P4 silicon and the repository's 400 MHz clock patch. P4X uses rev 3.1 or later and the stock 400 MHz clock. The C61 has no BR/EDR controller. A Classic-only controller cannot pair with it.

## Build and installation

Use ESP-IDF **5.5.5** for every P4 host and the WROOM companion. Use **6.0.2** for the C61 companion. On Windows, keep the C61 checkout and IDF on the same drive so the IDF component manager can write relative dependency paths. Use a fresh SDK configuration when changing board families. The existing `--perf-profile performance` option isolates builds by target.

The host uses Wi-Fi Remote 1.3.1 and ESP-Hosted 2.13.1. The companion builder pins ESP-Hosted to `0e8d0e3f0c2723deaf15441200cb4d8c53fea230`. The two existing Wi-Fi profiles explicitly disable Bluetooth. `-Bluetooth` selects separate build directories and configuration files. The builder only flashes when passed `-Flash`.

### WROOM-32D

Follow the [WROOM wiring and boot strap instructions](../components/retro-go/targets/esp32-p4-n16r32-st7796/docs/WIFI.md). Power the boards down before making connections. The SD card has its own slot.

| Signal | P4 | WROOM |
| --- | --- | --- |
| CLK | GPIO49 | GPIO14 |
| CMD | GPIO50 | GPIO15 |
| D0 | GPIO52 | GPIO2 |
| D1 interrupt | GPIO53 | GPIO4 |
| Reset | GPIO54 | EN |
| Ground | GND | GND |

Use 3.3 V logic, short wires and 10 kΩ pull-ups on WROOM GPIO15, 2, 4 and 13. GPIO12 stays disconnected with its normal pull-down. The companion patch disables DAT2. The link is slot 1, one bit at 1 MHz. Disconnect the SDIO wiring and reset line for serial download as described in the wiring guide.

```powershell
./tools/wifi-companion/build.ps1 -Chip esp32 -Bluetooth
./tools/wifi-companion/build.ps1 -Chip esp32 -Bluetooth -Port COM9 -Flash
python rg_tool.py --target esp32-p4-n16r32-ili9341 --perf-profile performance build-img
```

Replace COM9 with the actual companion UART. Reconnect the SDIO link before starting the P4. Use the normal [image installation procedure](../BUILDING.md) for your display variant.

For controller continuity between the launcher and games, update both the P4 image and the WROOM Bluetooth firmware. During an app switch the WROOM pauses reports for up to 15 seconds and retains the live controller connections. The new app checks the SDIO counters, resumes the link and requests the latest controller state. If the companion lacks handoff support or the counters disagree, the P4 resets the radio and uses the normal reconnect setting.

### C61

The [WT9932P4C61-TINY board guide](../components/retro-go/targets/wt9932p4c61-tiny/README.md) describes the onboard radio and recovery. The existing slot 1 link uses four bits at 20 MHz. P4 CLK/CMD/D0–D3 are GPIO18/19/14/15/16/17. The radio uses GPIO26/25/27/28/22/23. P4 GPIO13 controls C61 EN.

If the installed firmware already provides compatible 2.13.1 HCI over SDIO, use it. If HCI is disabled, use the [Wireless-Tag serial bridge](https://github.com/Wireless-TAG-Maker/WT_BSP/tree/main/examples/wifi/esp-hosted/wt9932p4c61-tiny#esp32-c61-slave-firmware). Load the bridge through FUSB, then use the HUSB serial port for the C61. The bridge temporarily replaces the P4 application. Return to FUSB and install Retro-Go after programming the radio.

```powershell
# ESP-IDF 6.0.2, substitute the bridge serial port
./tools/wifi-companion/build.ps1 -Chip esp32c61 -Bluetooth
./tools/wifi-companion/build.ps1 -Chip esp32c61 -Bluetooth -Port COM9 -Flash

# ESP-IDF 5.5.5
python rg_tool.py --target esp32-p4x-n16r32-ili9341 --perf-profile performance build-img
```

The `CONFIG_RG_BLUETOOTH` Kconfig switch controls the subsystem. The configured connection ceiling is `CONFIG_RG_BT_MAX_CONTROLLERS` (1–4). The default four is a build limit awaiting hardware validation. The factory utility and builds with networking disabled omit the Bluetooth manager.

## Pairing and use

1. Enable **Bluetooth** under **Options → Controllers**. Use **Bluetooth diagnostics** to check the radio version and status. Reopen the menu after startup if it shows Waiting.
2. Select **Pair new controller** and put the pad in pairing mode. Discovery runs for up to 30 seconds. Press B to stop. Pair one controller at a time for predictable player order.
3. Choose **Connected controllers** to test a pad or change its assignment. **Paired controllers** lists remembered devices. Use **Forget controller** to remove a single bond and **Clear Bluetooth bonds** to remove all bonds. The manager stores names, identifiers and assignments in P4 NVS. Bond keys belong to BTstack on the WROOM or NimBLE on P4X.
4. **Auto reconnect** enables a bounded startup scan. A pad can require a press of its Home button to wake. If the short scan has ended, start pairing again. A radio reset may require restarting the app. A disconnected pad releases its logical keys.
5. Set **Wi-Fi during gameplay** to Disabled, Enabled or Performance. Disabled skips game-app Wi-Fi startup. Enabled uses the saved network profile. Performance skips automatic network startup and uses modem power saving for manually started station mode. The launcher keeps its own Wi-Fi behavior. The game-app setting takes effect at the next app start.

### Compatibility and pairing controls

These are intended protocol paths. The table records implementation coverage, not physical test results.

| Controller | WROOM | C61 | Pairing and firmware |
| --- | --- | --- | --- |
| Xbox One S/X Bluetooth revisions, Series X/S, Elite Series 2, Adaptive | Bluepad32 Classic or BLE | BLE HID with Xbox usage mapping | Hold the pairing button until the Xbox light flashes. Bluepad32 documents Classic firmware 3.1 and 4.8 and BLE 5.15 or later. Check actual model and firmware. Proprietary Xbox Wireless needs a different receiver. |
| DualShock 3 | Bluepad32 Classic | Unsupported | Provision the WROOM Bluetooth address over USB with a compatible DS3 pairing utility. Retro-Go does not provision DS3 over USB. |
| DualShock 4 | Bluepad32 Classic | Unsupported | Hold Share and PS until the light flashes. |
| DualSense and Edge | Bluepad32 PS5 parser | Unsupported for Classic models | Hold Create and PS. Edge compatibility depends on device identification and firmware. |
| Switch Pro, Joy-Con, Wii U Pro, Wii Remote | Bluepad32 Nintendo parsers | Unsupported for Classic models | Use the controller's Sync button. A single Joy-Con is one device. The Wii Remote's motion and pointer features are outside this input API. |
| 8BitDo, GameSir, Flydigi, Logitech, Android and generic pads | Bluepad32 supported Classic/BLE HID modes | BLE HID gamepad or joystick descriptors | Select a Bluetooth HID mode. USB dongle modes and manufacturer-specific protocols require separate support. |

[Bluepad32 controller notes](https://retro.moe/bluepad32/supported_gamepads/) cover individual models and pairing. A compatible Bluetooth radio alone does not ensure a usable HID report.

### Mapping and multiplayer

The default East/South/North/West positions produce Retro-Go A/B/X/Y. L1/R1 and the digital or thresholded triggers map to L/R. L3/R3 default to Turbo A/B. Home opens Menu and Capture opens Option. Change any binding under **Button mapping**. Select Off to suppress a button. Launcher mappings act as defaults. Saving a profile inside a game overrides the default for that emulator namespace.

**Analog calibration** sets neutral offsets, dead zone, sensitivity, inversion, trigger threshold and stick-to-D-pad conversion. Leave the sticks at rest when setting neutral. The test screen shows raw axes, buttons, mapped bits, battery, report rate and timing. Exit with Menu or Option. Battery values are unavailable until a controller supplies them. A low battery shows a player warning in the status bar.

Auto assignment follows stored device order and avoids occupied external input ports. **Share P1** allows the first automatic Bluetooth pad to share P1 with the handheld. Disable it to reserve P1 for the handheld. Explicit assignments can share a player. Assign two devices to each other's ports to swap them. The handheld remains available when a Bluetooth pad disconnects. Controls assigned to P1 operate menus.

See [multiplayer routing](../MULTIPLAYER.md) for emulator-specific ports. Full Snes9x uses the second port's multitap for P2–P4 in Bluetooth builds. Other two-port cores read P1/P2. Single-player cores use P1. gpSP exposes libretro rumble for compatible games. Identify by vibration and player LEDs depend on the controller parser. No light, battery or vibration command is required for basic input.

## Architecture and limitations

Both drivers publish normalized snapshots to the manager. The input reader combines physical keys and Bluetooth keys at sampling time. A pending press bit preserves a short tap until the next sample. Disconnect and loss of the radio heartbeat clear the affected states. Holding a button does not require continuous HID traffic. The manager has four live slots and eight remembered devices. Mapping and player state are shared across the backends.

The WROOM runs Bluepad32 4.2.0 with BTstack over local VHCI. Hosted Bluetooth forwarding is disabled there so one stack owns the controller. Hosted peer messages carry a version, kind, payload length, CRC-8, sequence number and controller identifier. A sequence gap clears stale buttons and requests a snapshot refresh. The radio uses bounded command and transmission queues. The build selects the custom platform and limits the HCI credit count to six and the Bluepad32 outgoing ring to eight entries to fit DRAM. Hosted's own RPC implementation may allocate buffers during transfer.

The WROOM builder applies local changes in the cached Bluepad32 checkout. It excludes legacy board drivers, bounds the HID descriptor copy to the stored length and expands the allowlist and property buffers for eight addresses. The platform uses the existing SDIO link for discovery, enable, pairing, state, disconnect, vibration, LED and heartbeat messages. A separate UART or SPI connection would require additional wiring and a second transport implementation. Keeping the controller-specific parsers on the WROOM also avoids sending raw Classic reports to the P4.

The WROOM uses a 10 ms command timer and a separate transmit task. The P4 worker runs at priority 4 on the I/O affinity setting. The BLE host processes GATT work on its own NimBLE event queue. Discovery is time-limited. The P4 reads a snapshot during normal input sampling and performs no Bluetooth RPC in the emulator loop. The WROOM checks for host probes and both profiles use Hosted heartbeats. A missing heartbeat for five seconds invalidates live input. The WROOM probe also checks the gamepad protocol revision and connection limit.

P4X runs NimBLE as a central and observer. The C61 supplies BLE HCI over the existing SDIO link. The host discovers service 0x1812, reads the report map, resolves 0x2908 report references, subscribes through 0x2902 and reads battery service 0x180F. Output report 3 supports Xbox vibration when advertised. The parser accepts up to 512 descriptor bytes, 40 recognized fields, 12 report characteristics and 64 input bytes. Generic vendor-specific reports, BLE privacy addresses that change between scans, and multiple HID service instances need additional validation. BLE pairing uses encryption and bonding with no keyboard or display exchange. Just Works pairing does not authenticate the device against an active attacker.

**Troubleshooting**. For a missing radio, check power, the SDIO pins and firmware version. A Wi-Fi-only image can report the expected Hosted version while lacking gamepad RPC or HCI. Check the companion build's generated SDK configuration. If a pad connects but produces no keys, check the selected mode and player in the test screen. For repeated pairing failures, forget the pad on both sides and pair again. For interference on the 1 MHz link, compare with game Wi-Fi disabled. The diagnostics count invalid packets and sequence gaps, not RF retransmissions.

## Dependencies and measurements

[ESP-Hosted](https://github.com/espressif/esp-hosted-mcu/tree/v2.13.1) and [Bluepad32](https://github.com/ricardoquesada/bluepad32/tree/4.2.0) use Apache 2.0. [BTstack](https://github.com/bluekitchen/btstack/tree/5d4d8cc7b1d35a90bbd6d5ffd2d3050b2bfc861c) uses its own license with non-commercial terms. Review the pinned license for distribution and commercial use. The WROOM firmware is a separate build. [ESP-IDF](https://github.com/espressif/esp-idf/tree/v5.5.5) includes Apache-licensed components and separately licensed binary libraries. The [HID over GATT specification](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/hogp_v1-2_1777405843/HOGP_v1.2/out/en/index-en.html) describes report references and characteristic routing.

See [validation and benchmark procedure](BLUETOOTH-VALIDATION.md) for build results, measurements and outstanding hardware checks.
