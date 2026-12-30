// Host regression cases for USB report IDs, packed axes, button masks and rollover.
#include "rg_hid_report.h"
#include <assert.h>
#include <stdio.h>

static void mouse(void)
{
    const uint8_t descriptor[] = {
        0x05,1, 0x09,2, 0xa1,1, 0x85,3, 0x09,1, 0xa1,0,
        0x05,9, 0x19,1, 0x29,16, 0x15,0, 0x25,1, 0x75,1, 0x95,16, 0x81,2,
        0x05,1, 0x09,0x30, 0x09,0x31, 0x16,0,0xf8, 0x26,0xff,7, 0x75,12, 0x95,2, 0x81,6,
        0x09,0x38, 0x15,0x81, 0x25,0x7f, 0x75,8, 0x95,1, 0x81,6,
        0x05,12, 0x0a,0x38,2, 0x81,6, 0xc0,0xc0,
    };
    rg_hid_layout_t layout;
    rg_hid_state_t state;
    assert(rg_usb_hid_parse(&layout, descriptor, sizeof(descriptor)));
    assert(layout.kinds == HID_POINTER);
    uint8_t report[] = {3, 0x83, 0x80, 0xff, 0x0f, 0x10, 0xfe, 3};
    assert(rg_usb_hid_decode(&layout, report, sizeof(report), &state));
    assert(state.mouse_buttons == 0x8083 && state.dx == -1 && state.dy == 256);
    assert(state.wheel == -2 && state.pan == 3);
    assert(!rg_usb_hid_decode(&layout, report, sizeof(report) - 1, &state));
    report[0] = 9;
    assert(!rg_usb_hid_decode(&layout, report, sizeof(report), &state));
    for (size_t i = 0; i < sizeof(descriptor); ++i)
        assert(!rg_usb_hid_parse(&layout, descriptor, i));
}

static void keyboard(void)
{
    const uint8_t descriptor[] = {
        0x05,1, 0x09,6, 0xa1,1, 0x05,7, 0x19,0xe0, 0x29,0xe7, 0x15,0, 0x25,1,
        0x75,1, 0x95,8, 0x81,2, 0x95,1, 0x75,8, 0x81,1,
        0x19,0, 0x29,0x65, 0x25,0x65, 0x95,6, 0x81,0, 0xc0,
    };
    const uint8_t report[] = {0x22,0,4,7,0x28,0x52,0,0};
    rg_hid_layout_t layout;
    rg_hid_state_t state;
    assert(rg_usb_hid_parse(&layout, descriptor, sizeof(descriptor)));
    assert(rg_usb_hid_decode(&layout, report, sizeof(report), &state));
    assert(state.keys[7] == 0x22 && state.keys[0] == ((1u << 4) | (1u << 7)));
    assert(state.keys[1] == 1u << 8 && state.keys[2] == 1u << 18);
    const uint8_t bitmap[] = {
        0x05,1, 0x09,6, 0xa1,1, 0x05,7, 0x19,4, 0x29,0x13, 0x15,0, 0x25,1,
        0x75,1, 0x95,16, 0x81,2, 0xc0,
    };
    assert(rg_usb_hid_parse(&layout, bitmap, sizeof(bitmap)));
    assert(rg_usb_hid_decode(&layout, (uint8_t[]){0xff,0xff}, 2, &state));
    assert(state.keys[0] == 0xffff0);
}

static void gamepad(void)
{
    const uint8_t descriptor[] = {
        0x05,1, 0x09,5, 0xa1,1, 0x85,1, 0x05,9, 0x19,1, 0x29,32, 0x15,0, 0x25,1,
        0x75,1, 0x95,32, 0x81,2, 0x05,1, 0x09,0x39, 0x25,7, 0x75,4, 0x95,1, 0x81,0x42,
        0x81,1, 0x09,0x30, 0x09,0x31, 0x09,0x33, 0x09,0x34, 0x16,0,0x80, 0x26,0xff,0x7f,
        0x75,16, 0x95,4, 0x81,2, 0xc0,
    };
    uint8_t report[] = {1, 0x81,0,0,0x80, 1, 0,0x80, 0,0, 0xff,0x7f, 0x10,0};
    rg_hid_layout_t layout;
    rg_hid_state_t state;
    assert(rg_usb_hid_parse(&layout, descriptor, sizeof(descriptor)));
    assert(rg_usb_hid_decode(&layout, report, sizeof(report), &state));
    uint64_t sources = rg_usb_hid_pad_sources(&state);
    assert((uint32_t)sources == 0x80000081);
    assert((sources >> 32) == (3 | (1u << 4) | (1u << 11)));
    report[5] = 0xf;
    assert(rg_usb_hid_decode(&layout, report, sizeof(report), &state));
    assert((rg_usb_hid_pad_sources(&state) >> 32 & 15) == 0);
}

int main(void)
{
    mouse();
    keyboard();
    gamepad();
    puts("PASS: mouse, keyboard and gamepad HID reports");
    return 0;
}
