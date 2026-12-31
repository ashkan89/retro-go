#include "rg_system.h"
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING)
#include "rg_gamepad.h"
#include <esp_hosted.h>
#include <esp_timer.h>
#include <nvs_flash.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <stdatomic.h>
#include <string.h>

#define NS_BT "Controllers"
#define MAX_PEERS 8

typedef struct {
    rg_bt_snapshot_t snapshot;
    uint32_t keys, pending, count;
    int64_t window;
#ifdef RG_PERF_PROFILE
    int64_t press_us;
#endif
} slot_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static slot_t slots[RG_BT_SLOTS];
static rg_bt_peer_t peers[MAX_PEERS];
static rg_gamepad_profile_t profiles[MAX_PEERS];
static rg_bt_info_t info = {
    .limit = CONFIG_RG_BT_MAX_CONTROLLERS,
    .transport = "SDIO",
    .host_version = "2.13.1",
#ifdef CONFIG_ESP_HOSTED_CP_TARGET_ESP32
    .radio = "ESP32-WROOM-32D",
    .protocols = RG_BT_CLASSIC | RG_BT_BLE,
#else
    .radio = "ESP32-C61",
    .protocols = RG_BT_BLE,
#endif
    .status = "Off",
};
static QueueHandle_t commands;
static bool dirty;
static unsigned physical_players;
#ifdef RG_PERF_PROFILE
static uint32_t sample_histogram[101], process_histogram[101];
static uint32_t report_count;
static uint64_t report_time;
#endif
static int64_t heartbeat;
static nvs_handle_t storage;
static atomic_bool stopped;
static StaticSemaphore_t worker_done_storage;
static SemaphoreHandle_t worker_done;

static int peer_index(uint32_t id)
{
    for (int i = 0; i < MAX_PEERS; i++)
        if (peers[i].id == id)
            return i;
    return -1;
}

static void profile_key(char *key, uint32_t id)
{
    const rg_app_t *current = rg_system_get_app();
    const char *scope = !strcmp(current->name, "launcher") ? "default" : current->configNs;
    snprintf(key, 48, "%08lx_%s", (unsigned long)id, scope);
}

static void load_profile(int index)
{
    char key[48];
    profile_key(key, peers[index].id);
    char *data = rg_settings_get_string(NS_BT, key, NULL);
    if (!data)
    {
        snprintf(key, sizeof(key), "%08lx_default", (unsigned long)peers[index].id);
        data = rg_settings_get_string(NS_BT, key, NULL);
    }
    if (data && strlen(data) == sizeof(profiles[index]) * 2)
    {
        uint8_t *dst = (uint8_t *)&profiles[index];
        for (size_t i = 0; i < sizeof(profiles[index]); i++)
        {
            char pair[3] = {data[2*i], data[2*i+1], 0};
            dst[i] = strtoul(pair, NULL, 16);
        }
        bool valid = true;
        for (int i = 0; i < BT_BUTTONS; i++)
            if (profiles[index].keys[i] > RG_KEY_COUNT)
                valid = false;
        if (!valid || profiles[index].deadzone > 90 || profiles[index].sensitivity < 25 ||
            profiles[index].sensitivity > 200 ||
            profiles[index].threshold > 100 || profiles[index].dpad > 2)
            rg_bt_defaults(&profiles[index]);
    }
    free(data);
}

void rg_bt_info(rg_bt_info_t *out)
{
    portENTER_CRITICAL(&lock);
    *out = info;
    for (int i = 0; i < RG_BT_SLOTS; i++)
    {
        rg_gamepad_state_t *s = &slots[i].snapshot.state;
        if (s->connected)
            out->features |= s->capabilities;
        if (s->connected && s->battery <= 10 && s->player >= 0)
            out->low_battery |= 1 << s->player;
    }
    portEXIT_CRITICAL(&lock);
}

void rg_bt_status(const char *status, bool available, bool pairing)
{
    portENTER_CRITICAL(&lock);
    info.available = available;
    info.pairing = pairing;
    strlcpy(info.status, status, sizeof(info.status));
    if (!available || !info.enabled)
        memset(slots, 0, sizeof(slots));
    portEXIT_CRITICAL(&lock);
}

void rg_bt_error(bool dropped)
{
    portENTER_CRITICAL(&lock);
    if (dropped)
        info.dropped++;
    else
        info.invalid++;
    portEXIT_CRITICAL(&lock);
}

void rg_bt_latency(uint32_t us)
{
    portENTER_CRITICAL(&lock);
    info.latency_us = us;
    portEXIT_CRITICAL(&lock);
}

