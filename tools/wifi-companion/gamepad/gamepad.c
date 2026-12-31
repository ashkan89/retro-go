#include <uni.h>
#include <btstack_port_esp32.h>
#include <nvs_flash.h>
#include <esp_hosted_peer_data.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include "rg_gamepad_wire.h"

extern esp_err_t esp_hosted_coprocessor_init(void);
static QueueHandle_t rx, tx;
static btstack_timer_source_t timer;
static uint32_t sequence, scan_until, last_host, echo;
static bool enabled, pairing, reconnect, ready;
static bool handing_off;
static uint32_t active[CONFIG_BLUEPAD32_MAX_DEVICES];
static bool authorize[CONFIG_BLUEPAD32_MAX_DEVICES];
static rg_wire_t latest[CONFIG_BLUEPAD32_MAX_DEVICES];
static unsigned reconnect_attempts;
static bool reconnect_pending;

static void send_packet(rg_wire_t *packet)
{
    if (!handing_off && (enabled || packet->kind == W_HELLO))
    {
        packet->seq = ++sequence;
        xQueueSend(tx, packet, 0);
    }
}

static void tx_task(void *arg)
{
    rg_wire_t packet;
    for (;;)
        if (xQueueReceive(tx, &packet, portMAX_DELAY))
        {
            size_t length = rg_wire_encode(&packet);
            esp_hosted_send_custom_data(RG_BT_MSG_ID, (const uint8_t *)&packet, length);
        }
}

static void receive(uint32_t id, const uint8_t *data, size_t size, void *arg)
{
    rg_wire_t packet;
    if (rg_wire_decode(&packet, data, size) && packet.kind == W_COMMAND)
        xQueueSend(rx, &packet, 0);
}

static uint8_t family(uni_controller_type_t type)
{
    switch (type)
    {
    case CONTROLLER_TYPE_XBoxOneController: return RG_BT_XBOX;
    case CONTROLLER_TYPE_PS3Controller:
    case CONTROLLER_TYPE_PS4Controller:
    case CONTROLLER_TYPE_PS5Controller: return RG_BT_PLAYSTATION;
    case CONTROLLER_TYPE_SwitchProController:
    case CONTROLLER_TYPE_SwitchJoyConLeft:
    case CONTROLLER_TYPE_SwitchJoyConRight:
    case CONTROLLER_TYPE_WiiController: return RG_BT_NINTENDO;
    default: return RG_BT_GENERIC;
    }
}

static int16_t axis(int32_t value)
{
    return value > 511 ? 32767 : value < -512 ? -32768 : value * 64;
}

static uint16_t trigger(int32_t value)
{
    return value < 0 ? 0 : value >= 1023 ? 65535 : value * 64;
}

static bool known_address(const bd_addr_t address)
{
    const bd_addr_t *list;
    int count;
    uni_bt_allowlist_get_all(&list, &count);
    for (int i = 0; i < count; i++)
        if (!memcmp(list[i], address, sizeof(bd_addr_t)))
            return true;
    return false;
}

static void report(uni_hid_device_t *device, uni_controller_t *controller)
{
    int index = uni_hid_device_get_idx_for_instance(device);
    if (index < 0 || !active[index])
        return;
    if (controller->klass != UNI_CONTROLLER_CLASS_GAMEPAD)
    {
        uni_hid_device_disconnect(device);
        return;
    }
    if (authorize[index])
    {
        authorize[index] = false;
        if (!known_address(device->conn.btaddr) && !uni_bt_allowlist_add_addr(device->conn.btaddr))
        {
            uni_hid_device_disconnect(device);
            return;
        }
    }
    uni_gamepad_t *gp = &controller->gamepad;
    rg_wire_t packet = {.kind = W_STATE, .id = active[index]};
    rg_wire_state_t *s = &packet.data.state;
    s->protocol = device->conn.protocol == UNI_BT_CONN_PROTOCOL_BLE ? RG_BT_BLE : RG_BT_CLASSIC;
    s->type = family(device->controller_type);
    s->battery = controller->battery ? (controller->battery - 1) * 100 / 254 : RG_BT_UNKNOWN_BATTERY;
    s->capabilities = (device->report_parser.play_dual_rumble ? RG_BT_RUMBLE : 0) |
        (device->report_parser.set_player_leds || device->report_parser.set_lightbar_color ? RG_BT_LED : 0) |
        (controller->battery ? RG_BT_BATTERY : 0);
    strlcpy(s->name, device->name, sizeof(s->name));
    s->axis[0] = axis(gp->axis_x);
    s->axis[1] = axis(gp->axis_y);
    s->axis[2] = axis(gp->axis_rx);
    s->axis[3] = axis(gp->axis_ry);
    s->trigger[0] = trigger(gp->brake);
    s->trigger[1] = trigger(gp->throttle);
    s->buttons = (gp->buttons & 0x3f0) << 8;
    if (gp->buttons & BUTTON_A) s->buttons |= 1u << BT_SOUTH;
    if (gp->buttons & BUTTON_B) s->buttons |= 1u << BT_EAST;
    if (gp->buttons & BUTTON_X) s->buttons |= 1u << BT_WEST;
    if (gp->buttons & BUTTON_Y) s->buttons |= 1u << BT_NORTH;
    if (gp->dpad & DPAD_UP) s->buttons |= 1u << BT_UP;
    if (gp->dpad & DPAD_RIGHT) s->buttons |= 1u << BT_RIGHT;
    if (gp->dpad & DPAD_DOWN) s->buttons |= 1u << BT_DOWN;
    if (gp->dpad & DPAD_LEFT) s->buttons |= 1u << BT_LEFT;
    if (gp->misc_buttons & MISC_BUTTON_SYSTEM) s->buttons |= 1u << BT_HOME;
    if (gp->misc_buttons & MISC_BUTTON_SELECT) s->buttons |= 1u << BT_SELECT;
    if (gp->misc_buttons & MISC_BUTTON_START) s->buttons |= 1u << BT_START;
    if (gp->misc_buttons & MISC_BUTTON_CAPTURE) s->buttons |= 1u << BT_CAPTURE;
    latest[index] = packet;
    send_packet(&packet);
}

