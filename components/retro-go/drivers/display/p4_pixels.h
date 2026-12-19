#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

void p4_swap_pixels(uint16_t *dest, const uint16_t *source, size_t pixels);

static inline void p4_copy_rgb565_be(uint16_t *dest, const uint16_t *source, size_t pixels)
{
#if CONFIG_ESP32P4_REV_MIN_FULL >= 300
    // P4 v3 changed PIE shift behavior. Swap two pixels at a time with
    // ordinary bit operations when both buffers are word aligned.
    if ((((uintptr_t)source | (uintptr_t)dest) & 3) == 0)
    {
        source = __builtin_assume_aligned(source, 4);
        dest = __builtin_assume_aligned(dest, 4);
        for (; pixels >= 2; pixels -= 2, source += 2, dest += 2)
        {
            uint32_t pair;
            memcpy(&pair, source, sizeof(pair));
            pair = ((pair & 0x00ff00ffU) << 8) | ((pair >> 8) & 0x00ff00ffU);
            memcpy(dest, &pair, sizeof(pair));
        }
    }
#else
    // The assembly explicitly enables misaligned vector accesses. Without
    // this, PIE silently rounds addresses down and corrupts odd-width rows.
    if (pixels >= 8)
    {
        size_t count = pixels & ~(size_t)7;
        p4_swap_pixels(dest, source, count);
        source += count;
        dest += count;
        pixels -= count;
    }
#endif
    while (pixels--)
    {
        uint16_t pixel;
        memcpy(&pixel, source++, sizeof(pixel));
        *dest++ = __builtin_bswap16(pixel);
    }
}
