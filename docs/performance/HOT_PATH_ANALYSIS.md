# Hot paths

The [RV32 sweep](../../tools/performance/bench.py) compared the same
inputs on the reference and current code. Results measure retired
instructions under QEMU virt. Absolute savings are meaningful within
a case. The workloads cover different amounts of guest work.

| Workload | Reference | Current | Reduction | Correctness check |
| --- | ---: | ---: | ---: | --- |
| PCE one active wave, 128 batches | 1,990,469 | 539,001 | 72.92% | PCM and PSG state |
| PCE six waves | 2,523,541 | 2,461,450 | 2.46% | PCM and PSG state |
| PCE noise | 2,497,772 | 2,467,168 | 1.23% | PCM and PSG state |
| PCE DDA | 2,520,427 | 2,460,013 | 2.40% | PCM and PSG state |
| Genesis FM and PSG, 32 frames | 860,272 | 613,584 | 28.68% | PCM, sample count |
| Genesis FM only | 804,672 | 525,376 | 34.71% | PCM, sample count |
| Genesis PSG only | 835,872 | 509,920 | 39.00% | PCM, sample count |
| Genesis silence | 773,472 | 400,480 | 48.22% | PCM, sample count |
| I²S steady gain, 24 batches | 320,304 | 218,559 | 31.77% | Stereo PCM |
| I²S mute | 320,304 | 154,567 | 51.74% | Stereo PCM |
| I²S changing gain | 339,984 | 330,984 | 2.65% | Stereo PCM |
| Gnuboy CB, slow bus | 5,403,599 | 5,239,759 | 3.03% | Registers, cycles, bus, memory |
| Gnuboy CB, mapped bus | 5,356,744 | 5,193,672 | 3.04% | Registers, cycles, bus, memory |
| gpSP RV32 encoder | 411,704 | 395,318 | 3.98% | Code bytes and execution |
| gpSP fixed-width region | 428,090 | 411,704 | 3.83% | Code bytes and execution |
| gpSP RVC encoder | 804,974 | 797,804 | 0.89% | Code bytes and execution |
| gpSP RVC, halfword offset | 804,974 | 797,804 | 0.89% | Code bytes and execution |

The Genesis test feeds signed FM and PSG inputs through the production
mixer at uneven checkpoints. It crosses the 256-frame output limit,
repeats empty checkpoints and alternates 889 and 1,061 inputs. The
gpSP test emits 8,192 operations plus a return and executes the result.
Its measurement covers encoding. Gnuboy tests 256 CB operations × 256
operand values with both memory paths.

## Pixel kernels and compiler choice

The reference here is the scalar implementation inside the
[pixel test](../../tools/performance/kernels.py). Each comparison verifies
every output pixel. Spectrum draws a complete 320×240 frame.

| Kernel | Flags | Reference | Current | Reduction |
| --- | --- | ---: | ---: | ---: |
| 65,536 palette lookups, aligned | -O2 | 524,299 | 458,780 | 12.50% |
| Same, offset by one pixel | -O2 | 524,299 | 458,779 | 12.50% |
| Spectrum normal | -O2 | 920,428 | 660,601 | 28.23% |
| Spectrum flash | -O2 | 933,260 | 673,433 | 27.84% |
| Spectrum normal | -O3 | 571,223 | 374,809 | 34.38% |
| Spectrum flash | -O3 | 601,551 | 402,034 | 33.17% |
| Spectrum normal | -Os | 1,079,028 | 657,731 | 39.04% |
| Spectrum flash | -Os | 1,088,652 | 667,355 | 38.70% |

The lowest absolute instruction count for the Spectrum renderer was
at `-O3`. Apply it to that source on P4. The packed palette loop had
essentially identical counts at `-O2` and `-O3`. Retain local compiler
options in other components. A separate mono duplication experiment
increased the 65,536-sample count from 393,227 to 458,763 at `-O2`.
The original stereo assignments remain in use.

## Ranking a board capture

Sort `stages` by cycles per frame. Check each scope's call count and
maximum before attributing a spike. Guest time can include PPU, sound,
translation and page faults. Display work overlaps the main task.
Subtract the recorded producer wait only from the same thread's work.
Compare the same scene under normal, no-LCD, no-audio and core settings.
Cache misses, PSRAM bandwidth and per-emulator gameplay rankings remain
pending hardware measurements.
