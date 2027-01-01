/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef OPENIPC_HT40_H
#define OPENIPC_HT40_H

#include "n3_q3_soft_decode.h"

/* A complete HT40 symbol pair occupies 160 half-rate samples. The CEVA
 * projection pairs are packed into exactly two bytes per sample. */
enum { HT40_MAX_SYMBOLS = 96, HT40_MAX_WORDS = (800 + 80 * HT40_MAX_SYMBOLS) / 2 };
static inline unsigned ht40_words(unsigned length)
{
    struct n3_ht_ldpc_params p;
    if (!n3_q3_length_valid(length) ||
        n3_ht_ldpc_params_r12(length, 108, 216, 2, &p) ||
        p.n_avbits % 432 || p.n_avbits > 216 * HT40_MAX_SYMBOLS) return 0;
    return 400 + 40 * (p.n_avbits / 216);
}

enum q3_decoded ht40_decode(const uint32_t *src, unsigned length, unsigned mirror,
                            uint8_t *mpdu);

#endif
