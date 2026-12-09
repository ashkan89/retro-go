#pragma once

#include <stddef.h>
#include <stdint.h>

template<size_t Count>
struct SnesDspCounterMultipliers
{
    uint32_t values[Count] = {};

    constexpr explicit SnesDspCounterMultipliers(const unsigned (&periods)[Count])
    {
        for (size_t i = 0; i < Count; ++i)
            values[i] = uint32_t((UINT64_C(0xFFFFFFFF) / periods[i]) + 1);
    }
};

constexpr bool snes_dsp_counter_due(uint32_t position, uint32_t multiplier)
{
    // Multiplying by ceil(2^32 / period) leaves only the rounding error in
    // the low word for a multiple. For any other remainder, the low word
    // exceeds position as long as position < floor(2^32 / period).
    // Even a loaded 16-bit counter plus its phase offset is below that
    // bound for all SPC DSP periods. Period 1 wraps its multiplier to zero.
    return position * multiplier <= position;
}
