# Reproducing the baseline and board runs

The baseline is Git `2a745797` with its pinned submodules. Use a separate
checkout and the same ESP-IDF 5.5.5, RISC-V GCC 14.2.0, board and compiler
settings for both trees. The reference firmware uses the original
`--release-build` command. The new `performance` profile uses release
settings. Use the same version string when comparing byte sizes. The
captured builds used `2a745797` and `2a745797-perf`.

```sh
git worktree add --detach ../retro-go-base 2a745797
git -C ../retro-go-base submodule update --init --recursive
python tools/performance/bench.py rv32 --baseline ../retro-go-base > rv32.jsonl
python tools/performance/test.py
python tools/performance/test_profile.py
```

The RV32 runner compiles freestanding tests and runs QEMU virt with
`-icount shift=0,sleep=off`. Each test reads `minstret` around its work.
The runner compares hashes, emitted byte counts or the entire output
against a scalar implementation. Add `--cc` and `--qemu` when the tools
are outside PATH. These measurements describe the tested kernels.

## Native Nestopia

The checked-in line-phase ROM is in the Nestopia submodule. The runner
uses the same core, direct RGB output and 32 kHz sound on the host. A
local FDS BIOS can be supplied through `--bios` for FDS. The same
`--manifest` can be used in both trees.

```sh
python tools/performance/bench.py host --root ../retro-go-base --rom retro-core/components/nestopia/upstream/source/nes_ntsc/tests/1.line_phase.nes --revision 2a745797 --build baseline --repeat 5 > before.jsonl
python tools/performance/bench.py host --rom retro-core/components/nestopia/upstream/source/nes_ntsc/tests/1.line_phase.nes --revision 2a745797 --build perf --repeat 5 > after.jsonl
python tools/performance/bench.py compare before.jsonl after.jsonl
```

The original tool emits raw core and blit time. The comparison uses
`frames / (core_seconds + blit_seconds)` and the matching workload,
compiler, optimization level, replay, BIOS and output hashes. Host
measurements exclude I²S, the LCD, storage waits and pacing.

## Physical runs for each board

Build the four images with the [build instructions](../../BUILDING.md).
Use [revision checks](REVISION_COMPATIBILITY.md) before testing. For
each board, run an original release and a new performance image under
the same normal gameplay conditions. Capture the original firmware's
available counters and the new profiling image's detailed counters.
Nestopia supports the same native replay and CSV on the original release.
For other cores the original image lacks the shared replay hook. Use an
identical input trace from an external USB controller for release comparisons.
Record the timing and scope of each measurement.

Prepare a test card with local homebrew or legally supplied images.
Start each run from a fresh game with the same settings, BIOS and saves.
Use isolated storage for test saves and disk writes. Keep the same panel,
backlight, scaling, filter, frameskip, speed, output route, sample rate,
Wi-Fi and controller configuration. Record the board and build identities.

```sh
python tools/performance/bench.py prepare test.gba --core gba --warmup 10 --seconds 60 --event 120,20 --event 122,0 --event 180,100 --event 186,0
python tools/performance/bench.py parse serial.log --rom test.gba --manifest test.gba.bench --revision 2a745797 --build profiling > after.jsonl
```

The manifest is adjacent to the image and created exclusively. Move an
existing manifest aside before preparing a new one. Use the logical Retro-Go
hex mask for generic replays. Start is `20`, A is `100`, Right is `2`
and zero releases all keys. Events persist until the next event. Frame
indices start at zero and include warmup. Nestopia uses its NES mask
with A at `1`, Start at `8`, Right at `80` and a third event field for
FDS disk side. Use `--core fds --event 180,0,1` for a valid second side.
Nestopia writes `ROM.bench.v3.csv` in addition to the profiling serial
record. A CSV capture requires `--chip` in major × 100 + minor format
and `--target`. Preserve the original CSV for load and disk timings.

The prepared ILI9488 runs in `build/performance/<target>/board-run/`
contain the local line-phase ROM and a normal manifest. Each mode
subdirectory contains a replacement manifest for the same ROM. Use
one manifest at a time and retain each CSV and serial log separately.

Collect five runs per scenario. Alternate baseline and changed builds
when feasible. Use `normal` for pacing and audio, `no-lcd` to remove
display output, `no-audio` for video without the sink and `core` to
disable both outputs. A generic core still performs its normal internal
render and synthesis work. Doom retains its own clock. Use `unprofiled`
to estimate instrumentation cost with stage and interval sampling off.
The production profile provides the fully compiled-out comparison.

Run each representative stress case for 30–60 minutes. The shared
manifest accepts up to 3,600 seconds. Nestopia accepts 600 seconds
per replay. Use consecutive 600-second captures and a separate continuous
play session for NES and FDS. Include idle, scrolling, dense sprites,
mixing, disk access, cold loads and save/load cycles. Record the exact
scene and input trace for each row in the [core matrix](EMULATOR_OPTIMIZATIONS.md).

`compare` requires matching workload hashes, replay, starting state,
hardware, mode, frame count and reported settings. It checks available
output hashes before computing medians. Keep raw records for the worst
frame, queue excursions and dropped-frame totals. A changed input
sequence or a different audio sink needs its own comparison.
