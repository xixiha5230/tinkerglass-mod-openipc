/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "video_link.h"
#include <assert.h>

static bool at(struct video_link *link, uint64_t ms, uint32_t counter, uint32_t pid)
{
    return video_observe(link, (struct video_progress){ms, counter, pid}, ms);
}

int main(void)
{
    struct video_link link = {0};
    assert(!video_expire(&link, 0));
    assert(!at(&link, 0, 100, 0));
    assert(!at(&link, 1, 100, 3));
    assert(!at(&link, 100, 100, 3));
    assert(!at(&link, 200, 101, 3));
    assert(at(&link, 300, 107, 3));
    /* Frozen scanout cannot renew the connection. */
    assert(at(&link, 480, 107, 3));
    assert(video_expire(&link, 300 + VIDEO_GAP_MS - 1));
    assert(!video_expire(&link, 300 + VIDEO_GAP_MS));
    assert(!at(&link, 1100, 140, 3));
    assert(!at(&link, 1200, 146, 3));
    assert(at(&link, 1300, 152, 3));
    /* A new renderer must qualify from scratch, including across wrap. */
    assert(!at(&link, 1400, UINT32_MAX - 5, 4));
    assert(!at(&link, 1500, UINT32_MAX, 4));
    assert(at(&link, 1600, 6, 4));
    assert(!at(&link, 1700, 1, 4));
    assert(!at(&link, 1800, 2, 4));
    assert(at(&link, 1900, 3, 4));
    assert(!video_observe(&link, (struct video_progress){1910, 4, 4}, 1905));
    assert(!video_observe(&link, (struct video_progress){1950, 5, 4}, 2750));
    assert(!at(&link, 2800, 6, 4));
    assert(!at(&link, 2890, 7, 4));
    assert(at(&link, 2990, 8, 4));
    assert(!at(&link, 3090, 9999, 4));
    assert(!at(&link, 3190, 10, 4));
    return 0;
}
