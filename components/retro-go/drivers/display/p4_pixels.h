#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

void p4_swap_pixels(uint16_t *dest, const uint16_t *source, size_t pixels);

#if CONFIG_ESP32P4_REV_MIN_FULL >= 300
static inline uint32_t p4_swap_pixel_pair(uint32_t pair)
{
#if defined(__riscv)
    // Reverse the four bytes, then restore the order of the two RGB565 pixels.
    // Scope Zbb to this routine because IDF 5.5 uses a common compiler ISA.
    __asm__(".option push\n\t.option arch, +zbb\n\trev8 %0, %0\n\trori %0, %0, 16\n\t.option pop"
            : "+r"(pair));
    return pair;
#else
    return ((pair & 0x00ff00ffU) << 8) | ((pair >> 8) & 0x00ff00ffU);
#endif
}
#endif

static inline void p4_copy_rgb565_be(uint16_t *dest, const uint16_t *source, size_t pixels)
{
#if CONFIG_ESP32P4_REV_MIN_FULL >= 300
    // A cropped span can start at the second halfword in both buffers.
    if (pixels && ((uintptr_t)source & 3) == 2 && ((uintptr_t)dest & 3) == 2)
    {
        *dest++ = (uint16_t)p4_swap_pixel_pair(*source++);
        --pixels;
    }
    if ((((uintptr_t)source | (uintptr_t)dest) & 3) == 0)
    {
        source = __builtin_assume_aligned(source, 4);
        dest = __builtin_assume_aligned(dest, 4);
#pragma GCC unroll 4
        for (; pixels >= 2; pixels -= 2, source += 2, dest += 2)
        {
            uint32_t pair;
            memcpy(&pair, source, sizeof(pair));
            pair = p4_swap_pixel_pair(pair);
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
#if CONFIG_ESP32P4_REV_MIN_FULL >= 300
        *dest++ = (uint16_t)p4_swap_pixel_pair(pixel);
#else
        *dest++ = __builtin_bswap16(pixel);
#endif
    }
}
