/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RECORD_RATE_H
#define OPENIPC_RECORD_RATE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* N3 01.00.0900, media_rec_param. The client accepts both Q16 pairs
 * and ordinary fractions. Keep the exact pair for the handover to DJI. */
struct rec_rate { uint32_t num, den; };
struct rec_params {
    uint32_t mask, id;
    uint8_t prefix[40];
    struct rec_rate fps;
    uint8_t rest[544];
};
_Static_assert(sizeof(struct rec_params) == 600 && offsetof(struct rec_params, fps) == 48,
               "N3 recorder parameter ABI");
enum { REC_PARAM_FPS = 1u << 6 };
typedef int (*rec_param_fn)(void *, struct rec_params *);

static inline bool rec_read_rate(rec_param_fn get, void *handle, unsigned id, struct rec_rate *rate)
{
    struct rec_params p = {.mask = REC_PARAM_FPS, .id = id};
    if (get(handle, &p) || p.mask != REC_PARAM_FPS || p.id != id || !p.fps.den ||
        p.fps.num < p.fps.den || p.fps.num > 240ull * p.fps.den) return false;
    *rate = p.fps;
    return true;
}

static inline bool rec_same_rate(struct rec_rate a, struct rec_rate b)
{
    return (uint64_t)a.num * b.den == (uint64_t)b.num * a.den;
}

static inline int rec_write_rate(rec_param_fn set, void *handle, unsigned id, struct rec_rate rate)
{
    struct rec_params p = {.mask = REC_PARAM_FPS, .id = id, .fps = rate};
    return set(handle, &p);
}
#endif
