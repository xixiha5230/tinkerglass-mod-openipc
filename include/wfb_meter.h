/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_WFB_METER_H
#define N3_WFB_METER_H
#include <stdint.h>
#include "timing.h"

/* Anonymous shared page. One writer (WFB), one reader (viewer).
 * Only the packed counters are consumed while the producer runs. The
 * remaining totals are for the final report, after the child is reaped. */
struct n3_wfb_meter {
    uint64_t snapshot;
#if OPENIPC_DEBUG
    uint64_t fragments, missing, repaired, unrepaired;
    uint64_t rtp, lost, gaps;
    struct timing_histogram assembly;
#endif
};

static inline uint64_t n3_wfb_pack(uint32_t fragments, uint32_t missing)
{
    return ((uint64_t)fragments << 32) | missing;
}

/* wfb-ng totals are unsigned 32-bit and include parity. Publish completed
 * blocks, never the still-open tail or the mere arrival of a USB transfer. */
static inline void n3_wfb_update(struct n3_wfb_meter *p, uint32_t total, uint32_t missing)
{
    if (p) __atomic_store_n(&p->snapshot, n3_wfb_pack(total, missing), __ATOMIC_RELAXED);
}

#if OPENIPC_DEBUG
static inline void n3_wfb_totals(struct n3_wfb_meter *p, uint32_t total, uint32_t missing,
                                 uint32_t repaired, uint32_t unrepaired,
                                 uint64_t rtp, uint64_t lost, uint64_t gaps)
{
    if (!p) return;
    p->fragments += total - (uint32_t)p->fragments;
    p->missing += missing - (uint32_t)p->missing;
    p->repaired += repaired - (uint32_t)p->repaired;
    p->unrepaired += unrepaired - (uint32_t)p->unrepaired;
    p->rtp = rtp;
    p->lost = lost;
    p->gaps = gaps;
}
#endif
#endif
