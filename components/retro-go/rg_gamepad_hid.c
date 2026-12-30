#include "rg_gamepad_hid.h"
#include <string.h>

enum { AXIS = BT_BUTTONS, TRIGGER = AXIS + 4, HAT = TRIGGER + 2, IGNORE };
typedef struct {
    uint16_t page;
    uint8_t size, count, id;
    int32_t min, max;
} global_t;

static int kind(uint16_t page, uint16_t usage, bool xbox)
{
    static const uint8_t generic[] = {BT_SOUTH, BT_EAST, BT_WEST, BT_NORTH, BT_L1, BT_R1,
        BT_L2, BT_R2, BT_SELECT, BT_START, BT_L3, BT_R3, BT_HOME, BT_CAPTURE};
    static const uint8_t microsoft[] = {BT_SOUTH, BT_EAST, IGNORE, BT_WEST, BT_NORTH, IGNORE,
        BT_L1, BT_R1, IGNORE, IGNORE, BT_SELECT, BT_START, BT_HOME, BT_L3, BT_R3};
    if (page == 9 && usage)
    {
        if (xbox && usage <= sizeof(microsoft))
            return microsoft[usage-1];
        if (!xbox && usage <= sizeof(generic))
            return generic[usage-1];
    }
    if (page == 2 && (usage == 0xc4 || usage == 0xc5))
        return TRIGGER + (usage == 0xc4);
    if (page == 12 && usage == 0x224)
        return BT_SELECT;
    if (page == 12 && usage == 0xb2)
        return BT_CAPTURE;
    if (page != 1)
        return IGNORE;
    switch (usage)
    {
    case 0x30: return AXIS;
    case 0x31: return AXIS+1;
    case 0x32: return AXIS+2;
    case 0x33: return AXIS+(xbox ? 3 : 2);
    case 0x34: return AXIS+3;
    case 0x35: return AXIS+3;
    case 0x39: return HAT;
    case 0x85: return BT_HOME;
    case 0x90: return BT_UP;
    case 0x91: return BT_DOWN;
    case 0x92: return BT_RIGHT;
    case 0x93: return BT_LEFT;
    default: return IGNORE;
    }
}

bool rg_hid_parse(rg_hid_map_t *map, const uint8_t *bytes, size_t size, bool xbox)
{
    global_t g = {0}, stack[4];
    uint16_t offset[256] = {0}, usages[32], first = 0;
    unsigned depth = 0, count = 0, saved = 0;
    bool gamepad = false;
    *map = (rg_hid_map_t){.xbox = xbox};
    while (size)
    {
        uint8_t tag = *bytes++;
        size--;
        unsigned n = tag & 3;
        if (n == 3) n = 4;
        if (tag == 0xfe || n > size)
            return false;
        uint32_t value = 0;
        for (unsigned i = 0; i < n; i++)
            value |= (uint32_t)*bytes++ << (i*8);
        size -= n;
        int32_t signed_value = n ? (int32_t)(value << (32-8*n)) >> (32-8*n) : 0;
        switch (tag & 0xfc)
        {
        case 0x04: g.page = value; break;
        case 0x14: g.min = signed_value; break;
        case 0x24: g.max = g.min < 0 ? signed_value : (int32_t)value; break;
        case 0x74: if (value > 32) return false; g.size = value; break;
        case 0x84: if (!value || value > 255) return false; g.id = value; break;
        case 0x94: if (value > 255) return false; g.count = value; break;
        case 0xa4: if (saved == 4) return false; stack[saved++] = g; break;
        case 0xb4: if (!saved) return false; g = stack[--saved]; break;
        case 0x08: if (count < 32) usages[count++] = value; break;
        case 0x18: first = value; break;
        case 0xa0:
            if (!depth)
                gamepad = g.page == 1 && count && (usages[0] == 4 || usages[0] == 5);
            depth++;
            break;
        case 0xc0: if (!depth) return false; depth--; break;
        case 0x90:
            if (gamepad && xbox && g.id == 3)
                map->rumble = true;
            break;
        case 0x80:
            if (!g.size || !g.count || offset[g.id] + g.size*g.count > 4096)
                return false;
            for (unsigned i = 0; i < g.count; i++)
            {
                int usage = count ? (i < count ? usages[i] : 0) : first + i;
                int k = kind(g.page, usage, xbox);
                if (gamepad && depth && (value & 3) == 2 && k != IGNORE)
                {
                    if (map->count == 40 || g.max < g.min)
                        return false;
                    map->fields[map->count++] = (rg_hid_field_t){
                        offset[g.id], g.id, g.size, k, g.min, g.max};
                }
                offset[g.id] += g.size;
            }
            break;
        }
        if (!(tag & 0x0c))
        {
            count = 0;
            first = 0;
        }
    }
    return !depth && !saved && map->count;
}

bool rg_hid_decode(const rg_hid_map_t *map, uint8_t id, const uint8_t *bytes, size_t size,
                   rg_gamepad_state_t *state)
{
    static const uint8_t hats[] = {1,3,2,6,4,12,8,9};
    rg_gamepad_state_t result = *state;
    bool found = false;
    for (unsigned i = 0; i < map->count; i++)
    {
        const rg_hid_field_t *f = &map->fields[i];
        if (f->id != id)
            continue;
        found = true;
        if (f->offset + f->bits > size*8)
            return false;
        uint32_t raw = 0;
        for (unsigned bit = 0; bit < f->bits; bit++)
        {
            unsigned pos = f->offset + bit;
            raw |= (uint32_t)((bytes[pos/8] >> (pos%8)) & 1) << bit;
        }
        int32_t value = f->min < 0 ? (int32_t)(raw << (32-f->bits)) >> (32-f->bits) : (int32_t)raw;
        if (f->kind < BT_BUTTONS)
        {
            uint32_t mask = 1u << f->kind;
            result.buttons = (result.buttons & ~mask) | (value ? mask : 0);
        }
        else if (f->kind == HAT)
        {
            uint32_t hat = (uint32_t)value - f->min;
            result.buttons = (result.buttons & ~15u) | (hat < 8 ? hats[hat] : 0);
        }
        else if (f->max > f->min)
        {
            int64_t scaled = value < f->min ? 0 : value > f->max ? 65535 :
                ((int64_t)value - f->min) * 65535 / ((int64_t)f->max - f->min);
            if (f->kind < TRIGGER)
                result.axis[f->kind - AXIS] = scaled - 32768;
            else
                result.trigger[f->kind - TRIGGER] = scaled;
        }
    }
    if (found)
        *state = result;
    return found;
}

bool rg_hid_xbox_output(uint8_t data[8], const rg_bt_command_t *cmd)
{
    if (cmd->op != BT_RUMBLE)
        return false;
    data[0] = 0x0f;
    data[1] = data[2] = 0;
    data[3] = cmd->strong * 100 / 255;
    data[4] = cmd->weak * 100 / 255;
    data[5] = cmd->duration > 2550 ? 255 : (cmd->duration + 9) / 10;
    data[6] = data[7] = 0;
    return true;
}


