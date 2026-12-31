#include "rg_system.h"
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING) && defined(CONFIG_ESP_HOSTED_CP_TARGET_ESP32)
#include "rg_gamepad_wire.h"
#include <esp_hosted.h>
#include <esp_timer.h>
#include <stdatomic.h>

static uint32_t outgoing, received;
static atomic_uint_fast32_t probe;
static atomic_uint_fast32_t sent_ms, last_ms;
static bool registered;
static atomic_bool resync;
static atomic_bool remote_enabled;
static atomic_uint_fast32_t handoff_ack;
static unsigned retries;

static void receive(uint32_t msg, const uint8_t *data, size_t size, void *arg)
{
    rg_wire_t packet;
    if (!rg_wire_decode(&packet, data, size) || packet.kind == W_COMMAND)
    {
        rg_bt_error(false);
        return;
    }
    if (received && packet.seq != received + 1)
    {
        rg_bt_error(true);
        rg_bt_disconnect(0);
        resync = true;
    }
    received = packet.seq;
    if (packet.kind == W_HELLO)
    {
        rg_bt_info_t info;
        rg_bt_info(&info);
        if (packet.data.hello.revision != 1 || packet.data.hello.limit < info.limit)
        {
            rg_bt_status("Incompatible gamepad firmware", false, false);
            return;
        }
        uint32_t now = esp_timer_get_time() / 1000;
        last_ms = now;
        if (packet.data.hello.echo && packet.data.hello.echo == probe)
            rg_bt_latency((now - sent_ms) * 1000);
        if (packet.data.hello.enabled == RG_BT_HANDOFF_ACK)
            handoff_ack = packet.data.hello.echo;
        remote_enabled = packet.data.hello.enabled;
        bool enabled = remote_enabled && info.enabled;
        bool pairing = packet.data.hello.pairing && enabled;
        rg_bt_status(pairing ? "Searching for controllers" : enabled ? "Ready" : info.enabled ? "Waiting for WROOM" : "Off",
                     enabled, pairing);
        return;
    }
    if (packet.kind == W_LEAVE)
        rg_bt_disconnect(packet.id);
    else if (packet.kind == W_STATE)
    {
        const rg_wire_state_t *in = &packet.data.state;
        if (!packet.id || in->buttons >> BT_BUTTONS || (in->battery > 100 && in->battery != 255) ||
            (in->protocol != RG_BT_CLASSIC && in->protocol != RG_BT_BLE))
        {
            rg_bt_error(false);
            return;
        }
        rg_gamepad_state_t state = {
            .device_id = packet.id, .sequence = packet.seq, .buttons = in->buttons,
            .battery = in->battery, .type = in->type, .protocol = in->protocol,
            .capabilities = in->capabilities,
        };
        memcpy(state.axis, in->axis, sizeof(state.axis));
        memcpy(state.trigger, in->trigger, sizeof(state.trigger));
        memcpy(state.name, in->name, sizeof(state.name) - 1);
        rg_bt_report(&state);
    }
    else if (packet.kind == W_DISCOVERY)
        rg_bt_status("Connecting", true, true);
    else
        rg_bt_error(false);
}

bool rg_bt_backend_start(void)
{
    registered = esp_hosted_register_custom_callback(RG_BT_MSG_ID, receive, NULL) == ESP_OK;
    last_ms = esp_timer_get_time() / 1000;
    if (!registered)
        rg_bt_status("Gamepad RPC unavailable", false, false);
    return registered;
}

void rg_bt_backend_command(const rg_bt_command_t *cmd)
{
    if (!registered)
        return;
    rg_wire_t packet = {.kind = W_COMMAND, .id = cmd->id, .seq = ++outgoing,
        .data.command = {.op = cmd->op, .value = cmd->value, .strong = cmd->strong,
                         .weak = cmd->weak, .duration = cmd->duration}};
    if (cmd->op == BT_ENABLE && cmd->value)
    {
        rg_bt_info_t info;
        rg_bt_info(&info);
        packet.data.command.value = info.reconnect ? 2 : 1;
        last_ms = esp_timer_get_time() / 1000;
        // A pad held still across an app switch may not emit another report.
        resync = true;
    }
    if (cmd->op == BT_PROBE)
    {
        sent_ms = esp_timer_get_time() / 1000;
        probe = packet.seq;
    }
    size_t size = rg_wire_encode(&packet);
    if (esp_hosted_send_custom_data(RG_BT_MSG_ID, (const uint8_t *)&packet, size) != ESP_OK)
        rg_bt_error(true);
}

bool rg_bt_backend_handoff(void)
{
    if (!registered || !remote_enabled)
        return false;
    // Leave the SDIO stream idle once the handoff acknowledgement arrives.
    if (esp_hosted_configure_heartbeat(false, 1) != ESP_OK)
        return false;
    handoff_ack = 0;
    rg_bt_backend_command(&(rg_bt_command_t){.op = BT_HANDOFF});
    int64_t deadline = esp_timer_get_time() + 500000;
    while (handoff_ack != outgoing && esp_timer_get_time() < deadline)
        rg_task_delay(5);
    return handoff_ack == outgoing;
}

void rg_bt_backend_tick(void)
{
    rg_bt_info_t info;
    rg_bt_info(&info);
    if (!registered || !info.enabled)
        return;
    uint32_t now = esp_timer_get_time() / 1000;
    if (now - last_ms > 5000)
        rg_bt_status("WROOM gamepad firmware missing", false, false);
    if (remote_enabled)
        retries = 0;
    if (now - sent_ms >= 1000)
    {
        if (!remote_enabled && retries < 3)
        {
            retries++;
            rg_bt_backend_command(&(rg_bt_command_t){.op = BT_ENABLE, .value = 1});
        }
        rg_bt_backend_command(&(rg_bt_command_t){.op = BT_PROBE, .value = atomic_exchange(&resync, false)});
    }
}
#endif

