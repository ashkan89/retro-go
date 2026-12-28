#include "rg_system.h"

#if CONFIG_IDF_TARGET_ESP32P4
#include "rg_p4.h"
#include <esp_chip_info.h>
#include <esp_clk_tree.h>
#include <esp_psram.h>
#include <soc/soc_caps.h>

static rg_p4_caps_t caps;

const rg_p4_caps_t *rg_p4_caps(void)
{
    return &caps;
}

void rg_p4_init(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    RG_ASSERT(chip.model == CHIP_ESP32P4 &&
              chip.revision >= CONFIG_ESP32P4_REV_MIN_FULL &&
              chip.revision <= CONFIG_ESP32P4_REV_MAX_FULL, "P4 revision mismatch");
    uint32_t hz = 0;
    ESP_ERROR_CHECK(esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_EXACT, &hz));
    RG_ASSERT(hz == CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 1000000U, "P4 clock mismatch");
    const uint32_t psram = esp_psram_is_initialized() ? esp_psram_get_size() : 0;
    caps = (rg_p4_caps_t){
        .revision = chip.revision,
        .cpu_hz = hz,
        .psram_bytes = psram,
        .psram_mhz = psram ? CONFIG_SPIRAM_SPEED : 0,
        .l2_bytes = CONFIG_CACHE_L2_CACHE_SIZE,
        .cache_line = CONFIG_CACHE_L2_CACHE_LINE_SIZE,
        .pie = SOC_CPU_HAS_PIE,
        .zbb = chip.revision >= 300,
        .psram_dma = psram && SOC_PSRAM_DMA_CAPABLE,
        .ahb_dma = SOC_AHB_GDMA_SUPPORTED,
        .axi_dma = SOC_AXI_GDMA_SUPPORTED,
        .dma2d = SOC_DMA2D_SUPPORTED,
        .ppa = psram && SOC_PPA_SUPPORTED && SOC_DMA2D_SUPPORTED,
        .legacy_psram_workarounds = chip.revision < 300,
    };
    RG_LOGI("P4 v%u.%u CPU %u MHz PSRAM %u MiB at %u MHz L2 %u KiB line %u",
            caps.revision / 100, caps.revision % 100, (unsigned)(hz / 1000000),
            (unsigned)(psram >> 20), (unsigned)caps.psram_mhz,
            (unsigned)(caps.l2_bytes >> 10), (unsigned)caps.cache_line);
}
#endif
