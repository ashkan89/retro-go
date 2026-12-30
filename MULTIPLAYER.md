# Local P1 / P2 controllers

The [Bluetooth guide](docs/BLUETOOTH.md) covers per-controller profiles,
automatic assignment and P1 sharing on supported P4 and P4X boards. These
builds expose P3 and P4 to full Snes9x through the second controller port's
multitap. The other emulator ports below retain their existing player limits.

Open **Options > Multiplayer** and assign each physical input source
to **P1**, **P2**, **Auto**, or **Off**. Enable and map the controller in
**Options > USB controllers** or **Options > Xbox controller** as appropriate.
Emulators read logical player states, not USB device numbers: USB gamepad 1 can
be assigned to P2, and USB gamepad 2 can be assigned to P1.

The built-in buttons, USB keyboard and USB mouse default to P1. USB gamepads
and Xbox controllers on Auto fill P1 and P2 in connection order. An explicit
assignment reserves its port for that controller. Assigning multiple devices
to the same player combines their buttons. For built-in controls plus one
external controller, assign that controller to P2. Menus use P1.

## USB input on S3 N16R8, S3 N8R2, P4 and P4X

USB HID and Xbox input start enabled on a fresh configuration. Existing
settings take precedence. Use **Options > USB controllers** or **Xbox controller**
to change bindings or restore defaults. Move a stick past halfway to capture
a direction. The left stick and D-pad both steer by default. Both sticks,
triggers and extra buttons can be assigned individually.

| Action | Keyboard | Generic USB pad | Xbox 360 (wired) / One / Series |
| --- | --- | --- | --- |
| Direction | Arrows | D-pad or left stick | D-pad or left stick |
| A / B / X / Y | Z / X / A / S | Buttons 1�4 | A / B / X / Y |
| L / R | Q / W | Buttons 5 / 6, also 7 / 8 on larger pads | LB / RB or LT / RT |
| Select / Start | Tab / Enter | 9 / 10, or 7 / 8 on eight-button pads | View / Menu |
| Menu / Options | Esc / F1 | 13 / 14 | Guide / Share (where available) |
| Turbo A / B | C / V | 11 / 12 | Stick clicks |

In the launcher and dialogs, move the mouse to show the arrow. Left-click
a row to activate it, right-click to go back and scroll to navigate. Enter
confirms and Backspace goes back. Text fields accept direct US keyboard
input. In games, mouse buttons 1�8 default to A, B, Menu, Select, Start,
Option, X and Y. Wheel and horizontal scroll can also be mapped. HID reports
can expose up to 32 mouse or controller buttons.

- **SNES** and **MSX** have a mouse port setting in Options. Select the port
  required by the game. The legacy SNES core supports mouse input on P2.
- **MSX** and **ZX Spectrum** use physical keyboard keys directly. F11 opens
  Options and F12 opens the game menu. Spectrum Shift is Caps Shift and
  Ctrl or Alt is Symbol Shift.
- **Doom** supports WASD, arrows, Space, Ctrl, Shift, Tab, weapon digits and
  mouse movement. F11 and F12 open Retro-Go Options and the game menu.
- **Genesis / Mega Drive** defaults to a six-button pad. X, Y, R and L map to
  X, Y, Z and Mode. Use **Pad buttons** to select a three-button pad.

**Options > Game controls** changes the logical button layout for the current
emulator and both players. Select a row and press Left or Right to cycle
through inputs, including None. For example, set A to B and B to A to swap
them. **Reset mappings** restores the original layout. The Menu and Option
buttons remain available, and USB bindings continue to work in the launcher.

## Turbo buttons on ESP32-S3 and ESP32-P4

In **Options > USB controllers > Gamepad mapping** or **Options > Xbox
controller**, select **Turbo A** or **Turbo B**, then press a spare physical
button to assign it. Hold the assigned button in a game to repeat
the current emulator's A or B action. Turbo works independently for each player
on systems with two controller ports. gpSP also accepts the existing X and Y
bindings for Turbo A and Turbo B, respectively.

## P4 physical connections