bool rg_bt_snapshot(unsigned index, rg_bt_snapshot_t *out)
{
    if (index >= RG_BT_SLOTS)
        return false;
    portENTER_CRITICAL(&lock);
    *out = slots[index].snapshot;
    portEXIT_CRITICAL(&lock);
    return out->state.connected;
}

bool rg_bt_peer(unsigned index, rg_bt_peer_t *out)
{
    if (index >= MAX_PEERS)
        return false;
    portENTER_CRITICAL(&lock);
    *out = peers[index];
    portEXIT_CRITICAL(&lock);
    return out->id != 0;
}

static void assign_players(void)
{
    unsigned reserved = physical_players | (info.shared ? 0 : 1);
    if (info.shared)
        reserved &= ~1u;
    for (int i = 0; i < RG_BT_SLOTS; i++)
    {
        rg_gamepad_state_t *s = &slots[i].snapshot.state;
        if (!s->connected)
            continue;
        int p = peers[peer_index(s->device_id)].assignment;
        s->player = p;
        if (p >= 0)
            reserved |= 1u << p;
    }
    for (int index = 0; index < MAX_PEERS; index++)
    {
        if (!peers[index].id)
            continue;
        for (int i = 0; i < RG_BT_SLOTS; i++)
        {
            rg_gamepad_state_t *s = &slots[i].snapshot.state;
            if (!s->connected || s->device_id != peers[index].id || s->player != RG_INPUT_PLAYER_AUTO)
                continue;
            s->player = RG_INPUT_PLAYER_OFF;
            for (int p = 0; p < RG_PLAYER_COUNT; p++)
                if (!(reserved & (1u << p)))
                {
                    s->player = p;
                    reserved |= 1u << p;
                    break;
                }
        }
    }
}

void rg_bt_physical_players(unsigned mask)
{
    portENTER_CRITICAL(&lock);
    if (physical_players != mask)
    {
        physical_players = mask;
        assign_players();
    }
    portEXIT_CRITICAL(&lock);
}

void rg_bt_report(const rg_gamepad_state_t *state)
{
    int64_t now = esp_timer_get_time();
    rg_bt_command_t led = {0};
    portENTER_CRITICAL(&lock);
    if (stopped || !info.enabled || !info.available || !state->device_id || !(state->protocol & info.protocols))
        goto done;
    int index = peer_index(state->device_id);
    slot_t *slot = NULL;
    for (int i = 0; i < info.limit; i++)
    {
        if (slots[i].snapshot.state.device_id == state->device_id)
        {
            slot = &slots[i];
            break;
        }
        if (!slot && !slots[i].snapshot.state.connected)
            slot = &slots[i];
    }
    if (!slot)
    {
        info.dropped++;
        goto done;
    }
    if (index < 0)
    {
        index = peer_index(0);
        if (index < 0)
        {
            info.dropped++;
            goto done;
        }
        peers[index] = (rg_bt_peer_t){.id = state->device_id, .assignment = RG_INPUT_PLAYER_AUTO,
            .type = state->type, .protocol = state->protocol};
        strlcpy(peers[index].name, state->name, RG_BT_NAME_SIZE);
        dirty = true;
    }
    bool connected = slot->snapshot.state.connected;
    int player = slot->snapshot.state.player;
    slot->snapshot.state = *state;
    slot->snapshot.state.connected = true;
    slot->snapshot.state.timestamp_us = now;
    slot->snapshot.state.player = player;
    if (!connected)
    {
        assign_players();
        if (slot->snapshot.state.player >= 0 && (state->capabilities & RG_BT_LED))
            led = (rg_bt_command_t){.op = BT_LED, .id = state->device_id, .value = slot->snapshot.state.player};
    }
    uint32_t keys = rg_bt_map(&profiles[index], state);
#ifdef RG_PERF_PROFILE
    if (!slot->pending && (keys & ~slot->keys))
        slot->press_us = now;
#endif
    slot->pending |= keys & ~slot->keys;
    slot->keys = keys;
    if (!slot->window)
        slot->window = now;
    if (now - slot->window >= 1000000)
    {
        slot->snapshot.hz = slot->count * 1000000ULL / (now - slot->window);
        slot->window = now;
        slot->count = 0;
    }
    slot->count++;
    slot->snapshot.processing_us = esp_timer_get_time() - now;
#ifdef RG_PERF_PROFILE
    report_count++;
    report_time += slot->snapshot.processing_us;
    process_histogram[RG_MIN(100, slot->snapshot.processing_us / 10)]++;
#endif
done:
    portEXIT_CRITICAL(&lock);
    if (led.id)
        rg_bt_command(led);
}

