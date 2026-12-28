# Memory layout

The board images use 16 MiB QIO flash at 80 MHz and 32 MiB HEX PSRAM.
The rev 1.x profiles select 200 MHz PSRAM and the P4X profiles select
250 MHz. Both enable the boot memory test, load instructions and
constants into PSRAM and use a 128 KiB L2 with 64-byte cache lines.
The sdkconfigs allow external BSS and set both the always-internal
allocation threshold and the internal reserve to 32 KiB.
[IDF 5.5.5 external memory guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32p4/api-guides/external-ram.html)

* Small hot structures, DMA descriptors, the I²S ring and interrupt-safe
  data belong in internal memory. The [allocator](../../components/retro-go/rg_utils.c)
  maps the Retro-Go flags to capabilities. Callers requiring DMA or
  executable memory must request the appropriate placement.
* The 480×320 panel uses two 307,200-byte scan buffers plus a render
  surface in PSRAM. Internal staging handles the final unaligned tail.
  The PPA scratch allocations are 64-byte aligned and bounded to 4 MiB
  per buffer. The scaler falls back when an allocation fails.
* gpSP budgets 2 MiB each for ROM and writable-code arenas. Its ROM
  cache targets up to 24 MiB after reserving 8 MiB for runtime. The
  frontend adjusts that limit to available memory. Code publication
  aligns cache maintenance to the affected lines. The Snes9x JIT
  uses 512 slots of 320 bytes in PSRAM and internal dispatch metadata.
* The profiler adds the histogram, scope totals, report queue and a
  larger monitor stack. Its replay array is allocated only for a
  generic benchmark. Production removes these allocations.

## Accounting

The [firmware verifier](../../tools/performance/firmware.py) stores
`report.json` next to each image. Each application entry contains binary
size, partition headroom, SHA-256 and ELF sections. Static internal memory
below sums `.iram0`, `.dram0` and `.dram1` text, data and BSS, excluding
address padding, RTC memory and the dynamic heap. External BSS counts
`.ext_ram.bss` only. XiP, ROM, stacks, DMA and dynamic buffers require
separate accounting.

For runtime data use `used_int` and `used_ext`, computed from total
and free heap under the respective capabilities. Compare `largest_int`
and `largest_ext` to the corresponding free heap. A shrinking largest
block with a stable free total warrants a fragmentation check. The
`min_int` and `min_ext` fields are low-water marks since startup.
`stack_main` records unused main-task stack at its lowest point.
Capture these during ROM loads, saves, repeated resets and prolonged
gameplay. Runtime data for both boards is pending.

## Static memory by app

The table gives bytes for the ILI9488 builds. External BSS is identical
in all three builds for each app.

| Target | App | Reference internal | Performance internal | Profiling internal | External BSS |
| --- | --- | ---: | ---: | ---: | ---: |
| P4 | factory | 121,112 | 121,252 | 128,640 | 0 |
| P4 | launcher | 145,500 | 145,704 | 154,206 | 0 |
| P4 | retro-core | 391,690 | 391,838 | 398,998 | 1,387,572 |
| P4 | prboom-go | 219,926 | 220,066 | 227,494 | 0 |
| P4 | gwenesis | 283,842 | 283,982 | 291,410 | 0 |
| P4 | fmsx | 222,852 | 222,992 | 230,428 | 0 |
| P4 | retro-legacy | 305,296 | 305,452 | 312,896 | 93,440 |
| P4 | gbsp | 157,410 | 157,550 | 164,930 | 3,010,068 |
| P4X | factory | 119,514 | 119,614 | 126,970 | 0 |
| P4X | launcher | 144,390 | 144,490 | 153,086 | 0 |
| P4X | retro-core | 389,906 | 390,006 | 397,236 | 1,387,572 |
| P4X | prboom-go | 218,332 | 218,432 | 225,876 | 0 |
| P4X | gwenesis | 282,244 | 282,344 | 289,796 | 0 |
| P4X | fmsx | 221,206 | 221,306 | 228,782 | 0 |
| P4X | retro-legacy | 303,672 | 303,772 | 311,232 | 93,440 |
| P4X | gbsp | 155,808 | 155,908 | 163,324 | 3,010,068 |
