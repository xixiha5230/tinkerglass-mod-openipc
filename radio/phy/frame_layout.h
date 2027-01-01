/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

/* HT20 demapper output in CEVA DMEM. The AP supplies the global address. */
#define Q3_SOFT_STATUS 4u
#define Q3_SOFT_OUTBOX (N3_CEVA_DSP_DMEM_BASE + 0x60000u)
#define Q3_SOFT_MAX_WORDS 2560u
#define N3_CP_CEVA_Q3_PHY_MPDU_BYTES      1271u

/* HT20, MCS1, STBC1, LDPC1, long GI. Specialize n3_ht_ldpc_params_r12
 * for 56..1271 bytes. Length includes the four-byte IEEE 802.11 FCS. */
#define N3_CP_CEVA_Q3_PHY_MPDU_MIN 56u
static inline int n3_q3_length_valid(uint32_t length)
{
    return length - N3_CP_CEVA_Q3_PHY_MPDU_MIN <=
           N3_CP_CEVA_Q3_PHY_MPDU_BYTES - N3_CP_CEVA_Q3_PHY_MPDU_MIN;
}

static inline uint32_t n3_q3_codewords(uint32_t length)
{
    return length < 116u ? 1u : length <= 154u ? 2u : (8u * length + 987u) / 972u;
}

static inline uint32_t n3_q3_samples(uint32_t length)
{
    uint32_t pairs = (length + 14u) / 13u;
    uint32_t parity = length <= 76u ? 648u : length < 116u ? 972u :
        length <= 154u ? 1296u : 972u * n3_q3_codewords(length);
    uint32_t payload = 16u + length * 8u;
    uint32_t shortened = parity - payload;
    int32_t punctured = (int32_t)(parity + payload) - (int32_t)(208u * pairs);
    if ((10 * punctured > (int32_t)parity && 5 * (int32_t)shortened < 6 * punctured) ||
        10 * punctured > 3 * (int32_t)parity)
        pairs++;
    return 800u + 160u * pairs;
}

/* 104 metrics per symbol, 128 metrics per 64-byte CEVA vector. */
static inline uint32_t q3_soft_words(uint32_t length)
{
    if (!n3_q3_length_valid(length)) return 0;
    uint32_t symbols = (n3_q3_samples(length) - 800u) / 80u;
    return ((symbols * 104u + 127u) >> 7) * 16u;
}
