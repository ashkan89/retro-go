#pragma once

#include <stdint.h>

// Keep absolute time in microseconds and carry the fractional part separately.
// The 32-bit fraction keeps rounding error below a microsecond over days.
typedef struct
{
    int64_t deadline;
    uint32_t whole, fraction, carry;
} rg_frame_clock_t;

static inline void rg_frame_clock_set_rate(rg_frame_clock_t *clock, double hz)
{
    const uint64_t period = (uint64_t)(4294967296000000.0 / hz + 0.5);
    clock->whole = period >> 32;
    clock->fraction = (uint32_t)period;
}

static inline void rg_frame_clock_init(rg_frame_clock_t *clock, double hz)
{
    *clock = (rg_frame_clock_t){0};
    rg_frame_clock_set_rate(clock, hz);
}

static inline uint32_t rg_frame_clock_next(rg_frame_clock_t *clock)
{
    clock->carry += clock->fraction;
    return clock->whole + (clock->carry < clock->fraction);
}

static inline int64_t rg_frame_clock_advance(rg_frame_clock_t *clock, int64_t now)
{
    // Discard stale deadlines after a long pause or stall. Never skip guest work.
    if (!clock->deadline || now - clock->deadline > 2 * (int64_t)clock->whole)
        clock->deadline = now;
    clock->deadline += rg_frame_clock_next(clock);
    return clock->deadline - now;
}
