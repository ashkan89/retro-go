/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "common.h"
#include "xtensa_jit.h"
#include "xtensa_codegen.h"

#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mmu_map.h"

enum { CACHE_ENTRIES = 1 << GPSP_XTENSA_CACHE_BITS,
       CODE_BANK_SIZE = 128 * 1024, CODE_CAPACITY = 2 * CODE_BANK_SIZE,
       CACHE_LINE = 64, BLOCK_ALIGNMENT = 4 };

_Static_assert(sizeof(struct gpsp_xtensa_block) == 16, "JIT table entry size");

static const char *const TAG = "gpSP Xtensa";
DRAM_ATTR struct gpsp_xtensa_block *gpsp_xtensa_cache;
static struct gpsp_xtensa_block *entries;
static uint8_t *data_code;
static uint8_t *exec_code;
static size_t used;
static size_t bank_start;

static bool publish(size_t offset, size_t size)
{
  /* Blocks can share cache lines. Only their own bytes are written, and
   * the emulation task publishes while no generated block is executing. */
  size_t first = offset & ~(size_t)(CACHE_LINE - 1);
  size_t end = (offset + size + CACHE_LINE - 1) & ~(size_t)(CACHE_LINE - 1);
  if (esp_cache_msync(data_code + first, end - first,
        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA) != ESP_OK ||
      esp_cache_msync(exec_code + first, end - first,
        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST) != ESP_OK)
    return false;
  __asm__ volatile("isync" ::: "memory");
  return true;
}

void gpsp_xtensa_deinit(void)
{
  gpsp_xtensa_cache = NULL;
  heap_caps_free(entries);
  heap_caps_free(data_code);
  entries = NULL;
  data_code = NULL;
  exec_code = NULL;
  used = bank_start = 0;
}

void gpsp_xtensa_init(void)
{
  gpsp_xtensa_deinit();
  entries = heap_caps_calloc(CACHE_ENTRIES, sizeof(*entries),
      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  data_code = heap_caps_aligned_alloc(CACHE_LINE, CODE_CAPACITY,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  esp_paddr_t paddr;
  mmu_target_t target;
  void *first, *last;
  /* The S3's shared external-memory MMU gives the same PSRAM pages an
   * instruction-bus alias. Verify the span before publishing any code. */
  if (!entries || !data_code ||
      esp_mmu_vaddr_to_paddr(data_code, &paddr, &target) != ESP_OK ||
      target != MMU_TARGET_PSRAM0 ||
      esp_mmu_paddr_to_vaddr(paddr, target, MMU_VADDR_INSTRUCTION, &first) != ESP_OK ||
      esp_mmu_vaddr_to_paddr(data_code + CODE_CAPACITY - 1, &paddr, &target) != ESP_OK ||
      target != MMU_TARGET_PSRAM0 ||
      esp_mmu_paddr_to_vaddr(paddr, target, MMU_VADDR_INSTRUCTION, &last) != ESP_OK ||
      (uintptr_t)last - (uintptr_t)first != CODE_CAPACITY - 1)
  {
    ESP_LOGW(TAG, "Executable PSRAM arena unavailable, using interpreter");
    gpsp_xtensa_deinit();
    return;
  }
  exec_code = first;
  gpsp_xtensa_cache = entries;
  ESP_LOGI(TAG, "Native ARM/Thumb cartridge JIT enabled (%u KiB PSRAM)",
      CODE_CAPACITY / 1024);
}

void gpsp_xtensa_prepare(struct gpsp_xtensa_block *block, u32 key, const u8 *page)
{
  if (block->key != key)
  {
    *block = (struct gpsp_xtensa_block){ .key = key, .pending = true };
    return;
  }
  block->pending = false;
  bool thumb = key & 1;
  u32 pc = key & ~1u;
  unsigned width = thumb ? 2 : 4;
  u32 rom_offset = pc & 0x1ffffff;
  if (rom_offset >= gamepak_size || (rom_offset >= 0xc4 && rom_offset < 0xca))
    return;

  /* Limit fetches to the current mapped page and the same waitstate region.
   * Cartridge GPIO can replace bytes 0xc4..0xc9 at runtime. */
  u32 end = MIN(gamepak_size, (rom_offset | 0x7fff) + 1);
  if (rom_offset < 0xc4)
    end = MIN(end, 0xc4u);
  if (!(end & 0xffffff))
    end -= width;
  unsigned limit = (end - rom_offset) / width;
  u8 code[GPSP_XTENSA_MAX_CODE];
  struct gpsp_xtensa_translation translated =
      gpsp_xtensa_compile(code, page, pc, thumb, limit, gamepak_size);
  if (translated.count < 2)
    return;

  size_t occupied = (translated.size + BLOCK_ALIGNMENT - 1) &
      ~(size_t)(BLOCK_ALIGNMENT - 1);
  if (used + occupied > bank_start + CODE_BANK_SIZE)
  {
    bank_start ^= CODE_BANK_SIZE;
    uintptr_t first = (uintptr_t)exec_code + bank_start;
    for (unsigned i = 0; i < CACHE_ENTRIES; ++i)
      if ((uintptr_t)entries[i].run - first < CODE_BANK_SIZE)
        entries[i] = (struct gpsp_xtensa_block){0};
    used = bank_start;
  }
  memcpy(data_code + used, code, translated.size);
  if (!publish(used, translated.size))
  {
    ESP_LOGW(TAG, "Could not publish native code, using interpreter");
    gpsp_xtensa_cache = NULL;
    return;
  }
  *block = (struct gpsp_xtensa_block){
    .key = key,
    .target = translated.target,
    .run = (gpsp_xtensa_native)(exec_code + used),
    .count = translated.count,
    .literal_loads = translated.literal_loads,
    .ram_load_width = translated.ram_load_width,
    .last_literal = translated.last_literal,
  };
  used += occupied;
}
