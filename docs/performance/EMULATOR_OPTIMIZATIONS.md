# Emulator coverage

The [profiling build](ARCHITECTURE.md) measures each frontend. The table
distinguishes code exercised on the host or RV32 from board workloads
still awaiting a capture. Use the same input sequence and initial state
for all runs. The [hot-path results](HOT_PATH_ANALYSIS.md) give the
measured work reductions.

| Core | Execution path and change | Regression evidence | Board workload |
| --- | --- | --- | --- |
| Nestopia NES, FDS | Native NTSC/PAL cadence, guest, PPU and APU scopes. Retain direct PRG reads, RGB output and native replay. | Matched upstream video, PCM, states and disk events | Scrolling, sprite limit, mapper switches, FDS side changes |
| Nofrendo | Guest and raster scopes on the alternate NES backend | Timing, sprite, background, mapper and noise checks | NTSC/PAL with the same NES inputs |
| Gnuboy GB/GBC | CB dispatch, page-crossing word accesses, fractional rate | Exhaustive CB operands, all bus addresses, LCD-off sound | DMG, CGB banking, LCD off, speed switch |
| gpSP GBA | Aligned RV32 emission, safe halfword fallback, JIT allocation guard, translation and paging scopes | Native and nine ISA configurations, execution of emitted blocks | ARM/Thumb switches, DMA, writable code, large ROM paging |
| Snes9x full | Guest, PPU, APU, SPC and DSP scopes. Check executable PSRAM before enabling native blocks. | JIT, priority, tiles, SPC and DSP checks | Mode 7, color math, HDMA, enhancement chips, echo |
| Legacy Snes9x | Guest and raster scopes with existing sample pacing | PAL and NTSC scanline batches | PAL and NTSC, save/load, layered scenes |
| Gwenesis MD | Complete-pair FM/PSG mixing, carry across checkpoints, combined CPU and VDP scopes | PCM equivalence, PAL and NTSC sample counts | Dense sprites, scrolling, FM and PSG together |
| SMS Plus SMS, GG, ColecoVision | Guest and raster scopes, shared PCM and display paths | PSG timing and audio batches | Banking, tile changes, stereo, keypad |
| PCE-Go | Skip idle PSG channels and preserve phase. Separate HuC6280 and raster timing. | Wave, DDA, noise, PCM and state checks | Sprites, six channels, noise and rapid register changes |
| Handy Lynx | Preserve frame-clock phase across variable audio lengths. Queue PCM before display wait. | Clock and submission tests, target compilation | Variable rate, rotation, sprites |
| GW Emulator | Separate guest steps and display ticks, profile blits | Frame scheduler and target compilation | Segment changes, alarm, soft keys |
| fMSX | Initialize the first work interval, measure guest work between VDP callbacks | Long-uptime frame accounting, PAL and NTSC intervals | Scrolling, disk access, keyboard, PSG |
| Spectrum | Write borders once and specialize the renderer for P4 | Every output pixel with and without flash | Border, flash, beeper, snapshot restore |
| Stella | Packed palette expansion, shared legacy guest scope | Palette alignment and tail checks | TIA color changes, NTSC/PAL, sound |
| ProSystem | Packed palette expansion, shared legacy guest scope | Palette alignment and tail checks | MARIA display lists, bank changes, POKEY |
| PrBoom | Measure game ticks, raster work and explicit presentation skips independently | Presentation policy and target compilation | Dense map, wipes, music and SFX |

The two P4 profiles select Nestopia and full Snes9x by default.
Nofrendo and legacy Snes9x use the existing backend selections. The
alternative NES backend uses Retro-Go key masks for shared replays.
For that build, prepare a generic manifest with the same event format
as the GBA example. Record the selected backend with the capture.

## JIT correctness

The [gpSP encoder](../../gbsp/components/gpsp/core/riscv/rv32_codegen.c)
uses an aligned word path for naturally aligned instructions. Compressed
blocks can start at a halfword boundary. Fixed regions, patch offsets and
emitted bytes must match the reference. The [P4 platform](../../gbsp/main/platform.c)
publishes dirty data, invalidates the instruction cache and executes
`fence.i` before using generated code. The [SNES JIT](../../retro-core/components/snes9x-full/rv32_jit.inc)
checks timing, block boundaries and mapping before execution. Both use
fallbacks when executable memory is unavailable.

The native tests cover ARM conditions, shifts and rollback. The RV32
matrix checks ARM and Thumb flow alignment with compressed and optional
extensions. For board validation include self-modifying guest code,
bank remaps, reset, state restore and exhaustion of the code arena.
Compare state and PCM against an interpreter run for the same workload.
