# Performance results

Both reference images were built from `2a745797`. The changed builds
use the same ESP-IDF 5.5.5 and GCC 14.2.0 toolchain. Both board families
target **400 MHz**. Rev 1.x uses the experimental clock patch.

The [RV32 comparisons](HOT_PATH_ANALYSIS.md) show less work in the
tested kernels with matching outputs. The largest savings were in the
one-wave PCE case, mute, Genesis mixing and Spectrum rendering. The
[core matrix](EMULATOR_OPTIMIZATIONS.md) records the available regression
checks and the outstanding gameplay scenarios.

## Hardware status

| Target | CPU setting | Baseline FPS | Optimized FPS | Change | Baseline frame time | Optimized frame time | P99 | Status |
| --- | ---: | --- | --- | --- | --- | --- | --- | --- |
| P4 rev 1.x, ILI9488 | 400 MHz | Pending | Pending | Pending | Pending | Pending | Pending | Board unavailable |
| P4X rev 3.1+, ILI9488 | 400 MHz | Pending | Pending | Pending | Pending | Pending | Pending | Board unavailable |

For every emulator on both boards, displayed FPS, rendered FPS, repeated
and dropped frames, audio underruns and overruns, live internal RAM and
PSRAM use, CPU utilization, input latency, gameplay compatibility, power
and temperature are pending. The [memory report](MEMORY_LAYOUT.md)
covers static allocations. The [board procedure](BASELINE_BENCHMARKS.md)
defines the matched tests.

## Native Nestopia throughput

The line-phase test used Zig C++ at `-O3` on a Windows x86-64 host.
Each run measured 3,606 frames at 60.098814 Hz guest rate after a
10-second warmup. The timed work includes core execution and the RGB
conversion. All runs produced 1,920,038 PCM frames, video hash
`086b55489f308e25` and PCM hash `1d84d684e4e4214c`.

| Runs per build | Reference FPS | Current FPS | Change | Reference µs/frame | Current µs/frame |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 5, first run | 6,534.19 | 6,508.59 | −0.39% | 153.04 | 153.64 |
| 5, repeat during builds | 6,151.84 | 5,723.07 | −6.97% | 162.55 | 174.73 |
| 10, alternating on one logical CPU | 6,565.23 | 6,349.07 | −3.29% | 152.32 | 157.51 |

These are medians. The prepared core sources match after line-ending
normalization and the host harness sources match byte for byte. An
alternating control using the same executable for both groups varied
by 2.40% in median throughput during the firmware builds. The host
timings are inconclusive for the frontend changes. This test excludes
the board display, audio queues, clock pacing and storage.

## Host and RV32 correctness

* Nestopia matched upstream per-frame video and PCM and the final states
  across 60,480 stress frames and 1,440 FDS frames. The native tests also
  covered mapper variants, callbacks, PAL, NTSC, ZIP, battery data and
  independent controllers.
* gpSP passed the native suite, nine RV32 ISA configurations and execution
  of the generated test blocks. The encoded sizes were 32,772 bytes for
  RV32 and 20,482 bytes for RVC. Each case matched its original byte hash.
* Snes9x's existing SPC optimization executed 221,194,041 instructions
  against upstream's 348,575,446 over 6,279,897 input clocks. The DSP
  eight-voice case used 72,672,381 against 101,313,057. These are
  regression comparisons to upstream. The DSP tests matched PCM, state
  and echo memory across 30 cases. The JIT, tile, WAI and counter tests
  also passed.
* Audio checks covered PCM order, gain, mute, ramps, buffer wrap,
  producer backpressure, DMA refill, starvation recovery and clock
  restart. Display checks covered queue ownership, PPA geometry, palette
  and RGB565 ordering, scaling, rotation, DMA boundaries and SPI drain.
* The profiler tests covered warmup, accumulator wrap, task migration,
  DMA completion, replay and input attribution, per-core idle time,
  fractional deadlines, changing rates and percentile calculation.
  Board configuration tests covered all twelve P4 and P4X targets.
  Changed sources also passed ESP32 and ESP32-S3 compiler checks.

## Validated images

Each image contains the factory bootloader and eight applications.
The checks covered CRC, target and version, flash bounds, partition
alignment, exact binary contents and the chip and revision headers.
The four changed builds also passed the clock driver, profiling marker,
FreeRTOS runtime statistics and PSRAM configuration checks.

| ILI9488 target | Reference bytes | Performance bytes | Profiling bytes | Free flash after profiling image |
| --- | ---: | ---: | ---: | ---: |
| P4 rev 1.x | 13,422,848 | 13,488,384 | 13,500,672 | 3,276,544 |
| P4X rev 3.1+ | 13,205,760 | 13,209,856 | 13,283,584 | 3,493,632 |

The images use 16 MiB flash. Partition alignment contributes to the
difference between image and app sizes. The reference version is
`2a745797` and the four changed images use `2a745797-perf`.
Each [firmware report](../../tools/performance/firmware.py) includes the
image hash, bootloader hash, app hashes and space left in each partition.

### Application binaries in bytes

| Target | App | Reference | Performance | Profiling |
| --- | --- | ---: | ---: | ---: |
| P4 | factory | 672,832 | 674,448 | 683,312 |
| P4 | launcher | 1,619,968 | 1,621,472 | 1,631,312 |
| P4 | retro-core | 2,886,320 | 2,889,040 | 2,898,640 |
| P4 | prboom-go | 1,199,776 | 1,201,376 | 1,210,736 |
| P4 | gwenesis | 1,369,792 | 1,371,648 | 1,380,896 |
| P4 | fmsx | 995,840 | 997,440 | 1,006,416 |
| P4 | retro-legacy | 2,027,360 | 2,030,528 | 2,039,792 |
| P4 | gbsp | 1,413,088 | 1,415,024 | 1,424,496 |
| P4X | factory | 654,784 | 656,480 | 665,456 |
| P4X | launcher | 1,601,776 | 1,603,216 | 1,613,120 |
| P4X | retro-core | 2,864,208 | 2,866,960 | 2,876,576 |
| P4X | prboom-go | 1,181,168 | 1,182,848 | 1,192,240 |
| P4X | gwenesis | 1,351,184 | 1,353,120 | 1,362,368 |
| P4X | fmsx | 977,184 | 978,880 | 987,872 |
| P4X | retro-legacy | 2,008,848 | 2,011,968 | 2,021,216 |
| P4X | gbsp | 1,394,384 | 1,396,368 | 1,405,824 |
