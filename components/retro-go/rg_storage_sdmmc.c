#if RG_SDMMC_EXPLICIT_WRITE_STOP
#include "driver/sdmmc_host.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sd_protocol_defs.h"
#include "soc/sdmmc_periph.h"

extern __typeof__(sdmmc_host_do_transaction) __real_sdmmc_host_do_transaction, __wrap_sdmmc_host_do_transaction;
esp_err_t __real_sdmmc_host_start_command(int slot, sdmmc_hw_cmd_t cmd, uint32_t arg);
esp_err_t __wrap_sdmmc_host_start_command(int slot, sdmmc_hw_cmd_t cmd, uint32_t arg);

static StaticSemaphore_t transaction_lock_storage;
static SemaphoreHandle_t transaction_lock;
static portMUX_TYPE lock_init = portMUX_INITIALIZER_UNLOCKED;
static _Thread_local bool explicit_stop;
static _Thread_local bool write_started;

static bool lock_controller(void)
{
    // IDF can call set_cclk_always_on from inside a transaction during CMD11.
    portENTER_CRITICAL(&lock_init);
    if (!transaction_lock)
        transaction_lock = xSemaphoreCreateRecursiveMutexStatic(&transaction_lock_storage);
    portEXIT_CRITICAL(&lock_init);
    return transaction_lock && xSemaphoreTakeRecursive(transaction_lock, portMAX_DELAY) == pdTRUE;
}

// IDF 5.5 changes shared clock and bus registers outside its transaction
// mutex. A radio reconnect or card remount must also wait for CMD25/CMD12.
#define LOCK_HOST_OPERATION(name, parameters, arguments) \
    extern __typeof__(name) __real_##name, __wrap_##name; \
    esp_err_t __wrap_##name parameters \
    { \
        if (!lock_controller()) \
            return ESP_ERR_INVALID_STATE; \
        esp_err_t err = __real_##name arguments; \
        xSemaphoreGiveRecursive(transaction_lock); \
        return err; \
    }

LOCK_HOST_OPERATION(sdmmc_host_init_slot, (int slot, const sdmmc_slot_config_t *config), (slot, config))
LOCK_HOST_OPERATION(sdmmc_host_deinit_slot, (int slot), (slot))
LOCK_HOST_OPERATION(sdmmc_host_set_card_clk, (int slot, uint32_t freq_khz), (slot, freq_khz))
LOCK_HOST_OPERATION(sdmmc_host_set_cclk_always_on, (int slot, bool enabled), (slot, enabled))
LOCK_HOST_OPERATION(sdmmc_host_set_bus_width, (int slot, size_t width), (slot, width))
LOCK_HOST_OPERATION(sdmmc_host_set_input_delay, (int slot, sdmmc_delay_phase_t phase), (slot, phase))
#undef LOCK_HOST_OPERATION

esp_err_t __wrap_sdmmc_host_start_command(int slot, sdmmc_hw_cmd_t cmd, uint32_t arg)
{
    if (explicit_stop && slot == SDMMC_HOST_SLOT_0 && cmd.cmd_index == MMC_WRITE_BLOCK_MULTIPLE && cmd.send_auto_stop)
    {
        cmd.send_auto_stop = 0;
        esp_err_t err = __real_sdmmc_host_start_command(slot, cmd, arg);
        write_started = err == ESP_OK;
        return err;
    }
    return __real_sdmmc_host_start_command(slot, cmd, arg);
}

esp_err_t __wrap_sdmmc_host_do_transaction(int slot, sdmmc_command_t *cmd)
{
    if (!lock_controller())
        return ESP_ERR_INVALID_STATE;

    // Wireless-Tag found that an automatic stop can leave the slot 0 card in
    // Receive Data state. Hold both slots idle between CMD25 and explicit CMD12.
    explicit_stop = slot == SDMMC_HOST_SLOT_0 && cmd->opcode == MMC_WRITE_BLOCK_MULTIPLE;
    write_started = false;
    esp_err_t err = __real_sdmmc_host_do_transaction(slot, cmd);
    explicit_stop = false;
    if (write_started)
    {
        sdmmc_command_t stop = {
            .opcode = MMC_STOP_TRANSMISSION,
            .flags = SCF_CMD_AC | SCF_RSP_R1B | SCF_WAIT_BUSY,
            .timeout_ms = cmd->timeout_ms,
        };
        esp_err_t stop_err = __real_sdmmc_host_do_transaction(slot, &stop);
        if (err == ESP_OK && cmd->error == ESP_OK)
            err = stop_err == ESP_OK ? stop.error : stop_err;
    }
    xSemaphoreGiveRecursive(transaction_lock);
    return err;
}
#endif
