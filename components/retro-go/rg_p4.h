#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct
{
    uint16_t revision; // IDF major * 100 + minor
    uint32_t cpu_hz;
    uint32_t psram_bytes;
    uint32_t psram_mhz;
    uint32_t l2_bytes;
    uint32_t cache_line;
    bool pie, zbb, psram_dma, ahb_dma, axi_dma, dma2d, ppa;
    bool legacy_psram_workarounds;
} rg_p4_caps_t;

void rg_p4_init(void);
const rg_p4_caps_t *rg_p4_caps(void);

// Executable PSRAM for the RV32 recompilers.
void *rg_p4_exec_alloc(size_t alignment, size_t size);
void rg_p4_exec_free(void *code);
bool rg_p4_exec_publish(void *code, size_t size);
