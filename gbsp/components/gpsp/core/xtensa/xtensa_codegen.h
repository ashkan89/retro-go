/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef GPSP_XTENSA_CODEGEN_H
#define GPSP_XTENSA_CODEGEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { GPSP_XTENSA_MAX_INSTRUCTIONS = 16, GPSP_XTENSA_MAX_CODE = 1536 };

struct gpsp_xtensa_translation
{
  uint32_t target;
  unsigned size;
  unsigned count;
  unsigned literal_loads;
  unsigned ram_load_width;
  bool last_literal;
};

/* Starting at pc, up to limit complete instructions fit in this cartridge page. */
struct gpsp_xtensa_translation gpsp_xtensa_compile(uint8_t *output,
    const uint8_t *page, uint32_t pc, bool thumb, unsigned limit, uint32_t rom_size);

#endif
