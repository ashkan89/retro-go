#include "rg_system.h"
#include "rg_usb_hid.h"
#include "rg_hid_report.h"

#if defined(ESP_PLATFORM) && defined(RG_ENABLE_USB_HID_HOST)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "usb/hid_host.h"
#include "usb/hid_usage_keyboard.h"

#define USB_HID_SETTING_ENABLE "USBHIDEnabled"
#define USB_HID_MOUSE_HOLD_US 80000
#define USB_HID_AXIS_DEADZONE 8
#define USB_HID_INTERFACES 6

#define SOURCE_TYPE(v) ((uint8_t)((v) >> 28))
#define SOURCE_KEYBOARD 1
#define SOURCE_MOUSE_BUTTON 2
#define SOURCE_MOUSE_MOTION 3
#define SOURCE_GENERIC_BIT 4
#define SOURCE_GENERIC_AXIS 5
#define SOURCE_PAD 6
#define SOURCE_WHEEL 7
#define SOURCE_PAD_DEFAULT 8
#define SOURCE(type, index) (((uint32_t)(type) << 28) | (index))

typedef struct
{
    hid_host_device_handle_t handle;
    uint8_t event;
} hid_event_t;

enum
{
    USB_HID_EVENT_CONNECTED = HID_HOST_DRIVER_EVENT_CONNECTED,
    USB_HID_EVENT_RECOVER = 0x80,
};

static QueueHandle_t hid_event_queue;
static volatile bool hid_running;
static volatile bool hid_enabled;
static volatile uint32_t connected_mask;
static portMUX_TYPE hid_lock = portMUX_INITIALIZER_UNLOCKED;

static uint32_t mappings[RG_USB_HID_DEVICE_COUNT][RG_KEY_COUNT];
_Static_assert(HID_PAD == (1 << RG_USB_HID_GAMEPAD) && HID_KEYS == (1 << RG_USB_HID_KEYBOARD) &&
               HID_POINTER == (1 << RG_USB_HID_MOUSE), "HID device masks");
typedef struct {
    hid_host_device_handle_t handle;
    rg_hid_layout_t layout;
    int instance;
    uint32_t keys[8], buttons;
    uint32_t report_keys[RG_HID_MAX_REPORTS][8];
    uint64_t pad;
    uint8_t button_count;
    uint8_t report[RG_HID_REPORT_BYTES];
    size_t length;
    bool boot;
} interface_t;

static interface_t interfaces[USB_HID_INTERFACES];
static interface_t *gamepads[RG_USB_HID_MAX_GAMEPADS];
static uint32_t keyboard_keys[8];
static rg_mouse_t mouse;
static int64_t mouse_motion_until[8];

static volatile int capture_device = -1;
static volatile uint32_t capture_result;
// HID button usages start at 1. Directional sources follow the 32 buttons.
static const uint8_t pad_defaults[RG_KEY_COUNT] = {
    32, 33, 34, 35, 8, 9, 12, 13, 0, 1, 2, 3, 4, 5, 10, 11
};

static const uint16_t default_keyboard[RG_KEY_COUNT] = {
    [0] = HID_KEY_UP,
    [1] = HID_KEY_RIGHT,
    [2] = HID_KEY_DOWN,
    [3] = HID_KEY_LEFT,
    [4] = HID_KEY_TAB,
    [5] = HID_KEY_ENTER,
    [6] = HID_KEY_ESC,
    [7] = HID_KEY_F1,
    [8] = HID_KEY_Z,
    [9] = HID_KEY_X,
    [10] = HID_KEY_A,
    [11] = HID_KEY_S,
    [12] = HID_KEY_Q,
    [13] = HID_KEY_W,
    [14] = HID_KEY_C,
    [15] = HID_KEY_V,
};

static const uint8_t default_mouse[RG_KEY_COUNT] = {
    [4] = 4, [5] = 5, [6] = 3, [7] = 6, [8] = 1, [9] = 2,
    [10] = 7, [11] = 8,
};

static void mapping_key(char *out, size_t out_size, rg_usb_hid_device_t device, int key_index)
{
    snprintf(out, out_size, "USBMap%d_%02d", (int)device, key_index);
}

