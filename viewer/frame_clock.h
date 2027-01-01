/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_FRAME_CLOCK_H
#define N3_FRAME_CLOCK_H
#include <stdbool.h>
#include <stdint.h>
#include "build_mode.h"

/* 1080p60 VIDEO0. Schedule at the *consumer* of the AU queue. USB, FEC
 * and the WFB parser must remain free to release several pictures at once.
 * Carry a fractional microsecond remainder for the nominal refresh.
 * Never multiply by a session-wide frame count or replay an old backlog. */
struct frame_clock {
    uint64_t next;
    unsigned remainder, cooldown;
    bool adjust;
#if OPENIPC_DEBUG
    uint64_t resets, catchup, max_hold;
#endif
};

/* Reuse the existing VIDEO0 sample. Discard stale intervals, invalid deltas
 * and requests that did not find a buffered picture before the next sample. */
static inline void frame_clock_feedback(struct frame_clock *clock, uint32_t frames, uint32_t drops)
{
    clock->adjust = !clock->cooldown && frames <= 60 && drops && drops <= frames;
}

static inline uint64_t frame_due(struct frame_clock *clock, uint64_t now, unsigned after)
{
    uint64_t due = clock->next;
    if (clock->cooldown) --clock->cooldown;
    if (after >= 3) {
        /* Accelerate only the backlog, e.g. a cached startup GOP. */
        clock->adjust = false;
        due = now;
#if OPENIPC_DEBUG
        ++clock->catchup;
#endif
    } else if (!due || now > due + 50000) {
        /* A gap is a new phase. Allow half a refresh of arrival jitter. */
#if OPENIPC_DEBUG
        if (due) ++clock->resets;
#endif
        clock->adjust = false;
        clock->cooldown = 0;
        due = now + (after ? 0 : 8000);
    } else if (now > due + 4000) {
        due = now;
    } else if (due > now + 25000) {
        due = now + 25000;
    }
    /* A slightly faster source can build up several frames of delay before
     * the hard catch-up above. Ease the schedule forward only when another
     * complete picture is ready. At 60 Hz trim ~0.18% for one extra picture,
     * or at most 3% for two. Keep the empty-queue cadence and late phase. */
    if (after && due > now) {
        unsigned trim = after == 1 ? 30u : 500u;
        /* Small advances can linger at a scanout boundary. On an observed
         * drop, cross it in one bounded step, at most once per 60 frames. */
        if (clock->adjust && due - now >= 2000) {
            trim = 2000;
            clock->adjust = false;
            clock->cooldown = 60;
        }
        due -= due - now < trim ? due - now : trim;
    }
    unsigned step = 1000000u + clock->remainder;
    clock->next = due + step / 60u;
    clock->remainder = step % 60u;
    if (due < now) return now;
#if OPENIPC_DEBUG
    if (due - now > clock->max_hold) clock->max_hold = due - now;
#endif
    return due;
}
#endif
