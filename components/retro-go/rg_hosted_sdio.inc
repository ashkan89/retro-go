// Included in the build-local copy of ESP-Hosted 2.13.1's sdio_drv.c.
// Only the two SDIO counters survive a P4 software reboot. The new app
// creates its own queues, DMA buffers, RPC session and controller mappings.
#include "rg_hosted_sdio.h"
#include "esp_system.h"

void rg_hosted_sdio_prepare_restart(bool handoff)
{
    rg_sdio_session.magic = 0;
    // Hold the bus through esp_restart(). Deleting Hosted tasks during a
    // transfer can strand the shared SDMMC mutex or interrupt DMA.
    if (!sdio_bus_lock || g_h.funcs->_h_lock_mutex(sdio_bus_lock, 1000))
        return;
    if (handoff && is_transport_tx_ready())
    {
        rg_sdio_session.tx = sdio_tx_buf_count;
        rg_sdio_session.rx = sdio_rx_byte_count;
        rg_sdio_session.magic = 0x52475344;
    }
}

static bool rg_hosted_sdio_resume(void *bus_handle)
{
    uint32_t magic = rg_sdio_session.magic;
    rg_sdio_session.magic = 0;
    if (magic != 0x52475344 || esp_reset_reason() != ESP_RST_SW ||
        rg_sdio_session.tx >= ESP_TX_BUFFER_MAX || rg_sdio_session.rx >= ESP_RX_BYTE_MAX)
        return false;

    // The companion acknowledged the handoff and paused reports. A reset
    // or a different slave will have different counters. Fall back to EN
    // reset before opening the data path if the session is inconsistent.
    if (transport_card_init(bus_handle, 0) != ESP_OK)
        return false;
    sdio_tx_buf_count = rg_sdio_session.tx;
    sdio_rx_byte_count = rg_sdio_session.rx;
    uint32_t credits, length;
    if (sdio_get_tx_buffer_num(&credits, ACQUIRE_LOCK) ||
        !credits || credits > CONFIG_ESP_HOSTED_SDIO_RX_Q_SIZE ||
        g_h.funcs->_h_sdio_read_reg(bus_handle, ESP_SLAVE_PACKET_LEN_REG,
                                   (uint8_t *)&length, sizeof(length), ACQUIRE_LOCK) ||
        (length & ESP_SLAVE_LEN_MASK) != sdio_rx_byte_count)
    {
        sdio_tx_buf_count = 0;
        sdio_rx_byte_count = 0;
        return false;
    }
    ESP_LOGI(TAG, "Resuming WROOM controller session");
    set_transport_state(TRANSPORT_RX_ACTIVE);
    return true;
}
