/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_OPENIPC_VIDEO_LINK_H
#define N3_OPENIPC_VIDEO_LINK_H
#include <stdbool.h>
#include <stdint.h>

/* Progress of the verified OpenIPC renderer, not a radio/vehicle status.
 * One writer per session. The pipe carries no images or control commands. */
struct video_progress {
    uint64_t at_ms;
    uint32_t frames;
    uint32_t renderer;
};

struct video_link {
    struct video_progress last;
    uint64_t changed;
    unsigned advances;
};

enum { VIDEO_GAP_MS = 750 };

static inline bool video_expire(struct video_link *link, uint64_t now)
{
    if (!link->last.renderer || now < link->changed ||
        now - link->changed >= VIDEO_GAP_MS)
        *link = (struct video_link){0};
    return link->advances >= 2;
}

static inline bool video_observe(struct video_link *link, struct video_progress s, uint64_t now)
{
    (void)video_expire(link, now);
    if (s.renderer < 2 || s.at_ms > now || now - s.at_ms >= VIDEO_GAP_MS ||
        s.at_ms < link->last.at_ms) {
        *link = (struct video_link){0};
        return false;
    }
    /* Unsigned delta accounts for wrap. A restart or implausible jump
     * invalidates the old source even if the PID happens to match. */
    uint32_t delta = s.frames - link->last.frames;
    if (s.renderer != link->last.renderer || delta > 120) {
        link->advances = 0;
        link->changed = s.at_ms;
    } else if (delta && s.at_ms > link->last.at_ms) {
        if (link->advances < 2) ++link->advances;
        link->changed = s.at_ms;
    }
    link->last = s;
    return link->advances >= 2;
}
#endif
