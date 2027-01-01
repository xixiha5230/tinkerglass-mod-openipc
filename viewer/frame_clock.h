/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_FRAME_CLOCK_H
#define N3_FRAME_CLOCK_H
#include <stdint.h>

/* 1080p60 VIDEO0. Schedule at the *consumer* of the AU queue. USB, FEC
 * and the WFB parser must remain free to release several pictures at once.
 * Only a fractional microsecond remainder is carried, never a session-wide
 * frame multiplication or an obligation to play an old backlog. */
struct frame_clock {
    uint64_t next, resets, catchup, max_hold;
    unsigned remainder;
};

static inline uint64_t frame_due(struct frame_clock *clock, uint64_t now, unsigned after)
{
    uint64_t due = clock->next;
    if (after >= 3) {
        /* Accelerate only the backlog, e.g. a cached startup GOP. */
        due = now;
        ++clock->catchup;
    } else if (!due || now > due + 50000) {
        /* A gap is a new phase. Allow half a refresh of arrival jitter. */
        if (due) ++clock->resets;
        due = now + (after ? 0 : 8000);
    } else if (now > due + 4000) {
        due = now;
    } else if (due > now + 25000) {
        due = now + 25000;
    }
    unsigned step = 1000000u + clock->remainder;
    clock->next = due + step / 60u;
    clock->remainder = step % 60u;
    if (due < now) return now;
    if (due - now > clock->max_hold) clock->max_hold = due - now;
    return due;
}
#endif
