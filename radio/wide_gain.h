/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_WIDE_GAIN_H
#define OPENIPC_WIDE_GAIN_H
#include "wire.h"

/* At HT40 each antenna has its own mixer and receives different data.
 * A single power estimate hides an under-driven half-channel. Reconstruct
 * the power of both from the same U/V projections as the A55. Multiplying
 * the second antenna by a unit phase does not affect this measurement. */
struct oi_levels { unsigned a2, a3; };

static inline struct oi_levels oi_wide_power(const volatile uint8_t *payload)
{
    struct oi_levels level = {0};
    /* First 128 complex payload samples, even in a 56-byte frame. */
    for (unsigned i = 1600; i < 1856; ++i) {
        unsigned b = payload[i];
        int u = 2 * (int)((b >> 4) ^ 8u) - 15;
        int v = 2 * (int)((b & 15u) ^ 8u) - 15;
        int a2 = u + v - 1, a3 = u - v;
        level.a2 += (unsigned)(a2 * a2);
        level.a3 += (unsigned)(a3 * a3);
    }
    level.a2 /= 128;
    level.a3 /= 128;
    return level;
}

/* Q4 power, not dBm. Leave headroom for OFDM peaks. Use small steps
 * near the target and the original HT20 sensitivity as the upper bound. */
static inline int oi_next_gain(int gain, unsigned sum, unsigned count)
{
    if (!count) return gain;
    if (sum < 10 * count) gain += 6;
    else if (sum < 18 * count) gain += 3;
    else if (sum < 24 * count) gain += 1;
    else if (sum > 60 * count) gain -= 6;
    else if (sum > 44 * count) gain -= 2;
    if (gain < -15) return -15;
    return gain > OI_GAIN ? OI_GAIN : gain;
}
#endif
