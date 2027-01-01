/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_QUALITY_H
#define OPENIPC_QUALITY_H
#include <stdint.h>

/* fpvos_rate_quality from OpenOFDM/tinkerglass-mod-fpvos dfc9c6e,
 * include/fpvos_rate.h. Copyright (c) 2026 Benedikt Kleiner.
 * Use its scale for measured WFB fragment loss, without the MCS logic. */
static inline int fpvos_rate_quality(uint64_t blocks, uint64_t bad) {
    static const struct { double loss, q; } p[] = { { 0, 100 }, { 0.01, 80 }, { 0.05, 55 }, { 0.2, 20 }, { 1, 1 } };
    if (!blocks) return 0;
    const double x = bad >= blocks ? 1.0 : (double)bad / (double)blocks;
    int i = 1;
    while (i < 4 && x > p[i].loss) i++;
    return (int)(p[i - 1].q + (x - p[i - 1].loss) * (p[i].q - p[i - 1].q) / (p[i].loss - p[i - 1].loss) + 0.5);
}

static inline unsigned openipc_quality(uint64_t first, uint64_t last)
{
    uint32_t span = (uint32_t)(last >> 32) - (uint32_t)(first >> 32);
    uint32_t lost = (uint32_t)last - (uint32_t)first;
    if (span < 16 || span > 50000 || lost > span) return 0;
    return (unsigned)fpvos_rate_quality(span, lost);
}
#endif