void rg_bt_disconnect(uint32_t id)
{
    portENTER_CRITICAL(&lock);
    for (int i = 0; i < RG_BT_SLOTS; i++)
        if (!id || slots[i].snapshot.state.device_id == id)
            slots[i] = (slot_t){0};
    assign_players();
    portEXIT_CRITICAL(&lock);
}

uint32_t rg_bt_input(int player, uint32_t physical, bool consume)
{
    if (!commands)
        return physical;
    uint32_t keys = 0;
    bool assigned = false;
    portENTER_CRITICAL(&lock);
    for (int i = 0; i < RG_BT_SLOTS; i++)
    {
        slot_t *s = &slots[i];
        if (!s->snapshot.state.connected || s->snapshot.state.player != player)
            continue;
        assigned = true;
        keys |= s->keys | s->pending;
        if (consume)
        {
#ifdef RG_PERF_PROFILE
            if (s->pending)
            {
                uint32_t elapsed = esp_timer_get_time() - s->press_us;
                sample_histogram[RG_MIN(100, elapsed / 250)]++;
            }
#endif
            s->pending = 0;
            s->snapshot.sample_us = esp_timer_get_time() - s->snapshot.state.timestamp_us;
        }
    }
    if (!assigned || player != RG_PLAYER_1 || info.shared)
        keys |= physical;
    else
        keys |= physical & (RG_KEY_MENU | RG_KEY_OPTION);
    portEXIT_CRITICAL(&lock);
    return keys;
}

bool rg_bt_command(rg_bt_command_t command)
{
    return !stopped && commands && xQueueSend(commands, &command, 0) == pdTRUE;
}

void rg_bt_assignment(uint32_t id, int player)
{
    if (player < RG_INPUT_PLAYER_AUTO || player >= RG_PLAYER_COUNT)
        return;
    portENTER_CRITICAL(&lock);
    int index = peer_index(id);
    if (index >= 0)
    {
        peers[index].assignment = player;
        dirty = true;
        assign_players();
    }
    portEXIT_CRITICAL(&lock);
    if (player >= 0)
        rg_bt_command((rg_bt_command_t){.op = BT_LED, .id = id, .value = player});
}

bool rg_bt_profile(uint32_t id, rg_gamepad_profile_t *p, bool save)
{
    portENTER_CRITICAL(&lock);
    int index = peer_index(id);
    if (index >= 0)
    {
        if (save)
        {
            profiles[index] = *p;
            for (int i = 0; i < RG_BT_SLOTS; i++)
                if (slots[i].snapshot.state.device_id == id)
                {
                    slots[i].keys = rg_bt_map(p, &slots[i].snapshot.state);
                    slots[i].pending = 0;
                }
        }
        else
            *p = profiles[index];
    }
    portEXIT_CRITICAL(&lock);
    if (save && index >= 0)
    {
        char key[48], encoded[sizeof(*p) * 2 + 1];
        profile_key(key, id);
        for (size_t i = 0; i < sizeof(*p); i++)
            snprintf(encoded + i*2, 3, "%02x", ((uint8_t *)p)[i]);
        rg_settings_set_string(NS_BT, key, encoded);
    }
    return index >= 0;
}

#ifdef RG_PERF_PROFILE
static unsigned percentile(const uint32_t *histogram, unsigned unit)
{
    unsigned total = 0, sum = 0;
    for (int i = 0; i <= 100; i++)
        total += histogram[i];
    if (!total)
        return 0;
    for (int i = 0; i <= 100; i++)
    {
        sum += histogram[i];
        if (sum * 100 >= total * 95)
            return i * unit;
    }
    return 100 * unit;
}

void rg_bt_perf_report(void)
{
    static uint32_t samples[101], processing[101];
    rg_bt_info_t current;
    rg_bt_info(&current);
    unsigned connected = 0;
    portENTER_CRITICAL(&lock);
    for (int i = 0; i < RG_BT_SLOTS; i++)
        connected += slots[i].snapshot.state.connected;
    memcpy(samples, sample_histogram, sizeof(samples));
    memcpy(processing, process_histogram, sizeof(processing));
    memset(sample_histogram, 0, sizeof(sample_histogram));
    memset(process_histogram, 0, sizeof(process_histogram));
    uint32_t reports = report_count;
    uint64_t time = report_time;
    report_count = report_time = 0;
    portEXIT_CRITICAL(&lock);
    printf("RG-BT enabled=%d connected=%u reports=%lu processing_us=%llu p95_processing_us=%u "
           "p95_press_sample_us=%u rpc_rtt_us=%lu dropped=%lu invalid=%lu\n",
           current.enabled, connected, (unsigned long)reports, (unsigned long long)time,
           percentile(processing, 10), percentile(samples, 250), (unsigned long)current.latency_us,
           (unsigned long)current.dropped, (unsigned long)current.invalid);
}
#endif

