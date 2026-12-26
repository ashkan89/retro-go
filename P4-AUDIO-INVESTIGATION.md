# ESP32-P4 game audio timing

Baseline revision `3cef3b7f` · ESP-IDF 5.5.5 · six P4 and six P4X targets

## Board results for gpSP

The board on COM3 identified itself as an ESP32-P4 rev 1.3. I tested the ILI9488 16-bit i80 target with 400 MHz CPU, 200 MHz PSRAM, Smooth scaling to 480×320, 32,768 Hz speaker output, Auto frameskip and 1× speed. The two 8 MiB games ran from PSRAM. Both had zero ROM page loads. The board assigned the audio GDMA completion interrupt to CPU 0 at level 1.

Each pair below used the same scripted inputs for 3,600 frames. The original measurements used the repository's whole-frame audio and Auto frameskip policy. The revised measurements used quarter-frame mixing, a local render budget, JIT table maintenance and the larger software queue. The numbers count PCM padding in the DMA callback, including recovery time. A skipped raster and an unchanged LCD image are separate events.

| Replay | DMA gaps | Silent stereo frames | Longest interval between submissions | Skipped rasters | Changed LCD updates |
|---|---:|---:|---:|---:|---:|
| Crash Bandicoot – The Huge Adventure, baseline | 1 | 236 | 59.3 ms | 8 | 2,877 |
| Crash, revised | 0 | 0 | 24.7 ms | 14 | 2,896 |
| Need for Speed – Most Wanted, baseline | 9 | 9,961 | 142.8 ms | 929 | 1,119 |
| Need for Speed, revised | 2 | 4,474 | 53.8 ms | 718 | 1,267 |

Both games produced 1,974,794 stereo frames in each run, with zero late EOF events and zero driver write errors. In Need for Speed, both remaining gaps occurred in the same one-second interval as a 135 ms emulator frame and 1,083 JIT translations. The revised run cut padding from 304 to 137 ms. The race still has a visible slowdown during that transition. Crash skipped six more rasters and presented 19 more changed images. One LCD GDMA descriptor warning appeared in the revised Crash run with no corresponding audio gap.

