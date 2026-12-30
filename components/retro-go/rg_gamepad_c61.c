#include "rg_system.h"
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING) && defined(CONFIG_ESP_HOSTED_CP_TARGET_ESP32C61)
#include "rg_gamepad_hid.h"
#include <esp_hosted.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <host/ble_hs.h>
#include <host/util/util.h>
#include <freertos/queue.h>
#include <stdatomic.h>
#include <string.h>

#define MAX_REPORTS 12
#define HID_SERVICE 0x1812
#define BATTERY_SERVICE 0x180f
#define DEVICE_INFO 0x180a
#define REPORT_MAP 0x2a4b
#define REPORT 0x2a4d
#define BATTERY 0x2a19
#define PNP_ID 0x2a50
#define CCCD 0x2902
#define REFERENCE 0x2908

typedef struct {
    uint16_t value, end, cccd, reference;
    uint8_t id, type, properties;
} report_t;

typedef struct {
    rg_gamepad_state_t state;
    rg_hid_map_t map;
    report_t reports[MAX_REPORTS], battery;
    uint16_t handle, start, end, map_handle, pnp, last, map_size;
    uint8_t index, count, service;
    bool busy, ready, xbox, subscribed;
    int64_t setup_deadline;
    uint8_t descriptor[512];
} connection_t;

static connection_t connections[CONFIG_RG_BT_MAX_CONTROLLERS];
static uint8_t own_addr;
static atomic_bool synced;
static bool enabled, pairing, reconnect, connecting;
static uint32_t deadline, scan_until;
static unsigned attempts;
static char candidate[RG_BT_NAME_SIZE];
static QueueHandle_t queue;
static struct ble_npl_event work;
static struct ble_npl_callout timer;
extern void ble_store_config_init(void);
static int gap_event(struct ble_gap_event *event, void *arg);

static connection_t *lookup(uint16_t handle)
{
    for (int i = 0; i < CONFIG_RG_BT_MAX_CONTROLLERS; i++)
        if (connections[i].busy && connections[i].handle == handle)
            return &connections[i];
    return NULL;
}

static bool has_room(void)
{
    for (int i = 0; i < CONFIG_RG_BT_MAX_CONTROLLERS; i++)
        if (!connections[i].busy)
            return true;
    return false;
}

static void fail(connection_t *c, const char *message)
{
    rg_bt_error(false);
    rg_bt_status(message, true, pairing);
    ble_gap_terminate(c->handle, BLE_ERR_REM_USER_CONN_TERM);
}

static int subscribe_done(uint16_t handle, const struct ble_gatt_error *error,
                          struct ble_gatt_attr *attr, void *arg);

static void subscribe(connection_t *c)
{
    while (c->index <= c->count)
    {
        report_t *r = c->index == c->count ? &c->battery : &c->reports[c->index];
        c->index++;
        if (r->type == 2 && r->id == 3 && c->map.rumble)
            c->state.capabilities |= RG_BT_RUMBLE;
        if (r->type != 1 || !r->cccd)
            continue;
        if (r != &c->battery && !(r->properties & (BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_INDICATE)))
            continue;
        uint8_t data[] = {r->properties & BLE_GATT_CHR_F_NOTIFY ? 1 : 2, 0};
        if (ble_gattc_write_flat(c->handle, r->cccd, data, sizeof(data), subscribe_done, c))
            fail(c, "Notification setup failed");
        return;
    }
    if (!c->subscribed)
    {
        fail(c, "No HID input notifications");
        return;
    }
    c->ready = true;
    const struct ble_gap_upd_params params = {
        .itvl_min = 6, .itvl_max = 12, .latency = 0, .supervision_timeout = 400,
    };
    ble_gap_update_params(c->handle, &params);
    c->state.type = c->xbox ? RG_BT_XBOX : RG_BT_GENERIC;
    rg_bt_report(&c->state);
    rg_bt_status(pairing ? "Searching for controllers" : "Ready", true, pairing);
}

static int subscribe_done(uint16_t handle, const struct ble_gatt_error *error,
                          struct ble_gatt_attr *attr, void *arg)
{
    connection_t *c = lookup(handle);
    if (c != arg || !c)
        return 0;
    if (error->status && c->index <= c->count)
        fail(c, "Notification rejected");
    else
    {
        if (c->index <= c->count)
            c->subscribed = true;
        subscribe(c);
    }
    return 0;
}

