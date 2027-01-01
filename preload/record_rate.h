/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RECORD_RATE_H
#define OPENIPC_RECORD_RATE_H
#include <stdint.h>
#include <stddef.h>

/* Tinkerglass mods/analog/record.c and FPVOS preload/record.c use the
 * same MediaRecorderClient parameter on ZV300. Read ONLY its frame rate,
 * never the last clip URL, recorder destination or contents. */
struct panel_params {
    uint32_t mask, id;
    uint8_t prefix[40];
    uint32_t num, den;
    uint8_t rest[544];
};
_Static_assert(sizeof(struct panel_params) == 600 && offsetof(struct panel_params, num) == 48,
               "N3 01.00.0900 media_rec_param");
typedef int (*read_panel_params)(void *, struct panel_params *);

/* Newer clients use Q16.16 pairs, others use a ratio such as 50000/1000.
 * Report thousandths of a frame per second. Zero means unavailable. */
static inline uint32_t panel_rate(void *handle, unsigned id, read_panel_params read)
{
    if (!handle || id > 1 || !read) return 0;
    struct panel_params q = {.mask = 1u << 6, .id = id};
    if (read(handle, &q) || !q.den || q.id != id || q.mask != (1u << 6)) return 0;
    uint64_t rate = ((uint64_t)q.num * 1000 + q.den / 2) / q.den;
    return rate >= 1000 && rate <= 240000 ? (uint32_t)rate : 0;
}
#endif
