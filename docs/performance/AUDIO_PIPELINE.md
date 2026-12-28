# Audio pipeline

The emulator generates signed stereo PCM at its native rate or at a
frontend-specific output rate. [rg_audio.c](../../components/retro-go/rg_audio.c)
selects the route, serializes device changes and counts failed submissions.
The [I²S driver](../../components/retro-go/drivers/audio/i2s.c) converts
gain and enqueues frames. The cache-safe EOF callback refills the completed
DMA descriptor from the [ring](../../components/retro-go/drivers/audio/i2s_dma_stream.h).
The ISR wakes a waiting producer when the requested space is available.
[IDF 5.5.5 I²S](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/peripherals/i2s.html)

| Configuration | Ring frames | DMA descriptors × frames | DMA duration at 32 kHz |
| --- | ---: | ---: | ---: |
| Rev 1.x ILI9488 | 2,048 | 8 × 192 | 48 ms |
| Rev 3.x ILI9488 | 2,048 | 8 × 128 | 32 ms |
| gpSP on either P4 | 4,096 | 4 × 128 | 16 ms |

Ring capacity is additional headroom. It varies in time with occupancy and
sample rate. The gpSP configuration gives the producer more room during
translation and shortens the hardware pipeline. Headphone detection, the
amplifier, volume and the 5 ms ramp remain route-specific.

## Work reduction

Stable gain converts directly into contiguous ring spans, splitting at the
wrap point. Mute clears those spans. The changing-gain path preserves
the original per-sample ramp and signed rounding. The [PCM benchmark](../../tools/performance/pcm.py)
checks 24 batches of 533 stereo frames starting near the ring boundary.
The 50% and 83% paths each saved 31.77% of instructions. Mute saved 51.74%.
The alternating ramp saved 2.65%. Every output hash matched the reference.

[Gwenesis](../../gwenesis/main/main.c) processes complete YM2612 and PSG
pairs between checkpoints. An odd sample carries into the next checkpoint
or frame. The mixer averages before saturation, retains negative rounding
and emits the same two channels. [PCE-Go](../../retro-core/components/pce-go/psg.c)
keeps the oscillator state and skips inactive channels. SMS Plus, fMSX
and the legacy SNES paths retain their fractional sample budgets.

## Reading the counters

* `pcm` counts submitted sample frames. `dma_frames` counts PCM supplied
  to DMA on refill. `dma_hz` is the refill rate over the measurement window.
  Startup prefill and samples still queued at the end can offset these counts.
* `gaps` counts transitions into a short refill after playback starts.
  `silence` counts padded sample frames. `late` counts callbacks separated
  by more than 1.5 descriptor periods.
* `overruns` counts timed-out waits for ring space. `waits` includes normal
  queue backpressure. `errors` and `failed` capture driver errors and failed
  submissions separately. `qmin` and `qmax` sample occupancy at frame
  boundaries. `dma_us` is cumulative callback work.
* For normal playback require zero gaps, silence, overruns, errors and
  failed submissions after warmup. Compare rate and occupancy trends
  against guest time. Use a recorded audio signal to assess pops, drift
  and route changes. These physical checks are pending.