static uni_error_t discovered(bd_addr_t address, const char *name, uint16_t cod, uint8_t rssi)
{
    if (!enabled || (!pairing && !uni_bt_allowlist_is_allowed_addr(address)))
        return UNI_ERROR_IGNORE_DEVICE;
    rg_wire_t packet = {.kind = W_DISCOVERY, .id = rg_bt_id(address)};
    strlcpy(packet.data.state.name, name ? name : "Gamepad", RG_BT_NAME_SIZE);
    send_packet(&packet);
    return UNI_ERROR_SUCCESS;
}

static uni_error_t connected(uni_hid_device_t *device)
{
    int index = uni_hid_device_get_idx_for_instance(device);
    if (!enabled || index < 0 || device->parent ||
        (!pairing && !uni_bt_allowlist_is_allowed_addr(device->conn.btaddr)))
        return UNI_ERROR_IGNORE_DEVICE;
    authorize[index] = pairing;
    active[index] = rg_bt_id(device->conn.btaddr);
    return UNI_ERROR_SUCCESS;
}

static void disconnected(uni_hid_device_t *device)
{
    int index = uni_hid_device_get_idx_for_instance(device);
    if (index >= 0 && active[index])
    {
        rg_wire_t packet = {.kind = W_LEAVE, .id = active[index]};
        if (enabled && reconnect && !pairing && latest[index].id && reconnect_attempts < 3)
            reconnect_pending = true;
        active[index] = 0;
        latest[index].id = 0;
        send_packet(&packet);
    }
}

static void scan(bool pair, int seconds)
{
    pairing = pair;
    uni_bt_allowlist_set_enabled(!pair);
    uni_bt_allow_incoming_connections(enabled && (pair || reconnect));
    scan_until = seconds ? btstack_run_loop_get_time_ms() + seconds * 1000 : 0;
    if (seconds)
        uni_bt_start_scanning_and_autoconnect_unsafe();
    else
        uni_bt_stop_scanning_unsafe();
}

static void forget(uint32_t id)
{
    const bd_addr_t *list;
    int count;
    uni_bt_allowlist_get_all(&list, &count);
    for (int i = 0; i < count; i++)
    {
        bd_addr_t addr;
        bd_addr_copy(addr, list[i]);
        if (rg_bt_id(addr) != id)
            continue;
        gap_drop_link_key_for_bd_addr(addr);
        for (int j = 0; j < le_device_db_max_count(); j++)
        {
            int type;
            bd_addr_t peer;
            le_device_db_info(j, &type, peer, NULL);
            if (type != BD_ADDR_TYPE_UNKNOWN && !bd_addr_cmp(addr, peer))
                gap_delete_bonding(type, peer);
        }
        uni_bt_allowlist_remove_addr(addr);
        return;
    }
}

static void send_hello(uint8_t status, uint32_t reply)
{
    rg_wire_t hello = {.kind = W_HELLO, .data.hello = {
        .limit = CONFIG_BLUEPAD32_MAX_DEVICES, .enabled = status, .pairing = pairing,
        .revision = 1, .echo = reply}};
    send_packet(&hello);
    echo = 0;
}