static void descriptors(connection_t *c);
static int read_reference(uint16_t handle, const struct ble_gatt_error *error,
                          struct ble_gatt_attr *attr, void *arg)
{
    connection_t *c = lookup(handle);
    if (!c || c != arg)
        return 0;
    uint8_t data[2];
    if (error->status || !attr || OS_MBUF_PKTLEN(attr->om) != 2 ||
        os_mbuf_copydata(attr->om, 0, 2, data))
    {
        fail(c, "Invalid report reference");
        return 0;
    }
    report_t *r = &c->reports[c->index++];
    r->id = data[0];
    r->type = data[1];
    descriptors(c);
    return 0;
}

static int descriptor(uint16_t handle, const struct ble_gatt_error *error, uint16_t value,
                      const struct ble_gatt_dsc *dsc, void *arg)
{
    connection_t *c = lookup(handle);
    if (!c || c != arg)
        return 0;
    report_t *r = c->index == c->count ? &c->battery : &c->reports[c->index];
    if (!error->status)
    {
        uint16_t uuid = ble_uuid_u16(&dsc->uuid.u);
        if (uuid == CCCD) r->cccd = dsc->handle;
        if (uuid == REFERENCE) r->reference = dsc->handle;
    }
    else if (error->status != BLE_HS_EDONE)
        fail(c, "Descriptor discovery failed");
    else if (r->reference && c->index < c->count)
    {
        if (ble_gattc_read(handle, r->reference, read_reference, c))
            fail(c, "Report reference unavailable");
    }
    else
    {
        r->type = (r->properties & (BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_INDICATE)) ? 1 : 0;
        c->index++;
        descriptors(c);
    }
    return 0;
}

static void descriptors(connection_t *c)
{
    while (c->index <= c->count)
    {
        report_t *r = c->index == c->count ? &c->battery : &c->reports[c->index];
        if (r->value && r->end > r->value)
        {
            if (ble_gattc_disc_all_dscs(c->handle, r->value, r->end, descriptor, c))
                fail(c, "Descriptor discovery failed");
            return;
        }
        c->index++;
    }
    c->index = 0;
    subscribe(c);
}

static int read_map(uint16_t handle, const struct ble_gatt_error *error, struct ble_gatt_attr *attr, void *arg)
{
    connection_t *c = lookup(handle);
    if (!c || c != arg)
        return 0;
    if (!error->status && attr)
    {
        unsigned length = OS_MBUF_PKTLEN(attr->om);
        if (length > sizeof(c->descriptor) - c->map_size ||
            os_mbuf_copydata(attr->om, 0, length, c->descriptor + c->map_size))
        {
            fail(c, "HID report map too large");
            return BLE_HS_EINVAL;
        }
        c->map_size += length;
    }
    else if (error->status != BLE_HS_EDONE || !rg_hid_parse(&c->map, c->descriptor, c->map_size, c->xbox))
        fail(c, "Unsupported HID report map");
    else
        descriptors(c);
    return 0;
}

static int read_optional(uint16_t handle, const struct ble_gatt_error *error,
                         struct ble_gatt_attr *attr, void *arg)
{
    connection_t *c = lookup(handle);
    if (!c || c != arg)
        return 0;
    uint8_t data[7];
    if (!error->status && attr)
    {
        int size = OS_MBUF_PKTLEN(attr->om);
        if (attr->handle == c->pnp && size == 7 && !os_mbuf_copydata(attr->om, 0, 7, data))
            c->xbox = data[1] == 0x5e && data[2] == 0x04;
        if (attr->handle == c->battery.value && size == 1 && !os_mbuf_copydata(attr->om, 0, 1, data) && data[0] <= 100)
        {
            c->state.battery = data[0];
            c->state.capabilities |= RG_BT_BATTERY;
        }
    }
    if (c->pnp)
    {
        c->pnp = 0;
        if (c->battery.value && !ble_gattc_read(handle, c->battery.value, read_optional, c))
            return 0;
    }
    if (ble_gattc_read_long(handle, c->map_handle, 0, read_map, c))
        fail(c, "Cannot read HID map");
    return 0;
}

