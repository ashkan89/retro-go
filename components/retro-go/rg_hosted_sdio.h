#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t magic, tx, rx;
} rg_sdio_session_t;

extern rg_sdio_session_t rg_sdio_session;
void rg_hosted_sdio_prepare_restart(bool handoff);
