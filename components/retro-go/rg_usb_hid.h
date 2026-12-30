#pragma once

#include "rg_input.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RG_USB_HID_MAX_GAMEPADS 2

typedef enum
{
    RG_USB_HID_GAMEPAD = 0,
    RG_USB_HID_KEYBOARD,
    RG_USB_HID_MOUSE,
    RG_USB_HID_DEVICE_COUNT,
} rg_usb_hid_device_t;

bool rg_usb_hid_init(void);
void rg_usb_hid_deinit(void);
void rg_usb_hid_load_settings(void);
uint32_t rg_usb_hid_get_gamepad_state(int instance);
uint32_t rg_usb_hid_get_keyboard_state(void);
uint32_t rg_usb_hid_get_mouse_state(void);
bool rg_usb_hid_keyboard(uint32_t keys[8]);
bool rg_usb_hid_mouse(rg_mouse_t *mouse);

bool rg_usb_hid_get_enabled(void);
void rg_usb_hid_set_enabled(bool enabled);
uint32_t rg_usb_hid_get_connected(void);
bool rg_usb_hid_get_gamepad_connected(int instance);

uint32_t rg_usb_hid_get_mapping(rg_usb_hid_device_t device, int key_index);
void rg_usb_hid_set_mapping(rg_usb_hid_device_t device, int key_index, uint32_t source);
void rg_usb_hid_reset_mappings(rg_usb_hid_device_t device);
bool rg_usb_hid_capture_source(rg_usb_hid_device_t device, uint32_t *source, int timeout_ms);
void rg_usb_hid_source_name(rg_usb_hid_device_t device, uint32_t source, char *out, size_t out_size);