static int characteristic(uint16_t handle, const struct ble_gatt_error *error,
                          const struct ble_gatt_chr *chr, void *arg)
{
    connection_t *c = lookup(handle);
    if (!c || c != arg)
        return 0;
    if (!error->status)
    {
        uint16_t uuid = ble_uuid_u16(&chr->uuid.u);
        if (c->last == c->battery.value && c->last)
            c->battery.end = chr->def_handle - 1;
        if (c->count && c->last == c->reports[c->count-1].value)
            c->reports[c->count-1].end = chr->def_handle - 1;
        c->last = chr->val_handle;
        report_t r = {.value = chr->val_handle, .end = c->end, .properties = chr->properties};
        if (uuid == REPORT_MAP) c->map_handle = chr->val_handle;
        if (uuid == BATTERY) c->battery = r;
        if (uuid == PNP_ID) c->pnp = chr->val_handle;
        if (uuid == REPORT && c->count < MAX_REPORTS)
            c->reports[c->count++] = r;
    }
    else if (error->status != BLE_HS_EDONE || !c->map_handle || !c->count)
        fail(c, "HID service missing");
    else
    {
        uint16_t optional = c->pnp ? c->pnp : c->battery.value;
        if (!optional || ble_gattc_read(handle, optional, read_optional, c))
            read_optional(handle, error, NULL, c);
    }
    return 0;
}

static int service(uint16_t handle, const struct ble_gatt_error *error,
                   const struct ble_gatt_svc *svc, void *arg)
{
    connection_t *c = lookup(handle);
    if (!c || c != arg)
        return 0;
    if (!error->status)
    {
        uint16_t uuid = ble_uuid_u16(&svc->uuid.u);
        if (uuid == HID_SERVICE) c->service = 1;
        if (uuid == HID_SERVICE || uuid == BATTERY_SERVICE || uuid == DEVICE_INFO)
        {
            if (!c->start || svc->start_handle < c->start) c->start = svc->start_handle;
            if (svc->end_handle > c->end) c->end = svc->end_handle;
        }
    }
    else if (error->status != BLE_HS_EDONE || !c->service ||
             ble_gattc_disc_all_chrs(handle, c->start, c->end, characteristic, c))
        fail(c, "No BLE HID service");
    return 0;
}

static void notify(connection_t *c, uint16_t attr, struct os_mbuf *om)
{
    uint8_t data[64];
    int size = OS_MBUF_PKTLEN(om);
    if (!c->ready)
        return;
    if (size > sizeof(data) || os_mbuf_copydata(om, 0, size, data))
    {
        rg_bt_error(false);
        return;
    }
    if (attr == c->battery.value && size == 1 && data[0] <= 100)
    {
        c->state.battery = data[0];
        c->state.capabilities |= RG_BT_BATTERY;
    }
    else
    {
        unsigned i = 0;
        while (i < c->count && c->reports[i].value != attr)
            i++;
        if (i == c->count || !rg_hid_decode(&c->map, c->reports[i].id, data, size, &c->state))
        {
            rg_bt_error(false);
            return;
        }
    }
    c->state.sequence++;
    rg_bt_report(&c->state);
}

static bool trusted(const ble_addr_t *addr)
{
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int count;
    if (ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS))
        return false;
    for (int i = 0; i < count; i++)
        if (!memcmp(peers[i].val, addr->val, 6))
            return true;
    return false;
}

static void scan(void)
{
    if (!enabled || !synced || connecting || !has_room() || ble_gap_disc_active())
        return;
    uint32_t now = esp_timer_get_time() / 1000;
    if ((int32_t)(scan_until - now) <= 0)
        return;
    const struct ble_gap_disc_params params = {.itvl = 48, .window = 24, .filter_duplicates = 1};
    if (ble_gap_disc(own_addr, scan_until - now, &params, gap_event, NULL))
        rg_bt_status("BLE scan failed", true, false);
}