static uint32_t default_mapping(rg_usb_hid_device_t device, int key_index)
{
    if (device == RG_USB_HID_KEYBOARD && default_keyboard[key_index])
        return SOURCE(SOURCE_KEYBOARD, default_keyboard[key_index]);
    if (device == RG_USB_HID_GAMEPAD)
        return SOURCE(SOURCE_PAD_DEFAULT, pad_defaults[key_index]);
    if (device == RG_USB_HID_MOUSE && default_mouse[key_index])
        return SOURCE(SOURCE_MOUSE_BUTTON, default_mouse[key_index] - 1);
    if (device == RG_USB_HID_MOUSE && key_index >= 12)
        return SOURCE(SOURCE_WHEEL, key_index - 12);
    return 0;
}

static void load_mappings(void)
{
    char key[16];
    for (int device = 0; device < RG_USB_HID_DEVICE_COUNT; ++device)
    {
        for (int i = 0; i < RG_KEY_COUNT; ++i)
        {
            mapping_key(key, sizeof(key), device, i);
            mappings[device][i] = (uint32_t)rg_settings_get_number(
                NS_GLOBAL, key, default_mapping((rg_usb_hid_device_t)device, i));
        }
    }
}

static void finish_capture(uint32_t source)
{
    if (source && capture_device >= 0 && capture_result == 0)
        capture_result = source;
}

static interface_t *find_interface(hid_host_device_handle_t handle)
{
    for (int i = 0; i < USB_HID_INTERFACES; ++i)
        if (interfaces[i].handle == handle)
            return &interfaces[i];
    return NULL;
}

static void update_devices(void)
{
    uint32_t kinds = 0;
    uint32_t buttons = 0;
    memset(keyboard_keys, 0, sizeof(keyboard_keys));
    for (int i = 0; i < USB_HID_INTERFACES; ++i)
    {
        interface_t *iface = &interfaces[i];
        if (!iface->handle) continue;
        kinds |= iface->layout.kinds;
        buttons |= iface->buttons;
        for (int j = 0; j < 8; ++j)
            keyboard_keys[j] |= iface->keys[j];
    }
    connected_mask = kinds;
    if (hid_enabled) mouse.pressed |= buttons & ~mouse.buttons;
    mouse.buttons = buttons;
    if (!(kinds & HID_POINTER))
    {
        mouse = (rg_mouse_t){0};
        memset(mouse_motion_until, 0, sizeof(mouse_motion_until));
    }
}

static int accumulate(int current, int delta, int limit)
{
    int64_t sum = (int64_t)current + delta;
    return RG_MAX(-limit, RG_MIN(sum, limit));
}

static void process_pointer(interface_t *iface, const rg_hid_state_t *state)
{
    uint32_t pressed = 0;
    if (state->has_buttons)
    {
        pressed = state->mouse_buttons & ~iface->buttons;
        iface->buttons = state->mouse_buttons;
    }
    if (!hid_enabled && capture_device != RG_USB_HID_MOUSE) return;
    mouse.dx = accumulate(mouse.dx, state->dx, 32767);
    mouse.dy = accumulate(mouse.dy, state->dy, 32767);
    mouse.wheel = accumulate(mouse.wheel, state->wheel, 127);
    mouse.pan = accumulate(mouse.pan, state->pan, 127);
    int64_t now = rg_system_timer();
    const int motion[] = {state->dx, state->dy, state->wheel, state->pan};
    if (capture_device == RG_USB_HID_MOUSE && pressed)
        finish_capture(SOURCE(SOURCE_MOUSE_BUTTON, __builtin_ctz(pressed)));
    for (int i = 0; i < 4; ++i)
    {
        if (!motion[i]) continue;
        int direction = i * 2 + (motion[i] > 0);
        mouse_motion_until[direction] = now + USB_HID_MOUSE_HOLD_US;
        mouse_motion_until[direction ^ 1] = 0;
        if (capture_device == RG_USB_HID_MOUSE && (i >= 2 || abs(motion[i]) >= 3))
            finish_capture(i < 2 ? SOURCE(SOURCE_MOUSE_MOTION, direction) : SOURCE(SOURCE_WHEEL, direction - 4));
    }
}

