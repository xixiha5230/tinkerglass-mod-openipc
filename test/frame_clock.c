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
    assert(!c.resets && !c.catchup && c.max_hold == 8000);
    uint64_t resumed = c.next + UINT64_C(75) * 86400 * 1000000;
    assert(frame_due(&c, resumed, 0) == resumed + 8000 && c.resets == 1);
    assert(frame_due(&c, resumed + 8000, 3) == resumed + 8000 && c.catchup == 1);
    for (int i = 0; i < 32; ++i)
        assert(frame_due(&c, resumed + 8500, 2) <= resumed + 8500 + 25000);
    return 0;
}
