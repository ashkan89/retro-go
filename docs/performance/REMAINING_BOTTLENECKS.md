# Remaining bottlenecks

Both hardware runs are pending. The ranking below gives the order of
measurements to collect. It does not assert a board-specific limit.

1. **Guest execution.** Compare normal and core mode on the same scene.
   Inspect translation and paging during GBA transitions, SPC and DSP
   during SNES echo, and CPU versus VDP on Genesis. Separate warm cache
   behavior from first use. Check guest state and event timing before
   changing block lengths, dispatch or memory maps.
2. **PCM delivery.** Correlate a gap with the longest producer interval,
   queue minimum, late callbacks and storage activity. Compare the
   actual DMA sample rate with guest time. Check headphones and speaker
   separately. Measure latency before changing buffers.
3. **Graphics.** Compare the same native viewport with smooth scaling.
   Use actual PPA time and software fallback counts. Test the packed
   conversion against a scalar reference on both revisions, including
   odd starts and final pixels.
4. **Bus limits.** Compare no-LCD and normal runs. A full-size SPI
   ST7796 upload occupies at least 30.72 ms at 80 MHz. Measure dirty
   regions, TE stalls, SPI queue occupancy and the final DMA drain.
   The [display calculations](DISPLAY_PIPELINE.md) give the bounds.
5. **Memory.** Track internal and external heap minima, largest blocks,
   JIT allocations, ROM cache growth and the main stack watermark.
   Measure aligned and offset reads in isolation before changing XiP,
   cache geometry or placing more code in IRAM.
6. **Scheduling.** Compare core idle percentages with the audio,
   display and input sections. Check contention before changing task
   priorities. Candidate work for the second core includes immutable
   raster conversion and background reads with explicit buffer ownership.
7. **Storage and services.** Test cold ROM loads, saves, repeated
   directory scans, hosted Wi-Fi, USB, and simultaneous audio and LCD
   traffic. Separate SD access time from filesystem and decompression
   work.

## Acceptance

Use native speed, a P99 within the native period where achievable,
zero audio gaps or queue timeouts, correct frame output and consistent
save/load results. Also check sustained drift, input latency, free heap
trend, watchdogs, crashes and thermal stability. Use 30–60 minute
sessions for representative games. A 60 Hz period is 16.67 ms and a
50 Hz period is 20 ms. Record frames that miss the actual per-core
budget. For a missed target, compute the deficit as
`100 × (native FPS - emulation FPS) / native FPS` and identify the
limiting stage using paired captures.

The current data supports kernel-level decisions. Hardware crossover
thresholds, contention, power, temperatures, long-run stability and
gameplay deficits remain open. See the [board procedure](BASELINE_BENCHMARKS.md).
