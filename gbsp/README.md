# Game Boy Advance on ESP32-P4 and ESP32-S3

This app integrates the RV32 JIT from [midworld/gpsp-esp32](https://github.com/midworld/gpsp-esp32),
commit `0015ff0eea6f8d21973beb7776682277e9ecefe5` (2026-11-08 checkout).
The vendored core is under `components/gpsp/core`; original copyright notices,
the GPL license, and the replacement BIOS source are preserved. The original
core is GPL-2.0-or-later; RV32 platform/frontend additions include
GPL-3.0-or-later code. This integration is distributed under GPL-3.0-or-later.

Build with ESP-IDF 5.5.5:

```
python rg_tool.py --target esp32-p4-n16r32-st7796 build gbsp
```

Both P4 targets and all four ESP32-S3-N16R8 display targets include this eighth
app by default. P4 uses the RV32 JIT. S3 uses an Xtensa LX7 JIT for supported
ARM and Thumb cartridge blocks and the ARM7 interpreter for the rest.
Its 2 MiB partition follows retro-legacy, leaving existing app offsets intact.
Installing it for the first time also requires the updated partition table.

For example, build the GBA app or the complete N16R8 image with:

```
python rg_tool.py --target esp32-s3-n16r8-ili9341 build gbsp
python rg_tool.py --target esp32-s3-n16r8-ili9341 --release-build build-img
```

N8R2 retains its seven apps: their reserved partitions plus the image footer
already use 0x7E0100 bytes of its 8 MiB flash. Adding the 2 MiB GBA partition
would exceed flash capacity. Its 2 MiB PSRAM also falls below this frontend's
S3 memory budget, so removing other apps alone does not make it supported.
Original Xtensa ESP32 targets are not enabled by this integration.

Place ROMs in `/roms/gba`. Raw `.gba` files are recommended: the core uses an
a PSRAM ROM cache and pages larger cartridges from SD. S3 reserves 3 MiB of
free PSRAM for runtime and uses up to 4 MiB for ROM blocks; P4 reserves 8 MiB
and uses up to 24 MiB for ROM blocks. The budget is calculated at startup after
static core storage and the frontend screen have been allocated. ZIPs are unpacked to an
SD cache before the emulator starts; archives must fit available PSRAM during
unpacking. Saves and save states retain the original ROM name. Battery-backed
cartridge memory is saved on change every ten seconds, before opening a menu,
and on shutdown. State, reset, screenshot, and resume use Retro-Go's menus.
Retro-Go's manual/adaptive frame-skip selection is passed to gpSP's renderer.

An open replacement BIOS is included. An optional user-supplied official BIOS
can be placed at `/retro-go/bios/gba_bios.bin`. No Nintendo BIOS is bundled.
GPIO controls map A/B, D-pad, Start and Select as usual. GBA shoulder buttons
use Retro-Go L/R inputs (USB controllers, or additional GPIO buttons configured
by the user); this target's original ten-button wiring has no L/R buttons.

On P4, JIT code lives in aligned PSRAM with explicit data writeback and instruction
cache invalidation through IDF 5.5 APIs. The two code caches grow in 256 KiB
chunks to 2 MiB each. Core BSS is placed in PSRAM to preserve DMA/internal RAM.
The source renderer uses -O3; the P4 PPA handles compatible filtered RGB565
scaling, including the exact 240x160 to 480x320 GBA upscale. Unsupported geometry
or nearest-neighbour filtering uses the software renderer.

S3 uses software scaling. The Xtensa JIT allocates two 128 KiB PSRAM code banks
and 16 KiB of internal RAM for the block lookup table. A full bank rotates out
while translations in the other bank can continue to run. It publishes code
through the ESP32-S3 instruction-bus alias of the PSRAM allocation. GBA
disables the board's usual PSRAM XiP option for the firmware to retain headroom
for ROM caching and save states.
The S3 JIT translates frequently visited cartridge arithmetic, shifts,
direct branches, same-page ROM literal loads and aligned Work RAM loads at
the end of a block. Unaligned accesses and accesses outside Work RAM return
to the interpreter at the load instruction. BIOS and RAM code also run in the
interpreter. If the code cache cannot be allocated or published, gpSP continues
in the interpreter. Configure
`-DRG_GBA_XTENSA_JIT=OFF` for an interpreter-only S3 build or an A/B benchmark.

On S3, hot timer, IRQ, audio and scanline entry points run from IRAM, and the
guest register file lives in internal RAM. Generated blocks share PSRAM cache
lines and use 16-bit Xtensa encodings where possible. A loop whose branch
returns to its block entry can run multiple iterations in one native call,
keeping frequently used guest registers live until a branch exit or scheduler
boundary. These optimizations follow the findings in the
[reference Xtensa dynarec](https://github.com/ashkan89/xtensa-68000-dynarec/blob/7c38b859c3d8ea35462175752137fd075292bc1a/docs/performance.md).

The [Xtensa differential tests](components/gpsp/core/tests/xtensa-jit) compare
emitted blocks against the interpreter on ESP32-S3. Build the test app with
`idf.py -C gbsp/components/gpsp/core/tests/xtensa-jit -DIDF_TARGET=esp32s3 build`.

The synthetic Thumb loop in that suite reads Work RAM and checks the final
registers and guest cycle remainder. Compared with `8b527d45`, ESP32-S3 QEMU
with instruction counting reported 28,020 → 22,547 CPU ticks for the
interpreter and 17,524 → 15,539 for the JIT. The QEMU images used quad PSRAM
and bypassed PLL calibration and cache synchronization. These figures measure
the synthetic CPU workload. Physical gameplay and LCD timings require the
target board.

### ESP32-S3 frame rate

The GBA runs a frame every 280,896 guest CPU cycles, about 59.73 Hz. At 240 MHz
the ESP32-S3 has roughly 4.02 million CPU cycles in that time. Measure emulator
ticks, rendered frames and LCD updates separately. Auto frame skip starts
with every frame rendered and can recover to that setting after a slow scene.
The LCD worker borrows one of gpSP's two framebuffers while the core renders
into the other. [GBA display timing](https://gbadev.net/tonc/video.html)

On the 40 MHz ILI9341 target, native 240×160 RGB565 takes at least 15.36 ms
to send if the whole image changes. A 320×213 fit-mode image takes at least
27.26 ms, about 37 complete updates per second, before driver overhead.
Scaling Off gives the panel the best chance of keeping up with the GBA.
The other panel targets have their own SPI clocks and transfer formats.
[Espressif SPI transfer timing](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/api-reference/peripherals/spi_master.html#transfer-speed-considerations)

| Hot path | What can still use the frame budget |
| --- | --- |
| ARM/Thumb execution | Memory-heavy code and BIOS or Work RAM execution use the interpreter more often. Indexed dispatch and deferred CPSR writes reduce that cost. |
| Cartridge paging | Games that exceed the ROM cache can stall on 32 KiB SD reads. A raw cartridge removes ZIP extraction from startup. |
| Video composition | Tile and packed bitmap paths reduce repeated reads. Rotated backgrounds, mosaic, stacked blending, windows and sprite-heavy scenes still use the general renderers. |
| Timers and audio | Timer and scheduler state live in internal RAM. Direct Sound sample mixing and FIFO DMA still run at their guest timing, including during skipped frames. |
| LCD | Scaling, frame conversion and SPI transfer run on the display worker. Slow transfers can reduce the number of presentations while emulation continues. |

The interpreter's opcode tables stay in flash. Frequently accessed scheduler
data uses internal RAM, and the large guest memories use PSRAM.
[Espressif speed optimization](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/api-guides/performance/speed.html)

Use raw `.gba` files on S3; ZIP extraction requires the whole uncompressed ROM
to fit in available RAM. L/R need a USB controller or additional configured GPIO
buttons on these DIY boards too.

The hardware smoke test executed 121 native RV32 blocks and passed framebuffer rendering, PPA pixel readback,
and state restoration on the v1.3 board. To repeat it, explicitly configure
`idf.py -C gbsp -DRG_GBA_SELFTEST=ON app`; the test uses an original ARM7
program with no copyrighted cartridge header. Restore `RG_GBA_SELFTEST=OFF`
before building a release image. A core status probe verifies
that native RV32 blocks executed.
The original v1.3 P4 does not run the upstream `bexti` stub instruction. This
port disables Zba/Zbb/Zbs/Zcb instruction selection and retains RV32 JIT/RVC;
do not enable those newer ISA options from another board's configuration.
Exactly 1 MiB mirrored mini-ROMs retain the RV32 interpreter compatibility
path. The smoke-test cartridge is 16 MiB.

References reviewed:

- [gpSP RV32 JIT](https://github.com/midworld/gpsp-esp32)
- [mGBA port](https://github.com/SmartArduino/esp-mgba), commit
  `88c29e3e08256fba56f0c987edb672f9456b37f7`: ROM caching, PPA scaling;
  its current board/SDK integration targets S31 and is not copied here.
- [SNES P4 port](https://github.com/fcipaq/snes9x_esp32), commit
  `3bfb27927a20f5e877e9af47ed1670d737e9a358`: separate display/audio work,
  a related SNES9x core, and DSI display output. This SPI panel has a different
  bandwidth limit; replacing SNES9x alone cannot remove that limit.