static void hosted_event(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    if (event == ESP_HOSTED_EVENT_CP_HEARTBEAT)
    {
        portENTER_CRITICAL(&lock);
        heartbeat = esp_timer_get_time();
        portEXIT_CRITICAL(&lock);
    }
    else if (event == ESP_HOSTED_EVENT_TRANSPORT_FAILURE || event == ESP_HOSTED_EVENT_TRANSPORT_DOWN ||
             event == ESP_HOSTED_EVENT_CP_INIT)
    {
        rg_bt_info_t current;
        rg_bt_info(&current);
        if (current.available)
            rg_bt_status("Radio reset or link lost", false, false);
    }
}

static bool open_radio(void)
{
    char chip[24] = {0};
    uint32_t chip_id;
    esp_hosted_coprocessor_fwver_t version;
    if (esp_hosted_connect_to_slave() != ESP_OK ||
        esp_hosted_get_cp_info(&chip_id, chip, sizeof(chip)) != ESP_OK ||
        esp_hosted_get_coprocessor_fwversion(&version) != ESP_OK)
    {
        rg_bt_status("Radio unavailable", false, false);
        return false;
    }
    portENTER_CRITICAL(&lock);
    snprintf(info.firmware, sizeof(info.firmware), "%u.%u.%u", (unsigned)version.major1,
             (unsigned)version.minor1, (unsigned)version.patch1);
    portEXIT_CRITICAL(&lock);
    if (strcmp(chip, CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET) || version.major1 != 2 || version.minor1 != 13 ||
        version.patch1 != 1 || esp_hosted_configure_heartbeat(true, 1) != ESP_OK)
    {
        rg_bt_status("Check radio and firmware", false, false);
        return false;
    }
    portENTER_CRITICAL(&lock);
    heartbeat = esp_timer_get_time();
    portEXIT_CRITICAL(&lock);
    return rg_bt_backend_start();
}

static void worker(void *arg)
{
    bool started = arg != NULL;
    while (!stopped || uxQueueMessagesWaiting(commands))
    {
        rg_bt_command_t cmd;
        if (xQueueReceive(commands, &cmd, pdMS_TO_TICKS(100)))
        {
            if (cmd.op == BT_ENABLE && cmd.value && !started)
            {
                rg_bt_status("Starting radio", false, false);
                started = open_radio();
            }
            if (started)
                rg_bt_backend_command(&cmd);
            if (cmd.op == BT_FORGET || cmd.op == BT_CLEAR)
            {
                rg_bt_disconnect(cmd.id);
                portENTER_CRITICAL(&lock);
                for (int i = 0; i < MAX_PEERS; i++)
                    if (!cmd.id || peers[i].id == cmd.id)
                    {
                        peers[i] = (rg_bt_peer_t){0};
                        rg_bt_defaults(&profiles[i]);
                        dirty = true;
                    }
                portEXIT_CRITICAL(&lock);
            }
        }
        if (started && !stopped)
            rg_bt_backend_tick();
        rg_bt_peer_t copy[MAX_PEERS];
        portENTER_CRITICAL(&lock);
        bool save = dirty;
        if (save)
            memcpy(copy, peers, sizeof(copy));
        dirty = false;
        bool timeout = info.enabled && heartbeat && esp_timer_get_time() - heartbeat > 5000000;
        portEXIT_CRITICAL(&lock);
        if (timeout && started)
            rg_bt_status("Radio heartbeat lost", false, false);
        if (save && storage)
        {
            if (nvs_set_blob(storage, "peers", copy, sizeof(copy)) != ESP_OK || nvs_commit(storage) != ESP_OK)
                rg_bt_error(false);
        }
    }
    xSemaphoreGive(worker_done);
    vTaskDelete(NULL);
}