static void discovery(const struct ble_gap_disc_desc *disc)
{
    struct ble_hs_adv_fields fields;
    struct ble_gap_conn_desc desc;
    if (!enabled || connecting || !has_room() || !ble_gap_conn_find_by_addr(&disc->addr, &desc) ||
        ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data))
        return;
    bool hid = fields.appearance == 0x03c4 || fields.appearance == 0x03c3;
    for (int i = 0; i < fields.num_uuids16; i++)
        if (fields.uuids16[i].value == HID_SERVICE)
            hid = true;
    if (!hid || (!pairing && !trusted(&disc->addr)))
        return;
    memset(candidate, 0, sizeof(candidate));
    if (fields.name && fields.name_len)
        memcpy(candidate, fields.name, RG_MIN(fields.name_len, sizeof(candidate)-1));
    else
        strcpy(candidate, "BLE gamepad");
    if (ble_gap_disc_cancel())
        return;
    connecting = true;
    rg_bt_status("Connecting", true, pairing);
    if (ble_gap_connect(own_addr, &disc->addr, 6000, NULL, gap_event, NULL))
    {
        connecting = false;
        scan();
    }
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    connection_t *c;
    switch (event->type)
    {
    case BLE_GAP_EVENT_DISC:
        discovery(&event->disc);
        break;
    case BLE_GAP_EVENT_CONNECT:
        connecting = false;
        if (event->connect.status)
            rg_bt_status("Connection failed", true, pairing);
        else
        {
            uint16_t handle = event->connect.conn_handle;
            if (!enabled || !has_room())
                ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
            else
            {
                int i = 0;
                while (connections[i].busy) i++;
                c = &connections[i];
                *c = (connection_t){.handle = handle, .busy = true, .setup_deadline = esp_timer_get_time() + 15000000};
                strlcpy(c->state.name, candidate, sizeof(c->state.name));
                c->xbox = strstr(candidate, "Xbox") != NULL;
                c->state.protocol = RG_BT_BLE;
                c->state.battery = RG_BT_UNKNOWN_BATTERY;
                if (ble_gap_security_initiate(handle))
                    fail(c, "Encryption failed");
            }
        }
        scan();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        c = lookup(event->enc_change.conn_handle);
        if (!c || c->ready)
            break;
        if (event->enc_change.status || ble_gap_conn_find(c->handle, &desc) || !desc.sec_state.encrypted)
            fail(c, "Pairing failed");
        else
        {
            c->state.device_id = rg_bt_id(desc.peer_id_addr.val);
            if (ble_gattc_disc_all_svcs(c->handle, service, c))
                fail(c, "Service discovery failed");
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_RX:
        c = lookup(event->notify_rx.conn_handle);
        if (c)
            notify(c, event->notify_rx.attr_handle, event->notify_rx.om);
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        c = lookup(event->disconnect.conn.conn_handle);
        if (c)
        {
            if (c->state.device_id)
                rg_bt_disconnect(c->state.device_id);
            c->busy = false;
            if (enabled && reconnect && !pairing && c->ready && attempts < 3)
            {
                attempts++;
                scan_until = esp_timer_get_time()/1000 + 10000;
                scan();
            }
        }
        break;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        if (!connecting && enabled)
        {
            pairing = false;
            rg_bt_status("Ready", true, false);
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    }
    return 0;
}

static void handle_command(const rg_bt_command_t *cmd)
{
    uint32_t now = esp_timer_get_time()/1000;
    if (cmd->op == BT_ENABLE || cmd->op == BT_PAIR || cmd->op == BT_RECONNECT)
    {
        if (cmd->op == BT_ENABLE)
            enabled = cmd->value;
        if (cmd->op == BT_RECONNECT)
            reconnect = cmd->value;
        pairing = enabled && cmd->op == BT_PAIR && cmd->value;
        attempts = 0;
        scan_until = now + (pairing ? 30000 : enabled && reconnect ? 10000 : 0);
        if (ble_gap_disc_active())
            ble_gap_disc_cancel();
        if (!enabled && connecting)
            ble_gap_conn_cancel();
        if (synced)
            rg_bt_status(pairing ? "Searching for BLE gamepads" : enabled ? "Ready" : "Off", enabled, pairing);
        scan();
    }
    for (int i = 0; i < CONFIG_RG_BT_MAX_CONTROLLERS; i++)
    {
        connection_t *c = &connections[i];
        if (!c->busy || (cmd->id && c->state.device_id != cmd->id))
            continue;
        if (!enabled || cmd->op == BT_CLEAR || cmd->op == BT_FORGET || cmd->op == BT_DISCONNECT)
        {
            c->setup_deadline = 0;
            c->ready = false;
            ble_gap_terminate(c->handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        if (cmd->op == BT_RUMBLE && c->ready && (c->state.capabilities & RG_BT_RUMBLE))
        {
            uint8_t data[8];
            rg_hid_xbox_output(data, cmd);
            for (int j = 0; j < c->count; j++)
            {
                report_t *r = &c->reports[j];
                if (r->type == 2 && r->id == 3)
                {
                    int rc = r->properties & BLE_GATT_CHR_F_WRITE_NO_RSP ?
                        ble_gattc_write_no_rsp_flat(c->handle, r->value, data, sizeof(data)) :
                        ble_gattc_write_flat(c->handle, r->value, data, sizeof(data), NULL, NULL);
                    if (rc) rg_bt_error(true);
                }
            }
        }
    }
    if (cmd->op == BT_CLEAR)
    {
        pairing = false;
        scan_until = 0;
        if (ble_gap_disc_active())
            ble_gap_disc_cancel();
        ble_store_clear();
    }
    if (cmd->op == BT_FORGET)
    {
        ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
        int count;
        if (!ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS))
            for (int i = 0; i < count; i++)
                if (rg_bt_id(peers[i].val) == cmd->id)
                    ble_store_util_delete_peer(&peers[i]);
    }
}

static void process(struct ble_npl_event *event)
{
    rg_bt_command_t cmd;
    while (xQueueReceive(queue, &cmd, 0))
        handle_command(&cmd);
}

static void timeout(struct ble_npl_event *event)
{
    uint32_t now = esp_timer_get_time()/1000;
    for (int i = 0; i < CONFIG_RG_BT_MAX_CONTROLLERS; i++)
    {
        connection_t *c = &connections[i];
        if (c->busy && !c->ready && c->setup_deadline && esp_timer_get_time() >= c->setup_deadline)
        {
            c->setup_deadline = 0;
            fail(c, "Controller setup timed out");
        }
    }
    if (pairing && (int32_t)(now - scan_until) >= 0)
    {
        pairing = false;
        rg_bt_status("Pairing finished", true, false);
    }
    ble_npl_callout_reset(&timer, ble_npl_time_ms_to_ticks32(250));
}

static void sync_host(void)
{
    if (ble_hs_util_ensure_addr(0) || ble_hs_id_infer_auto(0, &own_addr))
    {
        rg_bt_status("BLE address unavailable", false, false);
        return;
    }
    synced = true;
    rg_bt_status(enabled ? "Ready" : "Off", enabled, false);
    scan();
}

static void reset_host(int reason)
{
    synced = connecting = pairing = false;
    memset(connections, 0, sizeof(connections));
    rg_bt_status("BLE host reset", false, false);
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

bool rg_bt_backend_start(void)
{
    rg_bt_info_t info;
    rg_bt_info(&info);
    reconnect = info.reconnect;
    if (esp_hosted_bt_controller_init() != ESP_OK || esp_hosted_bt_controller_enable() != ESP_OK ||
        nimble_port_init() != ESP_OK)
    {
        rg_bt_status("C61 HCI unavailable", false, false);
        return false;
    }
    queue = xQueueCreate(12, sizeof(rg_bt_command_t));
    if (!queue)
    {
        rg_bt_status("BLE queue allocation failed", false, false);
        return false;
    }
    ble_hs_cfg.reset_cb = reset_host;
    ble_hs_cfg.sync_cb = sync_host;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_store_config_init();
    ble_npl_event_init(&work, process, NULL);
    ble_npl_callout_init(&timer, nimble_port_get_dflt_eventq(), timeout, NULL);
    ble_npl_callout_reset(&timer, ble_npl_time_ms_to_ticks32(250));
    deadline = esp_timer_get_time()/1000 + 10000;
    nimble_port_freertos_init(host_task);
    return true;
}

void rg_bt_backend_command(const rg_bt_command_t *cmd)
{
    if (queue && xQueueSend(queue, cmd, 0))
        ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &work);
    else
        rg_bt_error(true);
}

void rg_bt_backend_tick(void)
{
    if (deadline && (int32_t)(esp_timer_get_time()/1000 - deadline) >= 0)
    {
        deadline = 0;
        if (!synced)
            rg_bt_status("BLE synchronization timed out", false, false);
    }
}
#endif