static void process_report(interface_t *iface, const uint8_t *data, size_t length)
{
    rg_hid_state_t state = {0};
    if (iface->boot)
    {
        state.kinds = iface->layout.kinds;
        if (state.kinds == HID_KEYS && length >= 8)
        {
            state.keys[7] = data[0];
            for (int i = 2; i < 8; ++i)
                if (data[i] >= 4) state.keys[data[i] / 32] |= 1u << (data[i] % 32);
        }
        else if (state.kinds == HID_POINTER && length >= 3)
        {
            state.has_buttons = true;
            state.mouse_buttons = data[0];
            state.dx = (int8_t)data[1];
            state.dy = (int8_t)data[2];
            if (length >= 4) state.wheel = (int8_t)data[3];
            if (length >= 5) state.pan = (int8_t)data[4];
        }
        else return;
    }
    else if (!rg_usb_hid_decode(&iface->layout, data, length, &state))
        return;

    if (state.kinds & HID_KEYS)
    {
        if (iface->layout.numbered && !iface->boot)
        {
            // A keyboard can send modifiers and the key bitmap on different IDs.
            for (int i = 0; i < iface->layout.report_count; ++i)
                if (iface->layout.reports[i].id == data[0])
                    memcpy(iface->report_keys[i], state.keys, sizeof(state.keys));
            for (int i = 0; i < iface->layout.report_count; ++i)
                for (int j = 0; j < 8; ++j)
                    state.keys[j] |= iface->report_keys[i][j];
        }
        for (int i = 0; i < 8; ++i)
        {
            uint32_t pressed = state.keys[i] & ~iface->keys[i];
            if (capture_device == RG_USB_HID_KEYBOARD && pressed)
                finish_capture(SOURCE(SOURCE_KEYBOARD, i * 32 + __builtin_ctz(pressed)));
            iface->keys[i] = state.keys[i];
        }
    }
    if (state.kinds & HID_POINTER)
        process_pointer(iface, &state);
    if ((state.kinds & HID_PAD) && iface->instance >= 0)
    {
        uint64_t sources = rg_usb_hid_pad_sources(&state);
        if (!state.has_buttons) sources |= iface->pad & UINT32_MAX;
        uint64_t pressed = sources & ~iface->pad;
        if (capture_device == RG_USB_HID_GAMEPAD && pressed)
            finish_capture(SOURCE(SOURCE_PAD, __builtin_ctzll(pressed)));
        iface->pad = sources;
        memcpy(iface->report, data, length);
        iface->length = length;
    }
    update_devices();
}

static void clear_interface(interface_t *iface, bool remove)
{
    if (remove)
    {
        if (iface->instance >= 0)
            gamepads[iface->instance] = NULL;
        iface->handle = NULL;
    }
    memset(iface->keys, 0, sizeof(iface->keys));
    memset(iface->report_keys, 0, sizeof(iface->report_keys));
    iface->buttons = 0;
    iface->length = 0;
    iface->pad = 0;
    if (iface->layout.kinds & HID_POINTER)
    {
        mouse = (rg_mouse_t){0};
        memset(mouse_motion_until, 0, sizeof(mouse_motion_until));
    }
    update_devices();
}

static void interface_callback(hid_host_device_handle_t handle, hid_host_interface_event_t event, void *arg)
{
    (void)arg;
    uint8_t data[RG_HID_REPORT_BYTES];
    size_t length = 0;
    if (event == HID_HOST_INTERFACE_EVENT_INPUT_REPORT &&
        (hid_host_device_get_raw_input_report_data(handle, data, sizeof(data), &length) != ESP_OK ||
         length > sizeof(data)))
        return;
    portENTER_CRITICAL(&hid_lock);
    interface_t *iface = find_interface(handle);
    if (iface && event == HID_HOST_INTERFACE_EVENT_INPUT_REPORT)
        process_report(iface, data, length);
    else if (iface && (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED || event == HID_HOST_INTERFACE_EVENT_TRANSFER_ERROR))
        clear_interface(iface, event == HID_HOST_INTERFACE_EVENT_DISCONNECTED);
    portEXIT_CRITICAL(&hid_lock);

    if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED)
        hid_host_device_close(handle);
    else if (event == HID_HOST_INTERFACE_EVENT_TRANSFER_ERROR)
    {
        hid_event_t queued = {.handle = handle, .event = USB_HID_EVENT_RECOVER};
        if (!hid_event_queue || xQueueSend(hid_event_queue, &queued, 0) != pdTRUE)
            RG_LOGE("USB HID recovery queue is full");
    }
}

