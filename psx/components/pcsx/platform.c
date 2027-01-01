#include "platform.h"
#include "core/libpcsxcore/psxmem_map.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "rg_p4.h"
#include "rg_perf.h"
#include "spu/spu_mix.h"
#include "mdec/mdec_rgb24.h"
#include <string.h>

extern int rv32rec_zb, rv32rec_pie, rv32rec_pie_v1;
void *psx_regs_ptr, *psx_gte_known_ptr, *psx_gte_unr_ptr;

void *rv32rec_exec_alloc(size_t size)
{
    return rg_p4_exec_alloc(256, size);
}

void rv32rec_exec_free(void *code)
{
    rg_p4_exec_free(code);
}

int rv32rec_exec_publish(void *code, size_t size)
{
    RG_PERF_BEGIN(publish);
    int ok = rg_p4_exec_publish(code, size);
    RG_PERF_END(JIT, publish);
    return ok;
}

int64_t rv32rec_now_us(void)
{
    return esp_timer_get_time();
}

static void *map_memory(unsigned long addr, size_t size, enum psxMapTag tag, int *retry)
{
    *retry = 0;
    void *ptr = heap_caps_aligned_alloc(65536, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ptr)
        return (void *)-1;
    memset(ptr, 0, size);
    return ptr;
}

static void unmap_memory(void *ptr, size_t size, enum psxMapTag tag)
{
    heap_caps_free(ptr);
}

void psx_platform_init(psx_stack_t *stack)
{
    memset(stack, 0, sizeof(*stack));
    psx_regs_ptr = stack->registers;
    psx_gte_known_ptr = stack->registers + RV32REC_KNOWN_BOARD;
    psx_gte_unr_ptr = stack->registers + RV32REC_KNOWN_BOARD + 4;
    psxMapHook = map_memory;
    psxUnmapHook = unmap_memory;

    const rg_p4_caps_t *caps = rg_p4_caps();
    rv32rec_zb = caps->zbb;
    rv32rec_pie = caps->pie;
    rv32rec_pie_v1 = caps->legacy_psram_workarounds;
    spu_mix_check();
    mdec_rgb24_check();
}