static bool prepare(void)
{
    if (commands)
        return true;
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        return false;
    if (!rg_network_hosted_init() ||
        esp_event_handler_register(ESP_HOSTED_EVENT, ESP_EVENT_ANY_ID, hosted_event, NULL) != ESP_OK)
        return false;
    commands = xQueueCreate(12, sizeof(rg_bt_command_t));
    if (!commands)
        return false;
    worker_done = xSemaphoreCreateBinaryStatic(&worker_done_storage);
    // Finish the SDIO handshake and allocate Hosted's receive buffers before
    // an emulator loads its ROM or the launcher starts Wi-Fi on the same bus.
    bool started = false;
#ifdef CONFIG_ESP_HOSTED_CP_TARGET_ESP32
    rg_bt_status("Starting radio", false, false);
    started = open_radio();
    if (!started)
    {
        vQueueDelete(commands);
        commands = NULL;
        esp_event_handler_unregister(ESP_HOSTED_EVENT, ESP_EVENT_ANY_ID, hosted_event);
        return false;
    }
#endif
    if (xTaskCreatePinnedToCore(worker, "rg_bt", 5120, started ? commands : NULL, 4, NULL, RG_TASK_AFFINITY_IO) != pdPASS)
    {
        esp_event_handler_unregister(ESP_HOSTED_EVENT, ESP_EVENT_ANY_ID, hosted_event);
        vQueueDelete(commands);
        commands = NULL;
        return false;
    }
    return true;
}

void rg_bt_setting(const char *key, int value)
{
    rg_settings_set_number(NS_BT, key, value);
    portENTER_CRITICAL(&lock);
    if (!strcmp(key, "Enabled"))
        info.enabled = value;
    else if (!strcmp(key, "Reconnect"))
        info.reconnect = value;
    else if (!strcmp(key, "Rumble"))
        info.rumble = value;
    else if (!strcmp(key, "Shared"))
    {
        info.shared = value;
        assign_players();
    }
    else if (!strcmp(key, "WiFi"))
        info.wifi = value;
    portEXIT_CRITICAL(&lock);
    if (!strcmp(key, "Enabled"))
    {
        if (!value)
            rg_bt_status("Off", false, false);
        else if (!prepare())
        {
            rg_bt_status("Radio initialization failed", false, false);
            return;
        }
        rg_bt_command((rg_bt_command_t){.op = BT_ENABLE, .value = value});
    }
    if (!strcmp(key, "Reconnect"))
        rg_bt_command((rg_bt_command_t){.op = BT_RECONNECT, .value = value});
}

void rg_bt_start(void)
{
    info.enabled = rg_settings_get_boolean(NS_BT, "Enabled", false);
    info.reconnect = rg_settings_get_boolean(NS_BT, "Reconnect", true);
    info.rumble = rg_settings_get_boolean(NS_BT, "Rumble", true);
    info.shared = rg_settings_get_boolean(NS_BT, "Shared", true);
    int wifi = rg_settings_get_number(NS_BT, "WiFi", 0);
    info.wifi = wifi >= 0 && wifi <= 2 ? wifi : 0;
    if (nvs_flash_init() == ESP_OK && nvs_open("rg_gamepads", NVS_READWRITE, &storage) == ESP_OK)
    {
        size_t size = sizeof(peers);
        if (nvs_get_blob(storage, "peers", peers, &size) != ESP_OK || size != sizeof(peers))
            memset(peers, 0, sizeof(peers));
    }
    for (int i = 0; i < MAX_PEERS; i++)
    {
        rg_bt_defaults(&profiles[i]);
        if (peers[i].id)
        {
            peers[i].name[RG_BT_NAME_SIZE-1] = 0;
            if (peers[i].assignment < RG_INPUT_PLAYER_AUTO || peers[i].assignment >= RG_PLAYER_COUNT)
                peers[i].assignment = RG_INPUT_PLAYER_AUTO;
            load_profile(i);
        }
    }
    if (info.enabled)
        rg_bt_setting("Enabled", 1);
    if (strcmp(rg_system_get_app()->name, "launcher") && info.wifi == 1)
        rg_network_init();
}

bool rg_bt_stop(bool switching_app)
{
    if (!commands)
        return false;
    bool handoff = false;
#ifdef CONFIG_ESP_HOSTED_CP_TARGET_ESP32
    if (switching_app)
        for (int i = 0; i < RG_BT_SLOTS; i++)
        {
            rg_bt_snapshot_t pad;
            if (rg_bt_snapshot(i, &pad))
                handoff = true;
        }
#endif
    stopped = true;
    if (!handoff)
        xQueueSend(commands, &(rg_bt_command_t){.op = BT_ENABLE}, pdMS_TO_TICKS(100));
    rg_bt_disconnect(0);
    if (xSemaphoreTake(worker_done, pdMS_TO_TICKS(2000)) != pdTRUE)
    {
        RG_LOGW("Bluetooth worker still busy at shutdown");
        return false;
    }
#ifdef CONFIG_ESP_HOSTED_CP_TARGET_ESP32
    return handoff && rg_bt_backend_handoff();
#else
    return false;
#endif
}
#endif








