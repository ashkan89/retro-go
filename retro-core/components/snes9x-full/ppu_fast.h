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

// Compare four palette indices and priorities at once on aligned normal-width
// spans. The SNES renderer's priorities fit in seven bits.
template<bool FlipX = false>
inline void draw_tile_row(uint16_t *pixels, uint8_t *depth, const uint8_t *indices,
                          const uint16_t *palette, uint32_t priority, uint32_t written_depth)
{
    constexpr uint32_t lane_high = 0x80808080;
#pragma GCC unroll 2
    for (unsigned x = 0; x < 8; x += 4)
    {
        uint32_t packed;
        const unsigned source_x = FlipX ? 4 - x : x;
        __builtin_memcpy(&packed, __builtin_assume_aligned(indices + source_x, 4), sizeof(packed));
        if (!packed)
            continue;

        if constexpr (FlipX)
        {
            // Extract the four lanes in reverse order. A 32-bit byte swap
            // can become a helper call on the P4's RV32 instruction set.
            const unsigned max_depth = priority & 127;
#pragma GCC unroll 4
            for (unsigned i = 0; i < 4; ++i)
            {
                const unsigned index = uint8_t(packed >> ((3 - i) * 8));
                if (index && depth[x + i] <= max_depth)
                {
                    pixels[x + i] = palette[index];
                    depth[x + i] = uint8_t(written_depth);
                }
            }
            continue;
        }

        auto *depths = __builtin_assume_aligned(depth + x, 4);
        uint32_t previous;
        __builtin_memcpy(&previous, depths, sizeof(previous));
        const uint32_t visible = (priority - previous) & lane_high;
        if (!visible)
            continue;
        // Adding 127 to each lane's low seven bits raises bit seven for
        // nonzero lanes without carrying into a neighboring byte.
        const uint32_t opaque = ((packed & ~lane_high) + ~lane_high) | packed;
        const uint32_t active = visible & opaque;
        if (active == lane_high)
        {
            uint32_t left = palette[packed & 255] | (uint32_t(palette[(packed >> 8) & 255]) << 16);
            uint32_t right = palette[(packed >> 16) & 255] | (uint32_t(palette[packed >> 24]) << 16);
            __builtin_memcpy(__builtin_assume_aligned(pixels + x, 4), &left, sizeof(left));
            __builtin_memcpy(__builtin_assume_aligned(pixels + x + 2, 4), &right, sizeof(right));
            __builtin_memcpy(depths, &written_depth, sizeof(written_depth));
        }
        else
        {
#pragma GCC unroll 4
            for (unsigned i = 0; i < 4; ++i)
            {
                if (active & (0x80U << (i * 8)))
                {
                    const unsigned index = uint8_t(packed >> (i * 8));
                    pixels[x + i] = palette[index];
                    depth[x + i] = uint8_t(written_depth);
                }
            }
        }
    }
}

template<bool FlipX>
inline void draw_tile_rows(uint16_t *pixels, uint8_t *depth, const uint8_t *tile,
                           const uint16_t *palette, unsigned pitch, unsigned start,
                           unsigned count, bool flip_y, uint32_t priority, uint32_t written_depth)
{
    // Start is an offset into the 64-byte decoded tile, in units of bytes.
    // Reverse the row index without stepping a pointer before the tile.
    for (unsigned i = 0; i < count; ++i)
    {
        const unsigned row = start + i * 8;
        draw_tile_row<FlipX>(pixels + i * pitch, depth + i * pitch,
                             tile + (flip_y ? 56 - row : row), palette, priority, written_depth);
    }
}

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
