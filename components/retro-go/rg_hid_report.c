#include "rg_hid_report.h"
#include <string.h>

typedef struct {
    uint32_t page, size, count;
    int32_t min, max;
    uint8_t report;
} globals_t;

static int32_t signed_value(uint32_t value, unsigned bits)
{
    if (bits && bits < 32 && (value & (1u << (bits - 1))))
        value |= UINT32_MAX << bits;
    return (int32_t)value;
}

static uint8_t application(uint32_t page, uint32_t usage)
{
    if (page != 1)
        return 0;
    if (usage == 2 || usage == 1)
        return HID_POINTER;
    if (usage == 4 || usage == 5 || usage == 8)
        return HID_PAD;
    return usage == 6 ? HID_KEYS : 0;
}

static bool add_field(rg_hid_layout_t *layout, globals_t g, uint8_t kind, uint16_t offset,
                      uint32_t usage, unsigned count, bool array)
{
    if (!kind || usage > UINT16_MAX || !g.size || g.size > 32)
        return true;
    if (g.page != 1 && g.page != 7 && g.page != 9 && g.page != 12)
        return true;
    if ((kind == HID_KEYS && g.page != 7) || (kind == HID_PAD && g.page != 1 && g.page != 9))
        return true;
    if (layout->field_count == RG_HID_MAX_FIELDS)
        return false;
    layout->fields[layout->field_count++] = (rg_hid_field_t){
        .min = g.min, .max = g.max, .offset = offset, .count = count, .report = g.report,
        .kind = kind, .page = g.page, .usage = usage, .size = g.size, .array = array,
    };
    layout->kinds |= kind;
    return true;
}

bool rg_usb_hid_parse(rg_hid_layout_t *layout, const uint8_t *descriptor, size_t length)
{
    memset(layout, 0, sizeof(*layout));
    if (!descriptor)
        return false;
    globals_t g = {0}, stack[4];
    unsigned depth = 0, saved = 0, usage_count = 0;
    uint32_t usages[32], first = 0;
    uint8_t kind = 0;
    layout->report_count = 1;
    for (size_t pos = 0; pos < length;)
    {
        uint8_t tag = descriptor[pos++];
        if (tag == 0xfe)
        {
            if (length - pos < 2 || descriptor[pos] > length - pos - 2)
                return false;
            pos += descriptor[pos] + 2;
            continue;
        }
        unsigned bytes = (tag & 3) == 3 ? 4 : tag & 3;
        if (bytes > length - pos)
            return false;
        uint32_t value = 0;
        for (unsigned i = 0; i < bytes; ++i)
            value |= (uint32_t)descriptor[pos++] << (8 * i);
        switch (tag & 0xfc)
        {
        case 0x04: g.page = value; break;
        case 0x14: g.min = signed_value(value, bytes * 8); break;
        case 0x24: g.max = g.min < 0 ? signed_value(value, bytes * 8) : (int32_t)value; break;
        case 0x74: g.size = value; break;
        case 0x94: g.count = value; break;
        case 0x84:
            if (!value || value > 255)
                return false;
            layout->numbered = true;
            for (g.report = 0; g.report < layout->report_count; ++g.report)
                if (layout->reports[g.report].id == value)
                    break;
            if (g.report == layout->report_count)
            {
                if (g.report == RG_HID_MAX_REPORTS)
                    return false;
                layout->reports[g.report].id = value;
                ++layout->report_count;
            }
            break;
        case 0xa4:
            if (saved == 4) return false;
            stack[saved++] = g;
            break;
        case 0xb4:
            if (!saved) return false;
            g = stack[--saved];
            break;
        case 0x08:
            if (usage_count < 32) usages[usage_count++] = value;
            break;
        case 0x18: first = value; break;
        case 0xa0:
            if (!depth) kind = application(g.page, usage_count ? usages[0] : first);
            ++depth;
            break;
        case 0xc0:
            if (!depth) return false;
            if (!--depth) kind = 0;
            break;
        case 0x80:
        {
            uint16_t *bits = &layout->reports[g.report].bits;
            if (g.size > 512 || g.count > 512 || *bits + g.size * g.count > 512)
                return false;
            unsigned offset = *bits;
            *bits += g.size * g.count;
            if ((value & 1) || !kind || !g.count)
                break;
            const bool array = !(value & 2);
            if (array || !usage_count)
            {
                if (!add_field(layout, g, kind, offset, first, g.count, array))
                    return false;
            }
            else
            {
                for (unsigned i = 0; i < g.count && i < usage_count; ++i)
                    if (!add_field(layout, g, kind, offset + i * g.size, usages[i], 1, false))
                        return false;
            }
            break;
        }
        }
        if (!(tag & 0x0c))
            usage_count = first = 0;
    }
    return layout->kinds && !depth;
}

