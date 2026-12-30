#include "rg_gamepad.h"
#include "rg_input.h"
#include <string.h>

uint32_t rg_bt_id(const uint8_t addr[6])
{
    uint32_t hash = 2166136261u;
    for (int i = 0; i < 6; i++)
        hash = (hash ^ addr[i]) * 16777619u;
    return hash ? hash : 1;
}

void rg_bt_defaults(rg_gamepad_profile_t *p)
{
    *p = (rg_gamepad_profile_t){
        .keys = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,12,13,14,15},
        .deadzone = 15, .sensitivity = 100, .threshold = 50, .dpad = 1,
    };
}

uint32_t rg_bt_map(const rg_gamepad_profile_t *p, const rg_gamepad_state_t *s)
{
    uint32_t buttons = s->buttons;
    for (int i = 0; i < 2; i++)
        if (s->trigger[i] > p->threshold * 65535 / 100)
            buttons |= 1u << (BT_L2 + i);

    if (p->dpad)
    {
        int base = p->dpad == 2 ? 2 : 0;
        for (int i = base; i < base + 2; i++)
        {
            int axis = s->axis[i] - p->center[i];
            if (p->invert & (1 << i))
                axis = -axis;
            int threshold = 32767 * p->deadzone / 100;
            if (axis > threshold && axis * p->sensitivity > 1638350)
                buttons |= 1u << (i & 1 ? BT_DOWN : BT_RIGHT);
            if (axis < -threshold && axis * p->sensitivity < -1638350)
                buttons |= 1u << (i & 1 ? BT_UP : BT_LEFT);
        }
    }
    uint32_t keys = 0;
    for (int i = 0; i < BT_BUTTONS; i++)
        if ((buttons & (1u << i)) && p->keys[i] < RG_KEY_COUNT)
            keys |= 1u << p->keys[i];
    return keys;
}
