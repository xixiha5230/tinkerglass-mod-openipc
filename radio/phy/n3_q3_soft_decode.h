/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_Q3_SOFT_DECODE_H
#define N3_Q3_SOFT_DECODE_H
#include "n3_phy_descramble.h"
#include "n3_phy_ldpc.h"
#include "n3_q3_mpdu.h"
#if defined(N3_PHY_NEON) && defined(__aarch64__)
#include <arm_neon.h>
#endif

enum q3_decoded { SOFT_VALID, SOFT_LDPC, SOFT_INVALID, SOFT_ERROR };

/* The CEVA demapper is positive for bit zero. Our HT decoder expects
 * positive for one. Restore the step of four before shortening/repetition.
 * Each CEVA vector contains 16 columns with 8 successive rows of nibbles. */
static inline void q3_unpack_soft(const uint32_t *src, uint32_t words, int8_t *dst)
{
    for (uint32_t w = 0; w < words; w += 16) {
#if defined(N3_PHY_NEON) && defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        /* One interleaved load transposes the byte pairs. Sign-extend
         * the separate nibbles, then reverse the demapper convention. */
        uint8x16x4_t bytes = vld4q_u8((const uint8_t *)(src + w));
        for (unsigned i = 0; i < 4; ++i) {
            int8x16_t low = vreinterpretq_s8_u8(vshlq_n_u8(bytes.val[i], 4));
            int8x16_t high = vreinterpretq_s8_u8(bytes.val[i]);
            vst1q_s8(dst + w * 8 + i * 32, vnegq_s8(vshrq_n_s8(low, 2)));
            vst1q_s8(dst + w * 8 + i * 32 + 16,
                     vnegq_s8(vshlq_n_s8(vshrq_n_s8(high, 4), 2)));
        }
#else
        for (unsigned row = 0; row < 8; ++row) {
            for (unsigned i = 0; i < 16; ++i) {
                unsigned x = (src[w+i] >> (row * 4)) & 15u;
                dst[w*8 + row*16 + i] = (int8_t)(32 - 4 * (int)(x ^ 8u));
            }
        }
#endif
    }
}

static inline enum q3_decoded q3_decode_soft(const uint32_t *src, uint32_t length, uint8_t *mpdu)
{
    struct n3_ht_ldpc_params p;
    uint32_t words = q3_soft_words(length);
    if (!words || words > Q3_SOFT_MAX_WORDS ||
        n3_ht_ldpc_params_r12(length, 52, 104, 2, &p) ||
        (p.n_avbits + 127u) / 128u * 16u != words ||
        p.n_pld != 16u + 8u * length)
        return SOFT_ERROR;
    int8_t llr[Q3_SOFT_MAX_WORDS * 8u];
    uint8_t bits[16u + 8u * N3_CP_CEVA_Q3_PHY_MPDU_BYTES];
    q3_unpack_soft(src, words, llr);
    unsigned converged = 0;
    int rc = n3_ldpc_decode_data_r12(llr, p.n_avbits, &p, bits, sizeof bits, &converged);
    if (rc == N3_LDPC_NOT_CONVERGED) return SOFT_LDPC;
    if (rc || converged != p.n_cw) return SOFT_ERROR;
    descramble_and_pack(bits, p.n_pld, mpdu, length);
    return n3_q3_valid_mpdu(mpdu, length) ? SOFT_VALID : SOFT_INVALID;
}
#endif
