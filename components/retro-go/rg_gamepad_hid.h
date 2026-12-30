#pragma once
#include "rg_gamepad.h"

typedef struct {
    uint16_t offset;
    uint8_t id, bits, kind;
    int32_t min, max;
} rg_hid_field_t;

typedef struct {
    rg_hid_field_t fields[40];
    uint8_t count;
    bool xbox, rumble;
} rg_hid_map_t;

bool rg_hid_parse(rg_hid_map_t *map, const uint8_t *bytes, size_t size, bool xbox);
bool rg_hid_decode(const rg_hid_map_t *map, uint8_t id, const uint8_t *bytes, size_t size,
                   rg_gamepad_state_t *state);
bool rg_hid_xbox_output(uint8_t data[8], const rg_bt_command_t *command);
