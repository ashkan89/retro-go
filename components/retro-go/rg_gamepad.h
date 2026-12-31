#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RG_BT_SLOTS 4
#define RG_BT_UNKNOWN_BATTERY 255
#define RG_BT_NAME_SIZE 32
enum { RG_BT_CLASSIC = 1, RG_BT_BLE = 2 };
enum { RG_BT_RUMBLE = 1, RG_BT_LED = 2, RG_BT_BATTERY = 4 };
enum { RG_BT_GENERIC, RG_BT_XBOX, RG_BT_PLAYSTATION, RG_BT_NINTENDO };
enum {
    BT_UP, BT_RIGHT, BT_DOWN, BT_LEFT, BT_SELECT, BT_START, BT_HOME, BT_CAPTURE,
    BT_EAST, BT_SOUTH, BT_NORTH, BT_WEST, BT_L1, BT_R1, BT_L2, BT_R2, BT_L3, BT_R3,
    BT_BUTTONS
};

typedef struct {
    uint32_t device_id, buttons, sequence;
    int16_t axis[4];
    uint16_t trigger[2];
    uint8_t battery, type, protocol, capabilities;
    int8_t player;
    bool connected;
    uint64_t timestamp_us;
    char name[RG_BT_NAME_SIZE];
} rg_gamepad_state_t;

typedef struct {
    uint8_t keys[BT_BUTTONS], deadzone, sensitivity, invert, threshold, dpad;
    int16_t center[4];
} rg_gamepad_profile_t;

typedef struct {
    uint32_t id;
    char name[RG_BT_NAME_SIZE];
    int8_t assignment;
    uint8_t protocol, type;
} rg_bt_peer_t;

typedef struct {
    bool available, enabled, pairing, reconnect, rumble, shared;
    uint8_t protocols, limit, wifi;
    const char *radio, *transport, *host_version;
    uint8_t features;
    uint32_t dropped, invalid, latency_us;
    uint8_t low_battery;
    char firmware[16], status[48];
} rg_bt_info_t;

typedef struct {
    rg_gamepad_state_t state;
    uint32_t hz, processing_us, sample_us;
} rg_bt_snapshot_t;

enum { BT_ENABLE, BT_PAIR, BT_RECONNECT, BT_DISCONNECT, BT_FORGET, BT_CLEAR, BT_RUMBLE, BT_LED, BT_PROBE, BT_HANDOFF };
typedef struct {
    uint32_t id;
    uint8_t op, value, strong, weak;
    uint16_t duration;
} rg_bt_command_t;

uint32_t rg_bt_id(const uint8_t addr[6]);
void rg_bt_defaults(rg_gamepad_profile_t *profile);
uint32_t rg_bt_map(const rg_gamepad_profile_t *profile, const rg_gamepad_state_t *state);
void rg_bt_start(void);
bool rg_bt_stop(bool switching_app);
void rg_bt_status(const char *status, bool available, bool pairing);
void rg_bt_report(const rg_gamepad_state_t *state);
void rg_bt_disconnect(uint32_t id);
void rg_bt_error(bool dropped);
void rg_bt_latency(uint32_t us);
void rg_bt_physical_players(unsigned mask);
void rg_bt_perf_report(void);
void rg_bt_info(rg_bt_info_t *info);
bool rg_bt_snapshot(unsigned slot, rg_bt_snapshot_t *snapshot);
bool rg_bt_peer(unsigned slot, rg_bt_peer_t *peer);
void rg_bt_assignment(uint32_t id, int player);
bool rg_bt_profile(uint32_t id, rg_gamepad_profile_t *profile, bool save);
void rg_bt_setting(const char *key, int value);
bool rg_bt_command(rg_bt_command_t command);
uint32_t rg_bt_input(int player, uint32_t physical, bool consume);
void rg_bt_menu(void);
bool rg_bt_backend_start(void);
#ifdef CONFIG_ESP_HOSTED_CP_TARGET_ESP32
bool rg_bt_backend_handoff(void);
#endif
void rg_bt_backend_command(const rg_bt_command_t *command);
void rg_bt_backend_tick(void);



