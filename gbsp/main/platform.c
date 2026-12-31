#include "gpsp_rv32_platform.h"
#include "esp_log.h"
#include "rg_p4.h"
#include <stdint.h>
#include <stdio.h>

static void vlog(gpsp_rv32_log_level level, const char *tag, const char *format, va_list args)
{
    char message[256];
    vsnprintf(message, sizeof(message), format, args);
    esp_log_write(level == GPSP_RV32_LOG_WARN ? ESP_LOG_WARN : ESP_LOG_INFO, tag, "%s\n", message);
}

const struct gpsp_rv32_platform_ops gpsp_platform = {
    .exec_alloc = rg_p4_exec_alloc, .exec_free = rg_p4_exec_free, .exec_publish = rg_p4_exec_publish, .vlog = vlog,
};
