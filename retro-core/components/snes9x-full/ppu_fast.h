#pragma once

#include <stdint.h>
#include <type_traits>

namespace RetroGoSnes
{
// Expand two planes of four pixels per lookup. The high and low nibble of
// the index each represent one plane, with the leftmost pixel first.
struct PlanePairs
{
    uint32_t values[256] = {};

    constexpr PlanePairs()
    {
        for (unsigned pair = 0; pair < 256; ++pair)
            for (unsigned x = 0; x < 4; ++x)
                values[pair] |= (((pair >> (3 - x)) & 1) | ((pair >> (6 - x)) & 2)) << (8 * x);
    }
};

inline constexpr PlanePairs plane_pairs;

template<unsigned Planes>
inline bool convert_tile(const uint8_t *source, uint32_t *pixels)
{
    static_assert(Planes == 2 || Planes == 4);
    uint32_t nonzero = 0;
    for (unsigned line = 0; line < 8; ++line, source += 2)
    {
        uint32_t left = 0;
        uint32_t right = 0;
        for (unsigned plane = 0; plane < Planes; plane += 2)
        {
            const unsigned low = source[plane * 8];
            const unsigned high = source[plane * 8 + 1];
            left |= plane_pairs.values[(low >> 4) | (high & 0xf0)] << plane;
            right |= plane_pairs.values[(low & 0xf) | ((high & 0xf) << 4)] << plane;
        }
        *pixels++ = left;
        *pixels++ = right;
        nonzero |= left | right;
    }
    return nonzero != 0;
}

// Depth zero is the only value below the backdrop's priority. Only the
// normal-width renderer without color math can use this packed scan.
inline void draw_backdrop(uint16_t *pixels, uint8_t *depth, unsigned count, uint16_t color)
{
    for (; count && (reinterpret_cast<uintptr_t>(depth) & 3); --count, ++depth, ++pixels)
    {
        if (*depth == 0)
        {
            *pixels = color;
            *depth = 1;
        }
    }
    while (count >= 4)
    {
        uint32_t layers;
        __builtin_memcpy(&layers, __builtin_assume_aligned(depth, 4), sizeof(layers));
        if (!layers)
        {
            pixels[0] = pixels[1] = pixels[2] = pixels[3] = color;
            const uint32_t filled = 0x01010101;
            __builtin_memcpy(__builtin_assume_aligned(depth, 4), &filled, sizeof(filled));
        }
        else if ((layers - 0x01010101U) & ~layers & 0x80808080U)
        {
            for (unsigned i = 0; i < 4; ++i)
                if (!depth[i])
                {
                    pixels[i] = color;
                    depth[i] = 1;
                }
        }
        count -= 4;
        depth += 4;
        pixels += 4;
    }
    for (unsigned i = 0; i < count; ++i)
        if (!depth[i])
        {
            pixels[i] = color;
            depth[i] = 1;
        }
}
}
