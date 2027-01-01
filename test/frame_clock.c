/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include "frame_clock.h"

int main(void)
{
    struct frame_clock c = {0};
    uint64_t start = UINT64_C(0xffffffff) - 512;
    for (unsigned n = 0; n < 60000; ++n) {
        uint64_t nominal = start + (uint64_t)n * 1000000 / 60;
        /* Bursts of input jitter do not move the output clock. */
        uint64_t now = nominal + (n % 3) * 3500;
        uint64_t due = frame_due(&c, now, 0);
        assert(due == nominal + 8000);
        assert(due >= now && due <= now + 25000);
    }
#if OPENIPC_DEBUG
    assert(!c.resets && !c.catchup && c.max_hold == 8000);
#endif
    uint64_t resumed = c.next + UINT64_C(75) * 86400 * 1000000;
    assert(frame_due(&c, resumed, 0) == resumed + 8000);
    assert(frame_due(&c, resumed + 8000, 3) == resumed + 8000);
#if OPENIPC_DEBUG
    assert(c.resets == 1 && c.catchup == 1);
#endif
    for (int i = 0; i < 32; ++i)
        assert(frame_due(&c, resumed + 8500, 2) <= resumed + 8500 + 25000);
    /* A small surplus shortens the wait without sending a burst. */
    struct frame_clock buffered = {.next = start + 16000};
    assert(frame_due(&buffered, start, 1) == start + 15970);
    assert(buffered.next == start + 15970 + 16666);
    assert(frame_due(&buffered, start + 16000, 2) == start + 15970 + 16666 - 500);
    uint64_t next = buffered.next;
    assert(frame_due(&buffered, next - 1000, 0) == next);
    /* Clamp to the current time. A late frame keeps the original phase
     * unless the normal late/gap policy moves it. */
    next = buffered.next;
    assert(frame_due(&buffered, next - 10, 2) == next - 10);
    next = buffered.next;
    assert(frame_due(&buffered, next + 300, 1) == next + 300);
    assert(buffered.next == next + 16666 || buffered.next == next + 16667);
    assert(frame_due(&buffered, next + 120000, 2) == next + 120000);
    /* Respond to an observed display drop only with buffered video. */
    struct frame_clock video = {.next = start + 16000};
    frame_clock_feedback(&video, 7, 1);
    assert(frame_due(&video, start, 0) == start + 16000);
    next = video.next;
    assert(frame_due(&video, next - 16000, 1) == next - 2000);
    for (int i = 0; i < 60; ++i) {
        frame_clock_feedback(&video, 7, 1);
        next = video.next;
        assert(frame_due(&video, next - 16000, 1) == next - 30);
    }
    frame_clock_feedback(&video, 7, 1);
    assert(video.adjust);
    frame_clock_feedback(&video, 7, 0);
    assert(!video.adjust);
    frame_clock_feedback(&video, 7, UINT32_MAX);
    assert(!video.adjust);
    frame_clock_feedback(&video, UINT32_MAX, 1);
    assert(!video.adjust);
    frame_clock_feedback(&video, 7, 1);
    next = video.next;
    assert(frame_due(&video, next + 60000, 0) == next + 68000);
    assert(!video.adjust && !video.cooldown);
    /* A single short wait cannot spend the larger phase correction. */
    next = video.next;
    frame_clock_feedback(&video, 1, 1);
    assert(frame_due(&video, next - 100, 2) == next - 100);
    assert(!video.cooldown);
    next = video.next;
    assert(frame_due(&video, next - 16000, 2) == next - 2000);
    assert(video.cooldown == 60);
    /* A large backlog still takes the original immediate path. */
    struct frame_clock burst = {.next = start + 16000};
    frame_clock_feedback(&burst, 8, 2);
    assert(frame_due(&burst, start, 3) == start);
    assert(!burst.adjust && !burst.cooldown);
    assert(frame_due(&burst, start + 1000, 1) == start + 16666 - 30);
    return 0;
}
