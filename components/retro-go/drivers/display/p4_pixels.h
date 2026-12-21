#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

void p4_swap_pixels(uint16_t *dest, const uint16_t *source, size_t pixels);

static inline bool p4_pixels_match(const void *first, const void *second, size_t bytes)
{
    const uint8_t *a = first, *b = second;
    if (((uintptr_t)a ^ (uintptr_t)b) & 3)
        return memcmp(a, b, bytes) == 0;
    while (bytes && ((uintptr_t)a & 3))
    {
        if (*a++ != *b++)
            return false;
        --bytes;
    }
    a = __builtin_assume_aligned(a, 4);
    b = __builtin_assume_aligned(b, 4);
    // IDF's RV32 memcmp is byte-at-a-time. Stop at the first dirty word.
    while (bytes >= 4)
    {
        uint32_t left, right;
        memcpy(&left, a, sizeof(left));
        memcpy(&right, b, sizeof(right));
        if (left != right)
            return false;
        a += 4;
        b += 4;
        bytes -= 4;
    }
    return bytes == 0 || memcmp(a, b, bytes) == 0;
}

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

static inline void p4_scale_rgb565_be(uint16_t *dest, const uint16_t *source,
                                     const int16_t *columns, size_t pixels)
{
    // Match the software scaler's column map and pack two panel pixels into
    // each aligned store. A stripe can start on an odd halfword.
    if (pixels && ((uintptr_t)dest & 2))
    {
        *dest++ = (uint16_t)p4_swap_pixel_pair(source[*columns++]);
        --pixels;
    }
    dest = __builtin_assume_aligned(dest, 4);
    for (; pixels >= 2; pixels -= 2, columns += 2, dest += 2)
    {
        const uint32_t first = source[columns[0]], second = source[columns[1]];
        const uint32_t pair = p4_swap_pixel_pair(first | (second << 16));
        memcpy(dest, &pair, sizeof(pair));
    }
    if (pixels)
        *dest = (uint16_t)p4_swap_pixel_pair(source[*columns]);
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
    else
    {
        // Odd-width dirty spans can start at a halfword on the PPA output
        // even though the SPI buffer is word-aligned.
        if (pixels && ((uintptr_t)dest & 2))
        {
            *dest++ = (uint16_t)p4_swap_pixel_pair(*source++);
            --pixels;
        }
        dest = __builtin_assume_aligned(dest, 4);
        for (; pixels >= 2; pixels -= 2, source += 2, dest += 2)
        {
            const uint32_t first = source[0], second = source[1];
            const uint32_t pair = p4_swap_pixel_pair(first | (second << 16));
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
