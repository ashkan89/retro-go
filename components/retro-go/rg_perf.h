#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef RG_PERF_PROFILE
typedef enum
{
    RG_PERF_CPU, RG_PERF_VIDEO, RG_PERF_AUDIO, RG_PERF_INPUT,
    RG_PERF_STORAGE, RG_PERF_DISPLAY, RG_PERF_WAIT, RG_PERF_PPU,
    RG_PERF_APU, RG_PERF_DSP, RG_PERF_SPC, RG_PERF_JIT, RG_PERF_PAGING,
    RG_PERF_COUNT
} rg_perf_stage_t;

typedef struct
{
    uint32_t cycles;
    int core;
} rg_perf_mark_t;

void rg_perf_init(void);
void rg_perf_attach_replay(unsigned mode, unsigned warmup, unsigned frames);
void rg_perf_skip_presentation(void);
void rg_perf_tick(int work_us, int64_t now);
void rg_perf_report(void);
void rg_perf_toggle_overlay(void);
void rg_perf_draw_overlay(void);
uint32_t rg_perf_input(unsigned player, uint32_t keys);
bool rg_perf_replay(void);
bool rg_perf_audio_enabled(void);
bool rg_perf_lcd_enabled(void);
bool rg_perf_unpaced(void);
void rg_perf_raster(void);
void rg_perf_submit(uint32_t *frame, uint32_t *input_us);
void rg_perf_display_done(uint32_t frame, uint32_t input_us, bool changed, unsigned pending);
void rg_perf_lcd_reclaimed(void);
void rg_perf_lcd_bytes(unsigned bytes);
rg_perf_mark_t rg_perf_begin(void);
void rg_perf_end(rg_perf_stage_t stage, rg_perf_mark_t mark);
void rg_perf_accumulate(rg_perf_stage_t stage, uint32_t cycles, uint32_t calls);
#define RG_PERF_BEGIN(name) rg_perf_mark_t name = rg_perf_begin()
#define RG_PERF_END(stage, name) rg_perf_end(RG_PERF_##stage, name)
#define RG_PERF_RASTER() rg_perf_raster()
#else
#define RG_PERF_BEGIN(name) ((void)0)
#define RG_PERF_END(stage, name) ((void)0)
#define RG_PERF_RASTER() ((void)0)
#endif
