#pragma once

#include <stdint.h>
#include <stdbool.h>

// Work excludes audio backpressure. Keep whole render/skip cycles together
// when estimating the cost of the current interval.
typedef struct {
    int frames;
    int late;
    int low;
    int headroom;
    int rendered;
    int64_t render_work;
    int64_t work;
    int64_t budget;
} psx_frameskip_t;

static inline int psx_auto_frameskip(psx_frameskip_t *state, int level, int work_us,
                                     int frame_us, bool skipping, unsigned queued, unsigned capacity,
                                     unsigned sample_rate)
{
    if (frame_us <= 0)
        return level;

    // A single SD read or JIT miss can cost many frames. Limit its influence.
    const int bounded = work_us > 2 * frame_us ? 2 * frame_us : work_us;
    state->work += bounded;
    if (!skipping)
    {
        state->rendered++;
        state->render_work += bounded;
    }
    state->budget += frame_us;
    state->frames++;
    state->late += work_us > frame_us;
    // Compare in time units so PAL and speed changes use the same policy.
    state->low += capacity && (int64_t)queued * 1000000 < (int64_t)frame_us * sample_rate * 2;

    const int window = (12 + level) / (level + 1) * (level + 1);
    const bool urgent = state->frames >= 4 && state->late >= 3 && state->low >= 3 &&
                        state->work > state->budget;
    if (!urgent && state->frames < window)
        return level;

    const bool low = state->low * 2 >= state->frames;
    const bool overloaded = state->late >= 3 &&
        state->work * 100 > state->budget * (low ? 97 : 102);
    bool spare = state->work * 100 < state->budget * 85;
    // A cheap skipped frame can hide an expensive render. Estimate the
    // next lower interval before reducing it to avoid cycling between levels.
    if (spare && level > 0 && state->rendered && state->rendered < state->frames)
    {
        const int64_t render = state->render_work / state->rendered;
        const int64_t skip = (state->work - state->render_work) / (state->frames - state->rendered);
        spare = (render + (level - 1) * skip) * 100 < (int64_t)frame_us * level * 95;
    }
    int headroom = spare ? state->headroom + 1 : 0;
    *state = (psx_frameskip_t){0};
    if (overloaded && level < 5)
        return level + 1;
    if (headroom >= 3 && level > 0)
        return level - 1;
    state->headroom = level ? headroom : 0;
    return level;
}