static uint32_t extract(const uint8_t *data, unsigned offset, unsigned size)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < size; ++i)
        value |= ((uint32_t)(data[(offset + i) / 8] >> ((offset + i) % 8)) & 1) << i;
    return value;
}

static void decode_field(rg_hid_state_t *out, const rg_hid_field_t *f, unsigned usage, int32_t value)
{
    if (f->kind == HID_KEYS && f->page == 7)
    {
        if (f->array) usage = (unsigned)value;
        if (value && usage >= 4 && usage < 256)
            out->keys[usage / 32] |= 1u << (usage % 32);
    }
    else if (f->page == 9 && usage >= 1 && usage <= 32 && value)
    {
        if (f->kind == HID_POINTER) out->mouse_buttons |= 1u << (usage - 1);
        if (f->kind == HID_PAD) out->pad_buttons |= 1u << (usage - 1);
    }
    else if (f->kind == HID_POINTER)
    {
        if (f->page == 1 && usage == 0x30) out->dx = value;
        if (f->page == 1 && usage == 0x31) out->dy = value;
        if (f->page == 1 && usage == 0x38) out->wheel = value;
        if (f->page == 12 && usage == 0x238) out->pan = value;
    }
    else if (f->kind == HID_PAD && f->page == 1)
    {
        if (usage == 0x39)
        {
            int64_t hat = (int64_t)value - f->min;
            if (hat >= 0 && hat < 8 && value <= f->max)
                out->hat = (uint8_t)hat + 1;
        }
        else if (usage >= 0x90 && usage <= 0x93 && value)
        {
            static const uint8_t directions[] = {1, 4, 2, 8};
            out->directions |= directions[usage - 0x90];
        }
        else if (usage >= 0x30 && usage <= 0x35 && f->max > f->min)
        {
            int64_t range = (int64_t)f->max - f->min;
            int64_t scaled = ((int64_t)value - f->min) * 65535 / range - 32768;
            out->axes[usage - 0x30] = scaled < -32768 ? -32768 : scaled > 32767 ? 32767 : scaled;
        }
    }
}

bool rg_usb_hid_decode(const rg_hid_layout_t *layout, const uint8_t *data, size_t length, rg_hid_state_t *out)
{
    if (!data || !length || length > RG_HID_REPORT_BYTES) return false;
    uint8_t id = 0;
    if (layout->numbered)
    {
        id = *data++;
        --length;
    }
    unsigned report = 0;
    while (report < layout->report_count && layout->reports[report].id != id)
        ++report;
    if (report == layout->report_count || length * 8 < layout->reports[report].bits)
        return false;
    memset(out, 0, sizeof(*out));
    for (unsigned i = 0; i < layout->field_count; ++i)
    {
        const rg_hid_field_t *f = &layout->fields[i];
        if (f->report != report) continue;
        out->kinds |= f->kind;
        if (f->page == 9) out->has_buttons = true;
        for (unsigned j = 0; j < f->count; ++j)
        {
            uint32_t raw = extract(data, f->offset + j * f->size, f->size);
            int32_t value = f->min < 0 ? signed_value(raw, f->size) : (int32_t)raw;
            decode_field(out, f, f->usage + j, value);
        }
    }
    return out->kinds != 0;
}

uint64_t rg_usb_hid_pad_sources(const rg_hid_state_t *state)
{
    static const uint8_t hats[] = {0, 1, 3, 2, 6, 4, 12, 8, 9};
    uint64_t sources = state->pad_buttons;
    sources |= (uint64_t)(hats[state->hat] | state->directions) << 32;
    for (unsigned i = 0; i < 6; ++i)
    {
        if (state->axes[i] < -16384) sources |= UINT64_C(1) << (36 + i * 2);
        if (state->axes[i] > 16384) sources |= UINT64_C(1) << (37 + i * 2);
    }
    return sources;
}