static void command(const rg_wire_t *packet)
{
    const typeof(packet->data.command) value = packet->data.command;
    const typeof(value) *cmd = &value;
    if (handing_off && cmd->op != BT_ENABLE)
        return;
    last_host = btstack_run_loop_get_time_ms();
    if (cmd->op == BT_HANDOFF && enabled)
    {
        // Finish queued reports, then keep only the latest state while the P4 boots.
        scan(false, 0);
        send_hello(RG_BT_HANDOFF_ACK, packet->seq);
        handing_off = true;
        return;
    }
    if (cmd->op == BT_PROBE)
    {
        echo = packet->seq;
        if (cmd->value)
        {
            // The new host accepts snapshots only after it has seen a ready heartbeat.
            send_hello(enabled, echo);
            for (int i = 0; i < CONFIG_BLUEPAD32_MAX_DEVICES; i++)
                if (latest[i].id)
                    send_packet(&latest[i]);
        }
        return;
    }
    if (cmd->op == BT_ENABLE || cmd->op == BT_RECONNECT)
    {
        // A duplicate enable is a retry. Preserve an in-progress startup scan.
        if (cmd->op == BT_ENABLE && enabled && !handing_off && cmd->value && reconnect == (cmd->value == 2))
        {
            echo = packet->seq;
            return;
        }
        bool resuming = handing_off;
        reconnect_attempts = 0;
        reconnect_pending = false;
        if (cmd->op == BT_ENABLE)
        {
            handing_off = false;
            enabled = cmd->value != 0;
            reconnect = cmd->value == 2;
        }
        else
            reconnect = cmd->value != 0;
        scan(false, enabled && reconnect && !resuming ? 10 : 0);
        if (cmd->op == BT_ENABLE)
            echo = packet->seq;
    }
    if (cmd->op == BT_PAIR && enabled)
    {
        reconnect_pending = false;
        reconnect_attempts = 0;
        scan(cmd->value, cmd->value ? 30 : 0);
    }
    if (cmd->op == BT_FORGET)
        forget(packet->id);
    if (cmd->op == BT_CLEAR)
    {
        reconnect_pending = false;
        scan(false, 0);
        uni_bt_allowlist_remove_all();
        uni_bt_del_keys_unsafe();
    }
    for (int i = 0; i < CONFIG_BLUEPAD32_MAX_DEVICES; i++)
    {
        if (!active[i] || (packet->id && active[i] != packet->id))
            continue;
        uni_hid_device_t *d = uni_hid_device_get_instance_for_idx(i);
        if (!enabled || cmd->op == BT_DISCONNECT || cmd->op == BT_FORGET || cmd->op == BT_CLEAR)
        {
            latest[i].id = 0;
            uni_hid_device_disconnect(d);
            continue;
        }
        if (cmd->op == BT_RUMBLE && d->report_parser.play_dual_rumble)
            d->report_parser.play_dual_rumble(d, 0, cmd->duration, cmd->weak, cmd->strong);
        if (cmd->op == BT_LED && cmd->value < 4)
        {
            if (d->report_parser.set_player_leds)
                d->report_parser.set_player_leds(d, 1 << cmd->value);
            if (d->report_parser.set_lightbar_color)
                d->report_parser.set_lightbar_color(d, cmd->value == 1 ? 255 : 0,
                    cmd->value >= 2 ? 255 : 0, cmd->value == 0 || cmd->value == 3 ? 255 : 0);
        }
    }
}

static void tick(btstack_timer_source_t *source)
{
    rg_wire_t packet;
    while (xQueueReceive(rx, &packet, 0))
        command(&packet);
    uint32_t now = btstack_run_loop_get_time_ms();
    if (scan_until && (int32_t)(now - scan_until) >= 0)
        scan(false, 0);
    if (reconnect_pending && enabled && reconnect && !pairing && !scan_until)
    {
        reconnect_pending = false;
        reconnect_attempts++;
        scan(false, 10);
    }
    if (enabled && now - last_host > (handing_off ? 15000 : 5000))
        command(&(rg_wire_t){.kind = W_COMMAND, .data.command.op = BT_ENABLE});
    static uint32_t last_hello;
    if (ready && !handing_off && (echo || now - last_hello >= 1000))
    {
        send_hello(enabled, echo);
        last_hello = now;
    }
    btstack_run_loop_set_timer(source, 10);
    btstack_run_loop_add_timer(source);
}

static void platform_init(int argc, const char **argv)
{
    uni_bt_allow_incoming_connections(false);
}

static void link_connected(uni_hid_device_t *device)
{
    // The parser becomes usable in on_device_ready, after this link event.
    int index = uni_hid_device_get_idx_for_instance(device);
    if (index >= 0)
        latest[index].id = 0;
}

static void platform_event(uni_platform_oob_event_t event, void *data)
{
    // System button presses are already included in the normalized report.
    if (event == UNI_PLATFORM_OOB_BLUETOOTH_ENABLED)
        ready = true;
}

static void initialized(void)
{
    ready = true;
    scan(false, 0);
    btstack_run_loop_set_timer_handler(&timer, tick);
    tick(&timer);
}

void app_main(void)
{
    static struct uni_platform platform = {
        .name = "Retro-Go", .init = platform_init, .on_init_complete = initialized,
        .on_device_discovered = discovered, .on_device_connected = link_connected,
        .on_oob_event = platform_event,
        .on_device_ready = connected, .on_device_disconnected = disconnected, .on_controller_data = report,
    };
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_hosted_coprocessor_init());
    rx = xQueueCreate(12, sizeof(rg_wire_t));
    tx = xQueueCreate(24, sizeof(rg_wire_t));
    if (!rx || !tx || xTaskCreate(tx_task, "rg_gamepad", 4096, NULL, 5, NULL) != pdPASS)
        return;
    ESP_ERROR_CHECK(esp_hosted_register_custom_callback(RG_BT_MSG_ID, receive, NULL));
    if (btstack_init())
        return;
    uni_platform_set_custom(&platform);
    uni_init(0, NULL);
    btstack_run_loop_execute();
}


