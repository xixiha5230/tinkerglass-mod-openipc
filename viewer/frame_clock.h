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
    uint64_t next, submitted;
    unsigned remainder, cooldown, spare, pressure;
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

/* Project VOP0 configuration ticks at exactly 60 Hz in thirds of a
 * microsecond. Reduce before subtracting so a new observation after t
 * and long-running sessions work across every 50 ms boundary. */
static inline uint64_t next_latch(uint64_t t, uint64_t edge)
{
    uint64_t elapsed = t % 50000 + 50000 - edge % 50000;
    return t + (50000 - elapsed * 3 % 50000 + 1) / 3;
}

/* Give the previous picture time to reach VIDEO0. Aim the next submit
 * just after that latch so the two pictures land on separate refreshes.
 * All times are CLOCK_MONOTONIC microseconds. */
static inline uint64_t phase_due(struct frame_clock *c, uint64_t now, unsigned after,
                                 uint64_t edge)
{
    if (!edge || now < edge || now - edge > 15000000 || !c->submitted ||
        now < c->submitted || now - c->submitted > 50000 || after >= 3) {
        c->spare = c->pressure = 0;
        return frame_due(c, now, after);
    }
    /* N3 1080p60: allow ~3.45 ms for delivery to the plane and 0.2 ms
     * past its predicted latch. The longest possible hold is 20.317 ms. */
    uint64_t target = next_latch(c->submitted + 3450, edge) + 200;

    /* Keep the existing consecutive-lead and backlog triggers. Also
     * count near-full refresh waits, even if a large picture briefly
     * interrupts the streak. Count twice when a successor is ready.
     * Shorter waits drain the count. A missed target clears it. */
    if (target > now + 8000) ++c->spare;
    else c->spare = 0;
    if (target > now + 13000) c->pressure += after ? 2 : 1;
    else if (target <= now || c->pressure <= 2) c->pressure = 0;
    else c->pressure -= 2;

    /* Only advance this picture. Preserve the 11 ms spacing floor. */
    uint64_t due = target;
    if (c->spare >= 36 || after >= 2 || c->pressure >= 40) {
        due = now;
        c->spare = c->pressure = 0;
    }
    if (due < c->submitted + 11000) due = c->submitted + 11000;
    if (due < now) due = now;

    /* Keep the fallback clock warm if the monitor loses the display. */
    c->next = due + 16667;
    c->adjust = false;
    c->cooldown = 0;
#if OPENIPC_DEBUG
    if (due - now > c->max_hold) c->max_hold = due - now;
#endif
    return due;
}
#endif
