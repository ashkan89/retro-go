#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RG_HID_MAX_FIELDS 32
#define RG_HID_MAX_REPORTS 8
#define RG_HID_REPORT_BYTES 64

enum { HID_PAD = 1, HID_KEYS = 2, HID_POINTER = 4 };

typedef struct {
    int32_t min, max;
    uint16_t offset, count, usage;
    uint8_t report, kind, page, size;
    bool array;
} rg_hid_field_t;

typedef struct {
    rg_hid_field_t fields[RG_HID_MAX_FIELDS];
    struct { uint16_t bits; uint8_t id; } reports[RG_HID_MAX_REPORTS];
    uint8_t field_count, report_count, kinds;
    bool numbered;
} rg_hid_layout_t;

typedef struct {
    uint32_t keys[8], mouse_buttons, pad_buttons;
    int dx, dy, wheel, pan;
    int16_t axes[6];
    uint8_t hat, directions, kinds;
    bool has_buttons;
} rg_hid_state_t;

bool rg_usb_hid_parse(rg_hid_layout_t *layout, const uint8_t *descriptor, size_t length);
bool rg_usb_hid_decode(const rg_hid_layout_t *layout, const uint8_t *data, size_t length, rg_hid_state_t *out);
uint64_t rg_usb_hid_pad_sources(const rg_hid_state_t *state);
