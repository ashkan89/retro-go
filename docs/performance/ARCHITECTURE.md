# Performance architecture

The launcher selects an app partition and passes the ROM path and settings
to its frontend. The factory partition handles recovery and firmware updates.
A game runs one frontend with the shared Retro-Go services. The
[build matrix](../../BUILDING.md) maps systems to applications.

| Execution context | Work | Synchronization |
| --- | --- | --- |
| Main task, CPU 0 | Guest execution, input sampling, PCM production, frame submission | Native frame boundaries and audio queue backpressure |
| Display task, normally CPU 1, priority 6 | Scaling, dirty detection, panel staging and DMA | Single outstanding source, release event, panel lock |
| Input task, CPU 1, priority 6 | Controller state | Frontend reads published player state |
| I²S interrupt, CPU 0 | Refill the completed descriptor | Internal ring and producer notification |
| Audio helpers, CPU 1 | Jack detection or worker when the backend requires it | Device lock and queue space |
| Doom sound task, CPU 1, priority 8 | Mix sound independently of game ticks | Sound lock and PCM submission |
| System monitor, CPU 1, priority 5 | Statistics, indicators, watchdog and live reports | One-slot report queue |

The [board settings](../../components/retro-go/targets/esp32-p4-n16r32-ili9488/config.h)
and [common affinity defaults](../../components/retro-go/config.h) control
placement. A display task can reuse a source only after its last read.
A separate panel buffer stays owned by the driver through DMA completion.
The audio callback runs from IRAM and shares its ring with the producer.
The emulator owns the mutable guest state. This preserves CPU, interrupt
and sound register ordering while the display and DMA operate in parallel.
[IDF 5.5.5 SMP scheduler](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/system/freertos_idf.html)

## Pacing

The [frame clock](../../components/retro-go/rg_frame_clock.h) carries a
32-bit fractional microsecond across ticks. The P4 system retains native
rates for Nestopia, Gnuboy and gpSP. Lynx updates the period from audio
length while preserving the previous deadline. Game & Watch groups 128 Hz
machine steps into display ticks. Doom has its own 35 Hz simulation clock.

With I²S, queue backpressure supplies the cadence. The main task subtracts
its own audio wait from the work estimate used for automatic frameskip.
For other sinks the P4 clock waits only for the remaining frame budget.
A stall longer than two periods rebases the deadline. Speed changes,
reset, load and menu transitions also rebase the clock. Manual skips
control presentation cadence. A late frame still advances guest state.

## Measurement

The [profiler](../../components/retro-go/rg_perf.c) is enabled by
`--perf-profile profiling`. A performance build removes the scopes,
counter fields, replay hook, overlay and FreeRTOS runtime statistics.
The older `profile` command instruments functions and has a different
cost model.

* Live windows cover about five seconds. The monitor prints one
  `RG-PERF` line and per-stage `RG-STAGE` lines. The game menu's
  **Performance overlay** displays emulation and LCD FPS, P99, CPU
  utilization, gaps and drops. Disable it for repeatable measurements.
* Replay windows use a fixed number of guest ticks. Warmup is excluded.
  The final report waits for display source release and drains the panel.
  Live windows can have outstanding transfers at either boundary.
* The profiler uses the IDF cycle counter for scope totals, discards
  cross-core scopes and handles counter wrap with unsigned subtraction.
  A scope includes preemption and waits. Nested totals overlap. A frame
  drains the 32-bit producer counters into 64-bit totals.
* The interval histogram has 100 µs bins. P50, P95 and P99 are bucket
  lower bounds. Intervals of at least 100 ms use the actual maximum for
  the overflow bucket. Deadline misses compare each interval with the
  current frame budget. CPU utilization uses per-core idle time over
  the same wall interval.
* `frames` counts guest ticks, `raster` counts frontend render events,
  `submitted` counts queued frames, and `completed` counts changed
  updates after panel-buffer reclamation. `unchanged` counts updates
  with no changed pixels. A panel refresh between uploads cannot be
  observed from these counters. Input latency runs from a sampled key
  transition to completion of an associated changed upload.

See the [capture and comparison guide](BASELINE_BENCHMARKS.md) and
[results](FINAL_BENCHMARKS.md).
