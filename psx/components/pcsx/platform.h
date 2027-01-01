#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "rv32rec/rv32rec.h"

// Generated code runs with sp below the register block, inside the main task.
typedef struct {
    uint8_t stack[RV32REC_LOW + RV32REC_SLOTS];
    uint8_t registers[RV32REC_KNOWN_BOARD + 16];
} __attribute__((aligned(64))) psx_stack_t;

void psx_platform_init(psx_stack_t *stack);
bool psx_video_swap(const void *pixels);
bool psx_set_frameskip(int interval);
