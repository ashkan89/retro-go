#pragma once

#include <stdbool.h>

// Input owns the shared host library. Initialize it, register the class clients,
// then start enumeration. Stop and drain the root port before a warm reboot.
bool rg_usb_host_init(void);
void rg_usb_host_start(void);
void rg_usb_host_stop(void);
