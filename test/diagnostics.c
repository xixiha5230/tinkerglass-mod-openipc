/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stddef.h>
#include "tg.h"
#include "diagnostics.h"
#include "timing.h"

int main(void)
{
    int args = 0, checks = 0;
    OPENIPC_INFO(NULL, "info %d", ++args);
    OPENIPC_RESULT(NULL, ++checks == 1, "ok %d", ++args);
    assert(checks == 1 && args == 2 * OPENIPC_DEBUG);
    OPENIPC_RESULT(NULL, ++checks == 1, "failure %d", ++args);
    assert(checks == 2 && args == 2 * OPENIPC_DEBUG + 1);

#if OPENIPC_DEBUG
    struct timing_histogram h = {0};
    assert(timing_us() && !timing_percentile(&h, 50));
    timing_add(&h, 0);
    timing_add(&h, 249);
    timing_add(&h, 250);
    timing_add(&h, 64000);
    assert(h.count == 4 && h.peak == 64000);
    assert(!timing_percentile(&h, 0) && !timing_percentile(&h, 101));
    assert(timing_percentile(&h, 50) == 249);
    assert(timing_percentile(&h, 51) == 499);
    assert(timing_percentile(&h, 95) == 64000);
    assert(timing_percentile(&h, 100) == h.peak);
    for (unsigned i = 0; i < 96; ++i) timing_add(&h, 16701);
    assert(timing_percentile(&h, 95) == 16749);
#endif
    return 0;
}
