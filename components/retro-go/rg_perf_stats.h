#pragma once

#include <stdint.h>

// 100 us buckets through 100 ms. Keep the actual maximum for the overflow bin.
typedef struct
{
    uint32_t count, max_us, misses;
    uint64_t sum_us;
    uint32_t bins[1001];
} rg_perf_histogram_t;

static inline void rg_perf_record(rg_perf_histogram_t *h, uint32_t us, uint32_t budget)
{
    uint32_t bin = us / 100;
    ++h->bins[bin < 1000 ? bin : 1000];
    ++h->count;
    h->sum_us += us;
    h->misses += us > budget;
    if (us > h->max_us)
        h->max_us = us;
}

static inline uint32_t rg_perf_percentile(const rg_perf_histogram_t *h, unsigned percent)
{
    if (!h->count)
        return 0;
    const uint32_t rank = ((uint64_t)h->count * percent + 99) / 100;
    uint32_t seen = 0;
    for (unsigned i = 0; i < 1000; ++i)
    {
        seen += h->bins[i];
        if (seen >= rank)
            return i * 100;
    }
    return h->max_us;
}
