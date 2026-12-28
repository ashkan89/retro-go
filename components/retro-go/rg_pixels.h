#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// RGB565 palettes already have the required byte order. Pack two writes on
// little-endian hosts and preserve an odd leading pixel or trailing pixel.
static inline void rg_expand_rgb565(uint16_t *dest, const uint8_t *src, size_t count,
                                    const uint16_t *palette)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (count && ((uintptr_t)dest & 2))
    {
        *dest++ = palette[*src++];
        --count;
    }
    dest = (uint16_t *)__builtin_assume_aligned(dest, 4);
    for (; count >= 2; count -= 2, dest += 2, src += 2)
    {
        uint32_t pair = palette[src[0]] | ((uint32_t)palette[src[1]] << 16);
        memcpy(dest, &pair, sizeof(pair));
    }
#endif
    while (count--)
        *dest++ = palette[*src++];
}