The [P4 gpSP adapter](gbsp/main/main.c#L347) now uses the native 59.73 Hz budget for Auto frameskip and schedules [JIT table maintenance](gbsp/components/gpsp/core/cpu_threaded.c#L8193) when a frame used less than half its budget. The [audio checkpoints](gbsp/components/gpsp/core/libretro/libretro.c#L704) advance the mixer at scanlines 57, 114 and 171. A trial that only drained already-rendered PCM left the Crash dropout unchanged. The final build also limits Auto to two consecutive skipped rasters to prevent a stalled display under sustained overload. The replay measurements precede that last limit.

The [P4 GBA build](components/retro-go/drivers/audio/i2s.c#L131) uses 4,096 software frames and four 128-frame descriptors. At 32,768 Hz this gives 125 ms of software capacity and 15.625 ms in DMA. The combined capacity increases by 31.25 ms compared with the original v1.x GBA configuration. This trades more audio latency for protection against stalls. The tables below describe the original target defaults.

The normal GBA binary was flashed and hash-verified at `0xb80000`. The console returned to the launcher and mounted the SD card. The local [build](components/retro-go/CMakeLists.txt#L38) uses the repository's release clock patch on pre-v3 400 MHz ESP-IDF 5.5.5 builds. The stock SDK rejected the 400 MHz selection on this chip during startup. The launcher reported a separate ESP-Hosted SDIO initialization error. The original GBA image is in `build/ili9488-audio/gbsp-original.bin`.

## What causes the audible gaps

The strongest explanation for a dropout during a heavy scene is **late delivery of emulated samples**. Most cores generate sound inside the same execution loop that emulates the CPU and draws the game. A slow frame delays the next batch of PCM. The I²S peripheral continues reading at its fixed rate. When the interrupt runs out of prepared PCM, it writes zeros and waits for a reserve to build up again. This can turn a short scheduling miss into a much longer audible interruption.

I reproduced this mechanism with the production refill code and a simulated clock, then confirmed it in the two GBA replays above. Slow display refresh, late interrupt service and a failed submission have different signatures.

## Hardware and scheduling

The six `esp32-p4-n16r32-*` profiles define their own audio settings. The six `esp32-p4x-n16r32-*` profiles include the matching P4 display header and [the WT9932P4C61 board header](components/retro-go/targets/wt9932p4c61-tiny/board.h). I checked all 12 target defaults and the generated P4 and P4X ILI9488 retro-core configurations.

| Setting | P4 | P4X |
|---|---:|---:|
| Configured silicon range | 1.0–1.99 | 3.1–3.99 |
| CPU | 400 MHz, experimental override | 400 MHz |
| HEX PSRAM with code and constants in PSRAM | 200 MHz | 250 MHz |
| I²S source | 40 MHz crystal | 160 MHz PLL |
| Internal PCM ring | 2,048 stereo frames | 2,048 stereo frames |
| DMA descriptors | 8 × 192 frames | 8 × 128 frames |
| Completion interval at 32 kHz | 6 ms | 4 ms |
| Time to reuse a completed descriptor, approximately | 42 ms | 28 ms |
| Ring plus all DMA capacity at 32 kHz | 112 ms | 96 ms |
| Late callback threshold at 32 kHz | >9 ms | >6 ms |

The P4X profile excludes rev 3.0. All six older profiles enable `CONFIG_ESP_FORCE_400MHZ_ON_REV_LESS_V3`. Espressif specifies 360 MHz for the older family and requires qualification for the experimental setting. For a v1.x board, verify the chip qualification and compare the same scene at 360 MHz if needed. The fixed I²S sources make CPU frequency and sample clock separate variables. [Revision guide](https://documentation.espressif.com/esp32-p4-chip-revision-v3.x_user_guide_en.pdf) · [CPU configuration](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_system/port/soc/esp32p4/Kconfig.cpu) · [P4 I²S clocks](https://github.com/espressif/esp-idf/blob/v5.5.5/components/hal/esp32p4/include/hal/i2s_ll.h)

| Work during gameplay | CPU | FreeRTOS priority |
|---|---:|---:|
| ESP-IDF main task, emulator, most sound synthesis and gain | 0 | 1 |
| I²S0 transmit completion and PCM copy | 0 | Interrupt |
| Display worker, scaling, staging and LCD submission | 1 | 6 |
| Input polling | 1 | 6 |
| USB host, HID and XInput tasks when enabled | 1 | 7 |
| HID driver when enabled | 1 | 8 |
| Doom music and effects mixer | 1 | 8 |
| System monitor | 1 | 5 |

Both use a 1 kHz FreeRTOS tick. ESP-IDF system tasks can preempt the game. The launcher has its own media configuration. In game builds, `RG_TASK_AFFINITY_AUDIO=1` places audio helper tasks on CPU 1. The DMA path bypasses the priority-9 writer. The current targets omit a headphone detect input, so the conditional jack polling task also stays off. P4X parallel panels use GPIO 46 for display data and omit the headphone route. [Task defaults](components/retro-go/config.h) · [System initialization](components/retro-go/rg_system.c) · [ESP-IDF priorities](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_system/include/esp_task.h)

**Interrupt priority needs a runtime check.** The driver requests level 2 and opens the channel on CPU 0. ESP-IDF 5.5.5 uses AHB GDMA on the P4. Its I²S GDMA branch passes the cache-safe flag but omits the requested priority. GDMA allocates with `ESP_INTR_FLAG_LOWMED`. The specific priority depends on the allocator. This explains the discrepancy with the level-2 statement in AUDIO.md. Capture `esp_intr_dump(stdout)` once after initialization to verify the actual assignment. [I²S allocation](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_driver_i2s/i2s_common.c) · [GDMA allocation](https://github.com/espressif/esp-idf/blob/v5.5.5/components/esp_hw_support/dma/gdma.c) · [Interrupt diagnostics](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-reference/system/intr_alloc.html)

## The sample path

1. [rg_audio_submit](components/retro-go/rg_audio.c#L195) accepts signed 16-bit stereo pairs. It waits up to 10 ms for the device mutex, checks the route and submits synchronously. A failed lock or driver submission increments `failedSubmissions`. The public call returns void. `totalSamples` includes attempted frames.
2. [driver_submit](components/retro-go/drivers/audio/i2s.c#L1249) reserves space for the entire batch before publishing. The producer scales both channels, with a 5 ms ramp for gain changes, or copies directly at unity gain. The 8 KiB ring is internal SRAM. A full ring blocks the producer until enough space opens or the 100 ms timeout expires. A timeout increments `writeErrors`.
3. [The IRAM callback](components/retro-go/drivers/audio/i2s.c#L216) runs at DMA end-of-frame (EOF). It copies ready stereo words into the completed descriptor, zero-fills any shortfall and wakes a waiting producer when its requested space is available. The IDF driver handles cache synchronization. The ISR has no game state from which to synthesize missing audio.
4. [The refill policy](components/retro-go/drivers/audio/i2s_dma_stream.h#L76) enters buffering after any short descriptor. At 32 kHz it waits for 1,024 frames, or for 1,024 frames of waiting time while some PCM is pending. This is roughly 32 ms, rounded to callback intervals. A small isolated batch can still play. With no PCM pending, silence continues until data returns. The first short descriptor can end abruptly because the volume ramp applies to submitted samples.

**The relevant reserve is the queue depth at the next refill.** At 32 kHz a full software ring covers 64 ms. A ring with 256 frames covers 8 ms. The DMA descriptors already contain future output. They delay when a zero-filled block reaches the speaker, but the normal callback never revises that block after new samples arrive. The 96/112 ms combined capacities therefore overstate the producer's stall tolerance.

For a 60 Hz core, one frame supplies about 533 stereo pairs at 32 kHz. A sustained 20 ms frame produces about 26,667 pairs/s, leaving a deficit of 5,333 pairs/s. A full 2,048-pair ring would last about 384 ms under continuous delivery. Whole-frame batches and discrete refill deadlines can cause a gap sooner. At 2× speed, the same software ring covers only 32 ms. Other normal rates also change the margin, including 62.5 ms at 32,768 Hz for GBA and 92.9 ms at 22,050 Hz for Doom.

## Host experiment

I used the production `driver_submit`, `stream_refill` and `i2s_refill_on_sent` with the stubs from [test_p4x_audio_stream.py](tools/test_p4x_audio_stream.py). Each run started with 2,048 frames queued and covered 180 emulated frames. A simulated producer delivered the difference between successive cumulative sample totals at 32 kHz and 60 Hz. A full queue delayed publication to the next EOF with enough space. Every EOF arrived exactly on time. Each case used a fixed amount of work per frame. The spike cases added time once, before frame 10's first batch. Frameskip was held constant to isolate the queue.

| Work per game frame | Delivery | P4 first gap / gaps / zero frames | P4X first gap / gaps / zero frames |
|---|---|---:|---:|
| 12 ms | Whole frame | 0 gaps | 0 gaps |
| 12 ms plus one 40 ms stall | Whole frame | 0 gaps | 0 gaps |
| 12 ms plus one 60 ms stall | Whole frame | 216 ms / 1 / 640 | 216 ms / 1 / 704 |
| 18 ms | Whole frame | 648 ms / 11 / 6,571 | 632 ms / 11 / 6,528 |
| 20 ms | Whole frame | 300 ms / 28 / 17,942 | 300 ms / 24 / 17,899 |
| 20 ms | Four equal batches | 348 ms / 18 / 17,819 | 348 ms / 19 / 17,686 |
| 24 ms | Whole frame | 168 ms / 44 / 41,259 | 168 ms / 44 / 41,259 |

The first-gap time is the callback timestamp. At 20 ms, both profiles inserted about 560 ms of silence over 3.6 seconds. Breaking up the submissions reduced the number of interruptions but left almost the same total silence. A single 60 ms stall caused 20–22 ms of padding in this schedule. These are simulated timings, with no board, bus contention or actual ROM execution.

The repository's P4X stream, emulator audio, legacy SNES, Nestopia mixer division, audio queue and DMA tests all passed with Zig 0.14.1. The standalone 192-frame test covers cold start and alternating producer delays. The added experiment exercised both sizes under the same sustained load.

## Rendering and pacing

All 12 profiles use asynchronous display handling. [rg_display_submit](components/retro-go/rg_display.c#L1006) can skip a busy presentation or copy the source to a PSRAM snapshot on the caller. Borrowed surfaces avoid that copy, but require lifetime management. A source may be released after staging, before the final transfer finishes. Changing dimensions can force a blocking synchronization.

| Panel on either revision | Configured link | Ideal full RGB565 transfer |
|---|---|---:|
| ILI9341, 320×240 | 40 MHz SPI | 30.72 ms |
| ST7789, 320×240 | 80 MHz SPI | 15.36 ms |
| ST7789V2, 300×240 | 80 MHz SPI | 14.40 ms |
| ST7796, 480×320 | 80 MHz SPI | 30.72 ms |
| ILI9488, 480×320 | 20 MHz 16-bit i80 | 7.68 ms |
| ST7796S, 480×320 | 13⅓ MHz 16-bit i80 | 11.52 ms |

The estimates exclude command overhead, DMA gaps, scaling and synchronization. An ILI9341 full frame takes almost two 60 Hz periods. Even a 256×224 NES image takes 22.94 ms on that link. In Auto, dropping an LCD update can preserve game timing. On several ports manual frameskip 0 waits for the display, which can delay the next audio batch.

The [SPI driver](components/retro-go/drivers/display/ili9341.h#L110) selects the display core for completion interrupts. The [i80 driver](components/retro-go/drivers/display/lcd_i80.h#L52) can wait about 25 ms for a tearing-effect signal on CPU 1. PPA scaling blocks its caller on the display worker. Busy scenes dirty more rows, and unsupported scaling uses software. The emulator still performs its own raster work on CPU 0. Both cores and display DMA share PSRAM traffic with executable code and data. This contention is a plausible contributor that needs a matched scene comparison.

[Frame work](components/retro-go/rg_system.h#L288) subtracts recorded main-task audio queue waits. The [system monitor](components/retro-go/rg_system.c#L669) checks roughly once a second after startup. For eligible cores it raises frameskip when speed falls below 96% and busy time exceeds 85%. The [P4 frame debt](components/retro-go/rg_system.c#L1344) also allows a one-frame skip when work is over budget and debt is positive on participating ports. A short burst can drain the ring before the monitor reacts. Neither policy reads the audio low-water mark.

## Emulator-specific findings

| Core | Audio handoff and timing exposure |
|---|---|
| [Nestopia](retro-core/main/main_nestopia.cpp#L685), default NES | One batch after `Execute`, mono expanded to stereo. The CPU and PPU must complete first. Auto can omit RGB writes using render debt, but PPU timing still runs. Manual presentation can block the following frame. |
| [Nofrendo](retro-core/components/nofrendo/nes/nes.c#L94), alternate NES | Quarter-frame APU batches plus remainder. Display-only Auto keeps the raster for sprite and mapper behavior. |
| [Full Snes9x](retro-core/main/main_snes_full.cpp#L85), default SNES | The [build](retro-core/components/snes9x-full/CMakeLists.txt#L197) changes the upstream scanline APU threshold from 48 to 256 sample values, about 4 ms of stereo. Both generated builds use 256. The adapter drains up to 256 stereo pairs per call. SPC700, DSP, CPU and PPU share execution. The frontend packs completed pixels and uses its own render debt, forcing a draw after five unpresented frames. |
| [Legacy Snes9x](retro-core/main/main_snes.c#L304) | Scanline mixing in roughly quarter-frame batches, with fractional PAL/NTSC counts. The optional Blargg path uses a samples-ready callback. |
| [gpSP](gbsp/components/gpsp/core/libretro/libretro.c#L671), GBA | 32,768 Hz, about 549 pairs per frame. The P4 path now drains in quarters and retains 256 stereo pairs internally. A [10-second SRAM check](gbsp/main/main.c#L402) runs outside measured frame work. Changed data triggers a synchronous write. Check for periodic stalls. |
| [Gnuboy](retro-core/main/main_gbc.c#L268), GB/GBC | The buffer threshold is 160 **16-bit values**, or 80 stereo pairs. The remaining audio precedes RGB output. The LCD-off path still advances sound. The integer divider of 66 gives about 31,775 pairs per emulated second at the nominal 32 kHz setting. This slightly changes audio-paced game speed. |
| [SMS Plus](retro-core/components/smsplus/sound/sound.c#L201), SMS/GG/Coleco | PSG work distributed across scanlines, roughly quarter-frame submissions. The remaining video handoff can wait in manual mode. |
| [PC Engine](retro-core/components/pce-go/pce.c#L134) | Six PSG batches per 263-line frame, 88–89 pairs at 32 kHz. [The frontend](retro-core/main/main_pce.c#L61) uses I²S pacing on P4. The fallback timer is for other output paths. |
| [Handy](retro-core/main/main_lynx.cpp#L271), Lynx | Flush at 558 stereo pairs or frame end, before display sync. Frame budget follows the audio count, capped at the system's 60 Hz limit. |
| [Game & Watch](retro-core/main/main_gw.c#L272) | 256 pairs per 128 Hz step at 32,768 Hz. Display and system ticks are grouped separately at up to 60 Hz. |
| [Gwenesis](gwenesis/main/main.c#L403), Mega Drive | YM2612 and PSG catch up at quarter-frame checkpoints. Pairs of chip samples are averaged to mono and duplicated. 68K, Z80 and VDP work can delay checkpoints. |
| [fMSX](fmsx/components/fmsx/src/fMSX/MSX.c#L2157) | Sound every eight scanlines and at the frame boundary. [The adapter](fmsx/main/main.c#L383) renders mono and submits stereo in groups of up to 64. |
| [PrBoom](prboom-go/main/main.c#L309), Doom | Independent CPU 1 mixer, 256 pairs at 22,050 Hz every 11.61 ms. Releases the channel/music lock before queue waits. Investigate lock duration, OPL work and competing CPU 1 tasks if Doom alone drops out. |
| [Spectrum](retro-legacy/main/spectrum.c#L138) | 624 pairs at 15,600 Hz every second 50 Hz step. A 40 ms batch interval leaves less flexibility between submissions. |
| [Stella](retro-legacy/main/stella.cpp#L75), Atari 2600 | Whole-frame TIA sound at 31,400 Hz, before framebuffer conversion. |
| [ProSystem](retro-legacy/main/prosystem.c#L20), Atari 7800 | TIA/POKEY mixed in quarter-frame chunks with DC removal. The common legacy loop checks display availability before drawing. |

The older P4X performance notes describe separate MSX and PC Engine audio tasks. The current source runs both on the emulation thread. The standalone Spectrum video task in the old frontend is outside the [active build](retro-legacy/components/spectrum/CMakeLists.txt).

## Confirming the cause on a board

Use the same save state, inputs, speed, filter and viewport for each run. Compare a static scene and the heavy scene in Auto, then repeat with manual 0. Exclude menus, resets, intentional pauses and speed changes. Use counter deltas for the gameplay interval.

| Observation | Interpretation |
|---|---|
| `dmaGapEvents` and `dmaSilenceFrames` rise, EOF remains timely and queue depth falls | Producer starvation. Compare the longest interval between successful submissions with the PCM remaining at its start. |
| `dmaLateEvents` rises | Investigate service latency. Measure the longest EOF interval against the descriptor reuse time. A late counter alone establishes a timing deviation. |
| `failedSubmissions` rises with flat `writeErrors` | Check the device mutex, driver state and route changes. |
| `writeErrors` rises | Check queue-space timeout and driver state. |
| Many `producerWaits` and stable audio | Normal backpressure. Count the duration of waits and actual work separately. |
| LCD updates fall while PCM and emulated FPS stay healthy | Display bandwidth is limiting presentation. |
| Audible interruption with flat counters | Capture WS, BCK and data on GPIO 21, 20 and 22. Check silence already present in generated PCM, clock continuity and the amplifier path. |

Full SNES has `RG_SNES_PROFILE` for three-second summaries of PPU, SPC, DSP, presentation and audio counters. [Nestopia's replay benchmark](retro-core/main/nestopia_benchmark.hpp#L149) reports frame percentiles, PCM totals and I²S counters in the `.v3.csv` file. Compare `normal` with `no-lcd` while keeping audio pacing. The `core` mode also disables audio. The CSV's queue maximum and SNES's periodic snapshot can miss a brief collapse.

The highest-value addition for the other ports would be a low-water mark, longest successful submission interval, maximum EOF interval and a timestamp for each starvation transition. Keep these in internal RAM and report from the monitor task outside the interrupt. Correlate with frame work, display waits and storage operations. If the producer runs late, reduce the measured cost before the next submission. If the interrupts run late with healthy PCM depth, investigate CPU 0 interrupt allocation and critical sections first. Increasing queue capacity buys time at the cost of latency and leaves sustained deficits in place.