static void driver_callback(hid_host_device_handle_t handle, hid_host_driver_event_t event, void *arg)
{
    (void)arg;
    hid_event_t queued = {.handle = handle, .event = event};
    if (hid_running && hid_event_queue)
        xQueueSend(hid_event_queue, &queued, 0);
}

static bool open_hid_interface(hid_host_device_handle_t handle, const hid_host_device_config_t *config)
{
    // A boot-attached controller can arrive while the emulator allocates its
    // first frame. Retry only transient allocation failures on the worker.
    for (int attempt = 0; attempt < 3 && hid_running; ++attempt)
    {
        if (attempt)
        {
            rg_task_delay(25);
            if (!hid_running)
                return false;
        }
        esp_err_t err = hid_host_device_open(handle, config);
        if (err != ESP_ERR_NO_MEM)
            return err == ESP_OK;
    }
    if (hid_running)
    {
        RG_LOGE("USB HID allocation failed, free internal=%u, largest DMA block=%u, free PSRAM=%u",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
    return false;
}

static void hid_device_task(void *arg)
{
    (void)arg;
    hid_event_t event;
    while (hid_running)
    {
        if (xQueueReceive(hid_event_queue, &event, pdMS_TO_TICKS(100)) != pdTRUE)
            continue;
        if (!hid_running)
            break;
        if (event.event == USB_HID_EVENT_RECOVER)
        {
            hid_host_dev_params_t params;
            if (hid_host_device_get_params(event.handle, &params) == ESP_OK)
            {
                hid_host_device_stop(event.handle);
                esp_err_t err = hid_host_device_start(event.handle);
                if (err == ESP_OK)
                    RG_LOGI("USB HID interface recovered");
                else
                    RG_LOGE("USB HID recovery failed: %s", esp_err_to_name(err));
            }
            continue;
        }
        if (event.event != USB_HID_EVENT_CONNECTED)
            continue;

        hid_host_dev_params_t params;
        if (hid_host_device_get_params(event.handle, &params) != ESP_OK)
            continue;
        const hid_host_device_config_t config = {
            .callback = interface_callback,
            .callback_arg = NULL,
        };
        if (!open_hid_interface(event.handle, &config))
            continue;
        interface_t *iface = find_interface(NULL);
        if (!iface)
        {
            hid_host_device_close(event.handle);
            continue;
        }
        size_t length = 0;
        uint8_t *descriptor = hid_host_get_report_descriptor(event.handle, &length);
        iface->boot = !rg_usb_hid_parse(&iface->layout, descriptor, length);
        iface->button_count = 0;
        for (int i = 0; i < iface->layout.field_count; ++i)
        {
            const rg_hid_field_t *field = &iface->layout.fields[i];
            if (field->kind == HID_PAD && field->page == 9)
                iface->button_count = RG_MAX(iface->button_count, RG_MIN(32, field->usage + field->count - 1));
        }
        if (params.sub_class == HID_SUBCLASS_BOOT_INTERFACE)
        {
            if (iface->boot)
                iface->layout.kinds = params.proto == HID_PROTOCOL_KEYBOARD ? HID_KEYS :
                                      params.proto == HID_PROTOCOL_MOUSE ? HID_POINTER : 0;
            esp_err_t protocol = hid_class_request_set_protocol(event.handle,
                iface->boot ? HID_REPORT_PROTOCOL_BOOT : HID_REPORT_PROTOCOL_REPORT);
            if (protocol != ESP_OK && iface->boot)
                iface->layout.kinds = 0;
            if (params.proto == HID_PROTOCOL_KEYBOARD)
                hid_class_request_set_idle(event.handle, 0, 0);
        }
        else if (iface->boot)
            iface->layout.kinds = 0;

        int instance = -1;
        if (iface->layout.kinds & HID_PAD)
        {
            for (int i = 0; i < RG_USB_HID_MAX_GAMEPADS; ++i)
                if (!gamepads[i])
                {
                    instance = i;
                    break;
                }
            if (instance < 0)
                iface->layout.kinds &= ~HID_PAD;
        }
        if (!iface->layout.kinds)
        {
            hid_host_device_close(event.handle);
            continue;
        }
        portENTER_CRITICAL(&hid_lock);
        iface->instance = instance;
        iface->handle = event.handle;
        if (instance >= 0)
            gamepads[instance] = iface;
        update_devices();
        portEXIT_CRITICAL(&hid_lock);
        if (hid_host_device_start(event.handle) != ESP_OK)
        {
            portENTER_CRITICAL(&hid_lock);
            clear_interface(iface, true);
            portEXIT_CRITICAL(&hid_lock);
            hid_host_device_close(event.handle);
            continue;
        }
        RG_LOGI("USB HID interface connected (protocol=%d, interface=%d, instance=%d)",
                params.proto, params.iface_num, instance);
    }
    vTaskDelete(NULL);
}

bool rg_usb_hid_init(void)
{
    if (hid_running)
        return true;
    hid_event_queue = xQueueCreate(8, sizeof(hid_event_t));
    if (!hid_event_queue)
    {
        RG_LOGE("Unable to allocate USB HID event queue");
        return false;
    }

    const hid_host_driver_config_t config = {
        .create_background_task = true,
        .task_priority = RG_TASK_PRIORITY_8,
        .stack_size = 4096,
        .core_id = RG_TASK_AFFINITY_IO,
        .callback = driver_callback,
        .callback_arg = NULL,
    };
    esp_err_t err = hid_host_install(&config);
    if (err != ESP_OK)
    {
        RG_LOGE("USB HID host install failed: %s", esp_err_to_name(err));
        vQueueDelete(hid_event_queue);
        hid_event_queue = NULL;
        return false;
    }
    hid_running = true;
    if (xTaskCreatePinnedToCore(hid_device_task, "usb_hid", 4096, NULL,
                                RG_TASK_PRIORITY_7, NULL, RG_TASK_AFFINITY_IO) != pdPASS)
    {
        RG_LOGE("Unable to create USB HID input task");
        hid_running = false;
        hid_host_uninstall();
        vQueueDelete(hid_event_queue);
        hid_event_queue = NULL;
        return false;
    }
    RG_LOGI("USB HID host ready (input %s)", hid_enabled ? "enabled" : "disabled");
    return true;
}

void rg_usb_hid_deinit(void)
{
    hid_enabled = false;
    hid_running = false;
}

void rg_usb_hid_load_settings(void)
{
    load_mappings();
    hid_enabled = rg_settings_get_boolean(NS_GLOBAL, USB_HID_SETTING_ENABLE, true);
    RG_LOGI("USB HID settings loaded (input %s)", hid_enabled ? "enabled" : "disabled");
}

static bool source_active(int instance, uint32_t source, int64_t now)
{
    uint8_t type = SOURCE_TYPE(source);
    if (type == SOURCE_KEYBOARD)
        return rg_input_key_down(keyboard_keys, source & 0xff);
    if (type == SOURCE_MOUSE_BUTTON)
        return (mouse.buttons & (1U << (source & 31))) != 0;
    if (type == SOURCE_MOUSE_MOTION)
        return mouse_motion_until[source & 3] > now;
    if (type == SOURCE_WHEEL)
        return mouse_motion_until[4 + (source & 3)] > now;
    if (instance < 0 || !gamepads[instance])
        return false;
    const interface_t *iface = gamepads[instance];
    if (type == SOURCE_PAD || type == SOURCE_PAD_DEFAULT)
    {
        unsigned index = source & 63;
        uint64_t mask = UINT64_C(1) << index;
        if (type == SOURCE_PAD_DEFAULT)
        {
            if (index >= 32 && index < 36)
            {
                static const uint8_t axes[] = {38, 37, 39, 36};
                mask |= UINT64_C(1) << axes[index - 32];
            }
            if (iface->button_count <= 8)
            {
                if (index == 8 || index == 9)
                    mask = UINT64_C(1) << (index - 2);
            }
            else if (index == 4 || index == 5)
                mask |= UINT64_C(1) << (index + 2);
        }
        return (iface->pad & mask) != 0;
    }
    if (type == SOURCE_GENERIC_BIT)
    {
        uint8_t index = (source >> 16) & 0xFF;
        uint8_t mask = (source >> 8) & 0xFF;
        bool expected = source & 1;
        return index < iface->length && ((iface->report[index] & mask) != 0) == expected;
    }
    if (type == SOURCE_GENERIC_AXIS)
    {
        uint8_t index = (source >> 16) & 0xFF;
        uint8_t neutral = (source >> 8) & 0xFF;
        uint8_t target = source & 0xFF;
        if (index >= iface->length)
            return false;
        int target_delta = (int)target - (int)neutral;
        int value_delta = (int)iface->report[index] - (int)neutral;
        int threshold = RG_MAX(USB_HID_AXIS_DEADZONE, abs(target_delta) / 2);
        return target_delta < 0 ? value_delta < -threshold : value_delta > threshold;
    }
    return false;
}

uint32_t rg_usb_hid_get_gamepad_state(int instance)
{
    if (!hid_enabled || instance < 0 || instance >= RG_USB_HID_MAX_GAMEPADS)
        return 0;
    uint32_t state = 0;
    int64_t now = rg_system_timer();
    portENTER_CRITICAL(&hid_lock);
    for (int i = 0; i < RG_KEY_COUNT; ++i)
        if (source_active(instance, mappings[RG_USB_HID_GAMEPAD][i], now))
            state |= 1U << i;
    portEXIT_CRITICAL(&hid_lock);
    return state;
}

uint32_t rg_usb_hid_get_keyboard_state(void)
{
    if (!hid_enabled)
        return 0;
    uint32_t state = 0;
    int64_t now = rg_system_timer();
    portENTER_CRITICAL(&hid_lock);
    for (int i = 0; i < RG_KEY_COUNT; ++i)
        if (source_active(-1, mappings[RG_USB_HID_KEYBOARD][i], now))
            state |= 1U << i;
    portEXIT_CRITICAL(&hid_lock);
    return state;
}

uint32_t rg_usb_hid_get_mouse_state(void)
{
    if (!hid_enabled)
        return 0;
    uint32_t state = 0;
    int64_t now = rg_system_timer();
    portENTER_CRITICAL(&hid_lock);
    for (int i = 0; i < RG_KEY_COUNT; ++i)
        if (source_active(-1, mappings[RG_USB_HID_MOUSE][i], now))
            state |= 1U << i;
    portEXIT_CRITICAL(&hid_lock);
    return state;
}

bool rg_usb_hid_keyboard(uint32_t keys[8])
{
    portENTER_CRITICAL(&hid_lock);
    bool active = hid_enabled && (connected_mask & HID_KEYS);
    if (active) memcpy(keys, keyboard_keys, sizeof(keyboard_keys));
    else memset(keys, 0, sizeof(keyboard_keys));
    portEXIT_CRITICAL(&hid_lock);
    return active;
}

bool rg_usb_hid_mouse(rg_mouse_t *out)
{
    portENTER_CRITICAL(&hid_lock);
    bool active = hid_enabled && (connected_mask & HID_POINTER);
    *out = active ? mouse : (rg_mouse_t){0};
    mouse = (rg_mouse_t){.buttons = mouse.buttons};
    portEXIT_CRITICAL(&hid_lock);
    return active;
}

bool rg_usb_hid_get_enabled(void)
{
    return hid_enabled;
}

void rg_usb_hid_set_enabled(bool enabled)
{
    portENTER_CRITICAL(&hid_lock);
    hid_enabled = enabled;
    mouse = (rg_mouse_t){.buttons = mouse.buttons};
    memset(mouse_motion_until, 0, sizeof(mouse_motion_until));
    portEXIT_CRITICAL(&hid_lock);
    rg_settings_set_boolean(NS_GLOBAL, USB_HID_SETTING_ENABLE, enabled);
    rg_settings_commit();
}

uint32_t rg_usb_hid_get_connected(void)
{
    return connected_mask;
}

bool rg_usb_hid_get_gamepad_connected(int instance)
{
    if (instance < 0 || instance >= RG_USB_HID_MAX_GAMEPADS)
        return false;
    return gamepads[instance] != NULL;
}

uint32_t rg_usb_hid_get_mapping(rg_usb_hid_device_t device, int key_index)
{
    if (device < 0 || device >= RG_USB_HID_DEVICE_COUNT || key_index < 0 || key_index >= RG_KEY_COUNT)
        return 0;
    return mappings[device][key_index];
}

void rg_usb_hid_set_mapping(rg_usb_hid_device_t device, int key_index, uint32_t source)
{
    if (device < 0 || device >= RG_USB_HID_DEVICE_COUNT || key_index < 0 || key_index >= RG_KEY_COUNT)
        return;
    portENTER_CRITICAL(&hid_lock);
    mappings[device][key_index] = source;
    portEXIT_CRITICAL(&hid_lock);
    char key[16];
    mapping_key(key, sizeof(key), device, key_index);
    rg_settings_set_number(NS_GLOBAL, key, source);
    rg_settings_commit();
}

void rg_usb_hid_reset_mappings(rg_usb_hid_device_t device)
{
    if (device < 0 || device >= RG_USB_HID_DEVICE_COUNT)
        return;
    char key[16];
    for (int i = 0; i < RG_KEY_COUNT; ++i)
    {
        uint32_t source = default_mapping(device, i);
        portENTER_CRITICAL(&hid_lock);
        mappings[device][i] = source;
        portEXIT_CRITICAL(&hid_lock);
        mapping_key(key, sizeof(key), device, i);
        rg_settings_set_number(NS_GLOBAL, key, source);
    }
    rg_settings_commit();
}

bool rg_usb_hid_capture_source(rg_usb_hid_device_t device, uint32_t *source, int timeout_ms)
{
    if (device < 0 || device >= RG_USB_HID_DEVICE_COUNT || !source)
        return false;
    portENTER_CRITICAL(&hid_lock);
    capture_result = 0;
    capture_device = device;
    portEXIT_CRITICAL(&hid_lock);

    int64_t deadline = rg_system_timer() + (int64_t)timeout_ms * 1000;
    while (!capture_result && rg_system_timer() < deadline)
        rg_task_delay(10);

    portENTER_CRITICAL(&hid_lock);
    *source = capture_result;
    capture_device = -1;
    capture_result = 0;
    portEXIT_CRITICAL(&hid_lock);
    return *source != 0;
}

void rg_usb_hid_source_name(rg_usb_hid_device_t device, uint32_t source, char *out, size_t out_size)
{
    (void)device;
    if (!source)
    {
        snprintf(out, out_size, "None");
        return;
    }
    uint8_t type = SOURCE_TYPE(source);
    if (type == SOURCE_KEYBOARD)
    {
        uint8_t usage = source & 0xFF;
        const char *name = NULL;
        switch (usage)
        {
        case HID_KEY_UP: name = "Up arrow"; break;
        case HID_KEY_RIGHT: name = "Right arrow"; break;
        case HID_KEY_DOWN: name = "Down arrow"; break;
        case HID_KEY_LEFT: name = "Left arrow"; break;
        case HID_KEY_ENTER: name = "Enter"; break;
        case HID_KEY_ESC: name = "Escape"; break;
        case HID_KEY_TAB: name = "Tab"; break;
        case HID_KEY_SPACE: name = "Space"; break;
        case HID_KEY_F1: name = "F1"; break;
        case 0x2a: name = "Backspace"; break;
        case 0xe0: name = "Left Ctrl"; break;
        case 0xe1: name = "Left Shift"; break;
        case 0xe2: name = "Left Alt"; break;
        case 0xe3: name = "Left GUI"; break;
        case 0xe4: name = "Right Ctrl"; break;
        case 0xe5: name = "Right Shift"; break;
        case 0xe6: name = "Right Alt"; break;
        case 0xe7: name = "Right GUI"; break;
        default: break;
        }
        if (name) snprintf(out, out_size, "%s", name);
        else if (usage >= HID_KEY_A && usage <= HID_KEY_Z) snprintf(out, out_size, "%c", 'A' + usage - HID_KEY_A);
        else if (usage >= 0x1e && usage <= 0x27) snprintf(out, out_size, "%d", (usage - 0x1d) % 10);
        else if (usage >= 0x3a && usage <= 0x45) snprintf(out, out_size, "F%d", usage - 0x39);
        else snprintf(out, out_size, "Key 0x%02X", usage);
    }
    else if (type == SOURCE_MOUSE_BUTTON)
        snprintf(out, out_size, "Mouse button %u", (unsigned)(source & 31) + 1);
    else if (type == SOURCE_MOUSE_MOTION)
    {
        static const char *names[] = {"Mouse left", "Mouse right", "Mouse up", "Mouse down"};
        snprintf(out, out_size, "%s", names[source & 3]);
    }
    else if (type == SOURCE_PAD || type == SOURCE_PAD_DEFAULT)
    {
        unsigned index = source & 63;
        static const char *directions[] = {"Up", "Right", "Down", "Left"};
        if (type == SOURCE_PAD_DEFAULT && (index == 8 || index == 9))
            snprintf(out, out_size, "Button %u / %u", index + 1, index - 1);
        else if (type == SOURCE_PAD_DEFAULT && (index == 4 || index == 5))
            snprintf(out, out_size, "Button %u / %u", index + 1, index + 3);
        else if (index < 32) snprintf(out, out_size, "Button %u", index + 1);
        else if (index < 36) snprintf(out, out_size, "D-pad %s%s", directions[index - 32],
                                       type == SOURCE_PAD_DEFAULT ? " / stick" : "");
        else if (index < 48)
            snprintf(out, out_size, "Axis %s %c", (const char *[]){"X", "Y", "Z", "Rx", "Ry", "Rz"}[(index - 36) / 2],
                     index & 1 ? '+' : '-');
        else snprintf(out, out_size, "Unknown");
    }
    else if (type == SOURCE_WHEEL)
    {
        static const char *names[] = {"Wheel down", "Wheel up", "Wheel left", "Wheel right"};
        snprintf(out, out_size, "%s", names[source & 3]);
    }
    else if (type == SOURCE_GENERIC_BIT)
        snprintf(out, out_size, "Byte %u bit %02X=%u", (unsigned)((source >> 16) & 0xFF),
                 (unsigned)((source >> 8) & 0xFF), (unsigned)(source & 1));
    else if (type == SOURCE_GENERIC_AXIS)
    {
        uint8_t neutral = (source >> 8) & 0xFF;
        uint8_t target = source & 0xFF;
        snprintf(out, out_size, "Axis %u %s", (unsigned)((source >> 16) & 0xFF),
                 (int)target - (int)neutral < 0 ? "negative" : "positive");
    }
    else
        snprintf(out, out_size, "Unknown");
}

#else

bool rg_usb_hid_init(void) { return false; }
void rg_usb_hid_deinit(void) {}
void rg_usb_hid_load_settings(void) {}
uint32_t rg_usb_hid_get_gamepad_state(int instance) { (void)instance; return 0; }
uint32_t rg_usb_hid_get_keyboard_state(void) { return 0; }
uint32_t rg_usb_hid_get_mouse_state(void) { return 0; }
bool rg_usb_hid_keyboard(uint32_t keys[8]) { for (int i = 0; i < 8; ++i) keys[i] = 0; return false; }
bool rg_usb_hid_mouse(rg_mouse_t *out) { *out = (rg_mouse_t){0}; return false; }
bool rg_usb_hid_get_enabled(void) { return false; }
void rg_usb_hid_set_enabled(bool enabled) { (void)enabled; }
uint32_t rg_usb_hid_get_connected(void) { return 0; }
bool rg_usb_hid_get_gamepad_connected(int instance) { (void)instance; return false; }
uint32_t rg_usb_hid_get_mapping(rg_usb_hid_device_t device, int key_index) { (void)device; (void)key_index; return 0; }
void rg_usb_hid_set_mapping(rg_usb_hid_device_t device, int key_index, uint32_t source) { (void)device; (void)key_index; (void)source; }
void rg_usb_hid_reset_mappings(rg_usb_hid_device_t device) { (void)device; }
bool rg_usb_hid_capture_source(rg_usb_hid_device_t device, uint32_t *source, int timeout_ms) { (void)device; (void)source; (void)timeout_ms; return false; }
void rg_usb_hid_source_name(rg_usb_hid_device_t device, uint32_t source, char *out, size_t out_size) { (void)device; (void)source; if (out_size) *out = 0; }

#endif
