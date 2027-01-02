/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include "frame_clock.h"

static void check_phase(void)
{
    const uint64_t edge = (UINT64_C(1) << 33) - 1000;
    /* Three refreshes take exactly 50 ms, even across clock wrap. */
    for (uint64_t i = 0; i < 60000; ++i) {
        uint64_t expected = edge + ((i + 1) * 50000 + 1) / 3;
        assert(next_latch(edge + i * 50000 / 3 + 2000, edge) == expected);
        assert(next_latch(expected - 2000, edge) == expected);
    }
    assert(next_latch(edge - 100, edge) == edge);
    assert(next_latch(edge, edge) == edge + 16667);

    struct frame_clock c = {0};
    assert(phase_due(&c, edge, 0, edge) == edge + 8000);
    c.submitted = edge + 3000;
    assert(phase_due(&c, edge + 9000, 0, edge) == edge + 16867);
    assert(c.next == edge + 16867 + 16667);
    c.submitted = edge + 16867;
    assert(phase_due(&c, edge + 35000, 0, edge) == edge + 35000);
    assert(c.spare == 0);

    /* A normal stream arriving with a small lead stays on the same
     * refresh for minutes without accumulating fractional errors. */
    c.submitted = edge + 16867;
    for (uint64_t i = 2; i < 7200; ++i) {
        uint64_t target = edge + (i * 50000 + 1) / 3 + 200;
        uint64_t observed = edge + (i - 2) / 360 * 6000000;
        c.submitted = phase_due(&c, target - 3000, 0, observed);
        assert(c.submitted == target && c.spare == 0);
    }

    c = (struct frame_clock){.submitted = edge + 16867};
    for (unsigned i = 1; i <= 35; ++i) {
        uint64_t target = edge + ((i + 1) * 50000 + 1) / 3 + 200;
        c.submitted = phase_due(&c, target - 12000, 0, edge);
        assert(c.submitted == target && c.spare == i);
    }
    uint64_t now = c.submitted + 300;
    assert(phase_due(&c, now, 0, edge) == c.submitted + 11000);
    assert(!c.spare && !c.pressure);
    assert(phase_due(&c, now, 2, edge) == c.submitted + 11000);
    assert(phase_due(&c, now, 3, edge) == now);
    c.submitted = edge + 11000;
    assert(phase_due(&c, edge + 12000, 1, edge) == c.submitted + 11000);

    /* The clock must never defer a late picture to the following tick
     * just because its original target has passed. */
    c = (struct frame_clock){.submitted = edge + 16867, .spare = 35};
    assert(phase_due(&c, edge + 33533 - 8000, 0, edge) == edge + 33533);
    assert(!c.spare);
    assert(phase_due(&c, edge + 33534, 0, edge) == edge + 33534);

    /* Invalid calibration, a gap, or a time reversal uses the existing
     * cadence, including drop feedback and catch-up behavior. */
    const uint64_t inputs[][3] = {
        {edge, edge + 1000, 0}, {edge, edge + 1000, edge + 2000},
        {edge + 15000000, edge + 15000001, edge}, {edge, edge + 90000, edge},
        {edge + 1000, edge, edge}, {0, edge, edge}
    };
    for (unsigned i = 0; i < sizeof inputs / sizeof *inputs; ++i) {
        now = inputs[i][1];
        c = (struct frame_clock){.next = inputs[i][0] + 16667,
                                .submitted = inputs[i][0], .spare = 35, .pressure = 39, .adjust = true};
        struct frame_clock original = c;
        assert(phase_due(&c, now, 1, inputs[i][2]) == frame_due(&original, now, 1));
        assert(!c.spare && !c.pressure && c.next == original.next && c.cooldown == original.cooldown);
    }
}

static void check_pressure(void)
{
    const uint64_t edge = UINT64_C(5000000000);
    struct frame_clock c = {.submitted = edge + 200};
    /* A second queued picture lets the clock accelerate before frame 36. */
    for (unsigned i = 1; i < 20; ++i) {
        uint64_t target = next_latch(c.submitted + 3450, edge) + 200;
        c.submitted = phase_due(&c, target - 14000, 1, edge);
        assert(c.submitted == target && c.pressure == i * 2 && c.spare == i);
    }
    uint64_t target = next_latch(c.submitted + 3450, edge) + 200;
    assert(phase_due(&c, target - 14000, 1, edge) == c.submitted + 11000);
    assert(!c.pressure && !c.spare);

    /* Jitter drains pressure, a late picture or burst resets it. */
    assert(phase_due(&c, target - 13001, 0, edge) == target && c.pressure == 1);
    assert(phase_due(&c, target - 13001, 1, edge) == target && c.pressure == 3);
    assert(phase_due(&c, target - 13000, 1, edge) == target && c.pressure == 1);
    assert(phase_due(&c, target - 8000, 0, edge) == target && !c.pressure);
    c.pressure = 39;
    assert(phase_due(&c, target, 1, edge) == target && !c.pressure);
    c.pressure = 39;
    assert(phase_due(&c, target - 500, 3, edge) == target - 500 && !c.pressure);

    /* At identical input and clock state, the new trigger can only
     * shorten a hold, including across the 50 ms projection boundary. */
    for (unsigned phase = 0; phase < 50000; phase += 71) {
        uint64_t previous = edge + phase;
        target = next_latch(previous + 3450, edge) + 200;
        for (unsigned gap = 0; gap <= 50000; gap += 199) {
            uint64_t now = previous + gap;
            for (unsigned after = 0; after <= 2; ++after) {
                c = (struct frame_clock){.submitted = previous, .spare = phase % 36,
                                         .pressure = gap % 40};
                uint64_t limit = after == 2 || (c.spare == 35 && target > now + 8000)
                                     ? now : target;
                if (limit < previous + 11000) limit = previous + 11000;
                if (limit < now) limit = now;
                uint64_t due = phase_due(&c, now, after, edge);
                assert(due >= now && due >= previous + 11000 && due <= limit);
                assert(c.pressure < 40 && c.spare < 36);
            }
        }
    }
}

int main(void)
{
    check_phase();
    check_pressure();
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
