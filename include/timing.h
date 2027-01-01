/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef OPENIPC_TIMING_H
#define OPENIPC_TIMING_H
#include "build_mode.h"

#if OPENIPC_DEBUG
#include <stdint.h>
#include <time.h>

/* Fixed memory per stage. Each histogram has a single writer. No allocation,
 * sorting, file writes or additional locks on the live path. */
enum { TIMING_STEP_US = 250, TIMING_BUCKETS = 256 };
struct timing_histogram {
    uint64_t count, peak;
    uint64_t bins[TIMING_BUCKETS];
};

static inline uint64_t timing_us(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static inline void timing_add(struct timing_histogram *h, uint64_t us)
{
    ++h->count;
    if (us > h->peak) h->peak = us;
    uint64_t bin = us / TIMING_STEP_US;
    if (bin < TIMING_BUCKETS) ++h->bins[bin];
}

/* Inclusive upper edge of the bucket. For the overflow tail return the
 * measured maximum, never a fictitious low latency at the bucket limit. */
static inline uint64_t timing_percentile(const struct timing_histogram *h, unsigned pct)
{
    if (!h->count || !pct || pct > 100) return 0;
    uint64_t rank = h->count / 100 * pct + (h->count % 100 * pct + 99) / 100;
    for (unsigned i = 0; i < TIMING_BUCKETS; ++i) {
        if (h->bins[i] >= rank) {
            uint64_t upper = (i + 1) * TIMING_STEP_US - 1;
            return upper < h->peak ? upper : h->peak;
        }
        rank -= h->bins[i];
    }
    return h->peak;
}
#endif
#endif
