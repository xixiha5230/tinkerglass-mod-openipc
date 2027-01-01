/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "n3_phy_ldpc.h"

#include <stdlib.h>
#include <string.h>

#define LDPC_CHK_MAX 31
#define LDPC_VAR_MAX 127
#define LDPC_SCALE_NUM 13u

static const int8_t k_base_648_12[12][24] = {
    {0, -1, -1, -1, 0, 0, -1, -1, 0, -1, -1, 0, 1, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    {22, 0, -1, -1, 17, -1, 0, 0, 12, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    {6, -1, 0, -1, 10, -1, -1, -1, 24, -1, 0, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1},
    {2, -1, -1, 0, 20, -1, -1, -1, 25, 0, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1},
    {23, -1, -1, -1, 3, -1, -1, -1, 0, -1, 9, 11, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1},
    {24, -1, 23, 1, 17, -1, 3, -1, 10, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1},
    {25, -1, -1, -1, 8, -1, -1, -1, 7, 18, -1, -1, 0, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1},
    {13, 24, -1, -1, 0, -1, 8, -1, 6, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1},
    {7, 20, -1, 16, 22, 10, -1, -1, 23, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1},
    {11, -1, -1, -1, 19, -1, -1, -1, 13, -1, 3, 17, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1},
    {25, -1, 8, -1, 23, 18, -1, 14, 9, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0},
    {3, -1, -1, -1, 16, -1, -1, 2, 25, 5, -1, -1, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0},
};

static const int8_t k_base_1296_12[12][24] = {
    {40, -1, -1, -1, 22, -1, 49, 23, 43, -1, -1, -1, 1, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    {50, 1, -1, -1, 48, 35, -1, -1, 13, -1, 30, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    {39, 50, -1, -1, 4, -1, 2, -1, -1, -1, -1, 49, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1},
    {33, -1, -1, 38, 37, -1, -1, 4, 1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1},
    {45, -1, -1, -1, 0, 22, -1, -1, 20, 42, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1},
    {51, -1, -1, 48, 35, -1, -1, -1, 44, -1, 18, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1},
    {47, 11, -1, -1, -1, 17, -1, -1, 51, -1, -1, -1, 0, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1},
    {5, -1, 25, -1, 6, -1, 45, -1, 13, 40, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1},
    {33, -1, -1, 34, 24, -1, -1, -1, 23, -1, -1, 46, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1},
    {1, -1, 27, -1, 1, -1, -1, -1, 38, -1, 44, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1},
    {-1, 18, -1, -1, 23, -1, -1, 8, 0, 35, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0},
    {49, -1, 17, -1, 30, -1, -1, -1, 34, -1, -1, 19, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0},
};

static const int8_t k_base_1944_12[12][24] = {
    {57, -1, -1, -1, 50, -1, 11, -1, 50, -1, 79, -1, 1, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    {3, -1, 28, -1, 0, -1, -1, -1, 55, 7, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    {30, -1, -1, -1, 24, 37, -1, -1, 56, 14, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1},
    {62, 53, -1, -1, 53, -1, -1, 3, 35, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1},
    {40, -1, -1, 20, 66, -1, -1, 22, 28, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1},
    {0, -1, -1, -1, 8, -1, 42, -1, 50, -1, -1, 8, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1},
    {69, 79, 79, -1, -1, -1, 56, -1, 52, -1, -1, -1, 0, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1},
    {65, -1, -1, -1, 38, 57, -1, -1, 72, -1, 27, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1},
    {64, -1, -1, -1, 14, 52, -1, -1, 30, -1, -1, 32, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1},
    {-1, 45, -1, 70, 0, -1, -1, -1, 77, 9, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1},
    {2, 56, -1, 57, 35, -1, -1, -1, -1, -1, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0},
    {24, -1, 61, -1, 60, -1, -1, 27, 51, -1, -1, 16, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0},
};

static const int8_t *base_matrix(unsigned cw_len, unsigned *z_out)
{
    switch (cw_len) {
    case 648u:
        *z_out = 27u;
        return &k_base_648_12[0][0];
    case 1296u:
        *z_out = 54u;
        return &k_base_1296_12[0][0];
    case 1944u:
        *z_out = 81u;
        return &k_base_1944_12[0][0];
    default:
        return NULL;
    }
}

static unsigned ceil_div(unsigned value, unsigned divisor)
{
    return (value + divisor - 1u) / divisor;
}

int n3_ht_ldpc_params_r12(unsigned length_bytes,
                          unsigned n_dbps,
                          unsigned n_cbps,
                          unsigned m_stbc,
                          struct n3_ht_ldpc_params *params)
{
    if (!params || n_dbps == 0u || n_cbps == 0u ||
        (m_stbc != 1u && m_stbc != 2u) ||
        length_bytes > 4095u) {
        return N3_LDPC_BAD_ARGUMENT;
    }

    memset(params, 0, sizeof(*params));
    params->n_pld = 16u + length_bytes * 8u;
    params->n_sym =
        m_stbc * ceil_div(params->n_pld, n_dbps * m_stbc);
    params->n_avbits = params->n_sym * n_cbps;

    unsigned l_cw;
    unsigned n_cw;
    if (params->n_avbits <= 648u) {
        n_cw = 1u;
        l_cw = (2u * params->n_avbits >=
                2u * params->n_pld + 912u) ? 1296u : 648u;
    } else if (params->n_avbits <= 1296u) {
        n_cw = 1u;
        l_cw = (2u * params->n_avbits >=
                2u * params->n_pld + 1464u) ? 1944u : 1296u;
    } else if (params->n_avbits <= 1944u) {
        n_cw = 1u;
        l_cw = 1944u;
    } else if (params->n_avbits <= 2592u) {
        n_cw = 2u;
        l_cw = (2u * params->n_avbits >=
                2u * params->n_pld + 2916u) ? 1944u : 1296u;
    } else {
        n_cw = ceil_div(params->n_pld, 972u);
        l_cw = 1944u;
    }

    params->l_cw = l_cw;
    params->n_cw = n_cw;
    unsigned k_per_cw = l_cw / 2u;
    unsigned k_total = n_cw * k_per_cw;
    params->n_shrt =
        k_total > params->n_pld ? k_total - params->n_pld : 0u;
    unsigned parity_total = n_cw * (l_cw - k_per_cw);
    unsigned total_coded = n_cw * l_cw;
    params->n_punc =
        total_coded > params->n_avbits + params->n_shrt
            ? total_coded - params->n_avbits - params->n_shrt
            : 0u;

    bool excessive_puncture =
        (params->n_punc * 10u > parity_total &&
         params->n_shrt * 5u < params->n_punc * 6u) ||
        params->n_punc * 10u > parity_total * 3u;
    if (excessive_puncture) {
        params->extra_symbol = true;
        params->n_avbits += n_cbps * m_stbc;
        params->n_sym += m_stbc;
        params->n_punc =
            total_coded > params->n_avbits + params->n_shrt
                ? total_coded - params->n_avbits - params->n_shrt
                : 0u;
    }

    unsigned coded_without_shortening = n_cw * k_per_cw;
    params->n_rep =
        params->n_avbits >
                coded_without_shortening + params->n_pld
            ? params->n_avbits -
                  coded_without_shortening - params->n_pld
            : 0u;
    return N3_LDPC_OK;
}

static int16_t clamp_i16(int32_t value, int32_t limit)
{
    if (value > limit) return (int16_t)limit;
    if (value < -limit) return (int16_t)-limit;
    return (int16_t)value;
}

int n3_ldpc_encode_codeword_r12(const uint8_t *info_bits,
                                uint8_t *codeword,
                                unsigned cw_len)
{
    unsigned z = 0;
    const int8_t *base = base_matrix(cw_len, &z);
    if (!info_bits || !codeword || !base) return N3_LDPC_BAD_ARGUMENT;
    unsigned k_per_cw = cw_len / 2u;
    uint8_t x[12][81];
    uint8_t *parity = codeword + k_per_cw;
    memset(x, 0, sizeof(x));
    for (unsigned row = 0; row < 12u; ++row) {
        for (unsigned col = 0; col < 12u; ++col) {
            int shift = base[row * 24u + col];
            if (shift < 0) continue;
            for (unsigned j = 0; j < z; ++j) {
                x[row][j] ^=
                    info_bits[col * z + ((j + (unsigned)shift) % z)];
            }
        }
    }
    memcpy(codeword, info_bits, k_per_cw);
    for (unsigned j = 0; j < z; ++j) {
        uint8_t p0 = 0;
        for (unsigned row = 0; row < 12u; ++row) p0 ^= x[row][j];
        parity[j] = p0;
    }
    for (unsigned row = 1; row < 12u; ++row) {
        for (unsigned j = 0; j < z; ++j) {
            if (row == 1u) {
                parity[row * z + j] =
                    x[row - 1u][j] ^ parity[(j + 1u) % z];
            } else {
                uint8_t value = x[row - 1u][j] ^
                                parity[(row - 1u) * z + j];
                if (row == 7u) value ^= parity[j];
                parity[row * z + j] = value;
            }
        }
    }
    return N3_LDPC_OK;
}

#if defined(N3_PHY_NEON) && defined(__aarch64__)
#include "n3_phy_ldpc_neon.h"
#define N3_SOFT_NEON 1
#else
static bool parity_check(const struct n3_ldpc_workspace *workspace,
                         unsigned cw_len)
{
    unsigned z = 0;
    const int8_t *base = base_matrix(cw_len, &z);
    for (unsigned row = 0; row < 12u; ++row) {
        for (unsigned k = 0; k < z; ++k) {
            uint8_t parity = 0;
            for (unsigned col = 0; col < 24u; ++col) {
                int shift = base[row * 24u + col];
                if (shift < 0) continue;
                unsigned idx =
                    col * z + ((k + (unsigned)shift) % z);
                parity ^= workspace->lq[idx] < 0 ? 1u : 0u;
            }
            if (parity) return false;
        }
    }
    return true;
}
#endif

int n3_ldpc_decode_codeword_r12(const int8_t *llr_bit0,
                                unsigned cw_len,
                                unsigned max_iterations,
                                uint8_t *info_bits,
                                unsigned *info_len,
                                unsigned *iterations_used,
                                struct n3_ldpc_workspace *workspace)
{
    unsigned z = 0;
    const int8_t *base = base_matrix(cw_len, &z);
    if (!llr_bit0 || !base || !info_bits || !info_len || !workspace) {
        return N3_LDPC_BAD_ARGUMENT;
    }
    if (max_iterations == 0u) {
        max_iterations = N3_LDPC_MAX_ITERATIONS;
    }

#if defined(N3_PHY_NEON) && defined(__aarch64__)
    struct neon_plan plan __attribute__((aligned(64)));
    int rc = prepare_neon(&plan, base, z);
    if (rc != N3_LDPC_OK) return rc;
    return decode_plan(&plan, z, llr_bit0, max_iterations, info_bits,
                       info_len, iterations_used);
#else
    memset(workspace->lr, 0, sizeof(workspace->lr));
    for (unsigned i = 0; i < cw_len; ++i) {
        workspace->lq[i] = clamp_i16(llr_bit0[i], LDPC_CHK_MAX);
    }

    bool converged = false;
    unsigned iteration = 0;
    for (; iteration < max_iterations; ++iteration) {
        for (unsigned row = 0; row < 12u; ++row) {
            int16_t min1[N3_LDPC_MAX_Z];
            int16_t min2[N3_LDPC_MAX_Z];
            int16_t min_idx[N3_LDPC_MAX_Z];
            uint8_t signs[N3_LDPC_MAX_Z];
            for (unsigned k = 0; k < z; ++k) {
                min1[k] = LDPC_VAR_MAX;
                min2[k] = LDPC_VAR_MAX;
                min_idx[k] = -1;
                signs[k] = 0u;
            }

            for (unsigned col = 0; col < 24u; ++col) {
                int shift = base[row * 24u + col];
                if (shift < 0) continue;
                for (unsigned k = 0; k < z; ++k) {
                    unsigned idx =
                        col * z + ((k + (unsigned)shift) % z);
                    int16_t q = clamp_i16(
                        workspace->lq[idx] -
                            workspace->lr[row][idx],
                        LDPC_VAR_MAX);
                    if (q < 0) signs[k] ^= 1u;
                    int16_t magnitude = q < 0 ? (int16_t)-q : q;
                    if (magnitude < min1[k]) {
                        min2[k] = min1[k];
                        min1[k] = magnitude;
                        min_idx[k] = (int16_t)idx;
                    } else if (magnitude < min2[k]) {
                        min2[k] = magnitude;
                    }
                }
            }

            for (unsigned col = 0; col < 24u; ++col) {
                int shift = base[row * 24u + col];
                if (shift < 0) continue;
                for (unsigned k = 0; k < z; ++k) {
                    unsigned idx =
                        col * z + ((k + (unsigned)shift) % z);
                    int16_t q = clamp_i16(
                        workspace->lq[idx] -
                            workspace->lr[row][idx],
                        LDPC_VAR_MAX);
                    int16_t magnitude =
                        min_idx[k] == (int16_t)idx
                            ? min2[k]
                            : min1[k];
                    int16_t check = (int16_t)(
                        ((int32_t)magnitude * LDPC_SCALE_NUM + 8u) >> 4u);
                    if (check > LDPC_CHK_MAX) check = LDPC_CHK_MAX;
                    uint8_t sign = (uint8_t)(signs[k] ^ (q < 0 ? 1u : 0u));
                    if (sign) check = (int16_t)-check;
                    workspace->lr[row][idx] = (int8_t)check;
                    workspace->lq[idx] =
                        clamp_i16((int32_t)q + check, LDPC_VAR_MAX);
                }
            }
        }

        if (parity_check(workspace, cw_len)) {
            converged = true;
            iteration++;
            break;
        }
    }

    unsigned k_per_cw = cw_len / 2u;
    for (unsigned i = 0; i < k_per_cw; ++i) {
        info_bits[i] = workspace->lq[i] < 0 ? 1u : 0u;
    }
    *info_len = k_per_cw;
    if (iterations_used) *iterations_used = iteration;
    return converged ? N3_LDPC_OK : N3_LDPC_NOT_CONVERGED;
#endif
}

#ifdef N3_SOFT_NEON
/* Saturating negate maps -128 to +127. Every other input already
 * negates exactly into the variable-node range. Keep repetition at
 * this precision, before clipping the initial check metrics. */
static inline void negate_llr(int8_t *dst, const int8_t *src, unsigned count)
{
    unsigned i = 0;
    for (; i + 16 <= count; i += 16)
        vst1q_s8(dst + i, vqnegq_s8(vld1q_s8(src + i)));
    for (; i < count; ++i)
        dst[i] = (int8_t)clamp_i16(-src[i], LDPC_VAR_MAX);
}
#endif

int n3_ldpc_decode_data_r12(const int8_t *soft_input,
                            size_t soft_count,
                            const struct n3_ht_ldpc_params *params,
                            uint8_t *decoded_out,
                            size_t decoded_capacity,
                            unsigned *converged_codewords)
{
    if (converged_codewords) *converged_codewords = 0u;
    if (!soft_input || !params || !decoded_out ||
        params->n_cw == 0u ||
        (params->l_cw != 648u && params->l_cw != 1296u &&
         params->l_cw != 1944u) ||
        (params->n_rep && params->n_punc) ||
        soft_count < params->n_avbits ||
        decoded_capacity < params->n_pld) {
        return N3_LDPC_BAD_ARGUMENT;
    }
    const unsigned k_per_cw = params->l_cw / 2u;
    const uint64_t parity_bits = (uint64_t)params->n_cw * k_per_cw;
    if ((uint64_t)params->n_pld + params->n_shrt != parity_bits ||
        params->n_pld < params->n_cw || params->n_punc > parity_bits ||
        (uint64_t)params->n_pld + parity_bits - params->n_punc +
            params->n_rep != params->n_avbits) {
        return N3_LDPC_BAD_ARGUMENT;
    }

#ifdef N3_SOFT_NEON
    struct neon_plan plan __attribute__((aligned(64)));
    unsigned width = 0;
    const int8_t *base = base_matrix(params->l_cw, &width);
    if (!base || prepare_neon(&plan, base, width) != N3_LDPC_OK)
        return N3_LDPC_BAD_ARGUMENT;
#else
    /* The dedicated A55 thread has a fixed stack budget. Keep its working
     * set local, without a 27 KiB heap allocation for every radio packet. */
    struct n3_ldpc_workspace storage __attribute__((aligned(64)));
    struct n3_ldpc_workspace *workspace = &storage;
#endif

    unsigned shrt_per_cw = params->n_shrt / params->n_cw;
    unsigned shrt_extra = params->n_shrt % params->n_cw;
    unsigned punc_per_cw = params->n_punc / params->n_cw;
    unsigned punc_extra = params->n_punc % params->n_cw;
    unsigned rep_per_cw = params->n_rep / params->n_cw;
    unsigned rep_extra = params->n_rep % params->n_cw;

    size_t bit_offset = 0u;
    size_t out_offset = 0u;
    unsigned converged = 0u;
    int result = N3_LDPC_OK;
    int8_t full_llr[N3_LDPC_MAX_CW];
    uint8_t info_bits[N3_LDPC_MAX_CW];

    for (unsigned cw = 0; cw < params->n_cw; ++cw) {
        unsigned shrt = shrt_per_cw + (cw < shrt_extra ? 1u : 0u);
        unsigned punc = punc_per_cw + (cw < punc_extra ? 1u : 0u);
        unsigned rep = rep_per_cw + (cw < rep_extra ? 1u : 0u);
        unsigned info_len = k_per_cw - shrt;
        unsigned parity_len = k_per_cw - punc;

#ifdef N3_SOFT_NEON
        negate_llr(full_llr, soft_input + bit_offset, info_len);
#else
        for (unsigned i = 0; i < info_len; ++i) {
            full_llr[i] = (int8_t)clamp_i16(-soft_input[bit_offset + i], LDPC_VAR_MAX);
        }
#endif
        for (unsigned i = info_len; i < k_per_cw; ++i) {
            full_llr[i] = LDPC_CHK_MAX;
        }
#ifdef N3_SOFT_NEON
        negate_llr(full_llr + k_per_cw, soft_input + bit_offset + info_len, parity_len);
#else
        for (unsigned i = 0; i < parity_len; ++i) {
            full_llr[k_per_cw + i] = (int8_t)clamp_i16(
                -soft_input[bit_offset + info_len + i], LDPC_VAR_MAX);
        }
#endif
        for (unsigned i = parity_len; i < k_per_cw; ++i) {
            full_llr[k_per_cw + i] = 0;
        }
        bit_offset += info_len + parity_len;
        /* HT repetition appends the prefix of each transmitted codeword.
         * Combine both observations, skipping the shortened information
         * positions that were absent on air. */
        for (unsigned i = 0; i < rep; ++i) {
            const unsigned pos = i % (info_len + parity_len);
            const unsigned idx = pos < info_len ? pos : pos + shrt;
            full_llr[idx] = (int8_t)clamp_i16(
                (int)full_llr[idx] - soft_input[bit_offset + i], LDPC_VAR_MAX);
        }
        bit_offset += rep;

        unsigned decoded_info_len = 0u;
#ifdef N3_SOFT_NEON
        int rc = decode_plan(&plan, width, full_llr, N3_LDPC_MAX_ITERATIONS,
                             info_bits, &decoded_info_len, NULL);
#else
        int rc = n3_ldpc_decode_codeword_r12(
            full_llr,
            params->l_cw,
            N3_LDPC_MAX_ITERATIONS,
            info_bits,
            &decoded_info_len,
            NULL,
            workspace
        );
#endif
        if (rc != N3_LDPC_OK) {
            result = rc;
            break;
        }
        if (decoded_info_len < info_len ||
            out_offset + info_len > params->n_pld) {
            result = N3_LDPC_BAD_ARGUMENT;
            break;
        }
        memcpy(
            decoded_out + out_offset,
            info_bits,
            info_len
        );
        out_offset += info_len;
        converged++;
    }

    if (converged_codewords) *converged_codewords = converged;
    if (result == N3_LDPC_OK &&
        (out_offset != params->n_pld || bit_offset != params->n_avbits)) {
        return N3_LDPC_BAD_ARGUMENT;
    }
    return result;
}