Both P4 N16R32 display targets have one bank of built-in active-low buttons,
with pull-ups. Connect each switch between its configured GPIO and ground.

| Button | GPIO |
| --- | --- |
| A / B | 2 / 3 |
| Select / Start | 4 / 5 |
| Menu / Option | 6 / 11 |
| Up / Down / Left / Right | 12 / 13 / 14 / 15 |

These pins form one assignable input source, not two GPIO controller ports.
External controllers connect to **HUSB** (using a USB hub for several devices).
**FUSB** is the separate Serial/JTAG connection. USB host input and USB
mass-storage device mode are exclusive. See the
[P4 board wiring guide](components/retro-go/targets/esp32-p4-n16r32-st7796/docs/README.md#reserved-pins-and-usb)
for host/hub power and board connector details.

## Emulator routing audit

| System / frontend | P1 | P2 | Notes |
| --- | --- | --- | --- |
| NES/FDS — Nestopia | NES pad 0 | NES pad 1 | Native emulated `$4016` / `$4017` ports. NSF playback uses P1 transport controls. |
| NES/FDS — Nofrendo | NES input 0 | NES input 1 | Separate eight-button NES mappings. |
| SNES | Joypad 0 | Joypad 1 | Full Snes9x in Bluetooth builds routes P2–P4 through a multitap. The other SNES frontend uses two ports. |
| Mega Drive — Gwenesis | Pad 0 | Pad 1 | Independent button press/release events. |
| PC Engine | Joypad register 0 | Joypad register 1 | Directions, I/II, Run and Select. |
| Master System / SG-1000 | Pad 0 | Pad 1 | Pause and other console-wide actions remain P1. |
| ColecoVision | Pad/keypad 0 | Pad/keypad 1 | Choose **Keypad player: P1/P2** in emulator options. P1 Start opens the shared virtual keypad and sends the chosen key to that port. |
| MSX — fMSX | Low joystick byte | High joystick byte | P1's selected keyboard mode still applies; P2 feeds joystick port 2. |
| Atari 2600 — Stella | Left joystick | Right joystick | Directions and fire; P1 Select/Start operate console Select/Reset. Paddle/keypad peripherals need their own mappings. |
| Atari 7800 — ProSystem | Input entries 0–5 | Input entries 6–11 | Independent directions and two fire buttons. Console switches remain P1. |
| ZX Spectrum | Selected Kempston / Sinclair 2 / QAOP controls | Sinclair 1 keys 1–5 | Configure the game's second player for Sinclair 1. P2 left/right/down/up/fire = 1/2/3/4/5. |
| GB / GBC | Local handheld controls | Not exposed | A second controller does not implement a second handheld or link cable. |
| GBA — gpSP | Libretro joypad port 0, index 0 | Not exposed | A/B, Start/Select, directions, L/R and X/Y turbo inputs are mapped. The frontend disables serial link mode; a controller assigned to P2 cannot act as another GBA. Assign an external controller to P1 to use it for this handheld. |
| Game Gear / Lynx | Local handheld controls | No second machine | Multiplayer link emulation is not implemented by these frontends. |
| Game & Watch | Game-specific buttons | No separate controller port | Only the P1 logical controller is read. |
| Doom — PrBoom | Local player | No second local player | A second controller does not create another Doom player. |

The audit follows input assignment through frontend mappings and the core's
port consumers. Host regression tests exercise independent states and button
release; Nestopia additionally runs a generated ROM that reads both emulated
NES controller registers. Hardware controller enumeration, electrical wiring
and game-specific multiplayer behavior still need on-device checks.

Run `python tools/test_multiplayer.py --cxx c++` and
`python tools/test_nestopia.py --cxx c++` for the host checks.

## FDS BIOS

Place the FDS BIOS at `/retro-go/bios/disksys.rom` on the storage device.
Both NES backends prefer that file and accept `/retro-go/bios/fds_bios.bin`
as a legacy fallback. This is the BIOS, separate from the `.fds` game images.
If both names exist, `disksys.rom` takes precedence.
