/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * IEEE 802.11n HT-LDPC reference decoder.
 *
 * The first implementation covers the three rate-1/2 mother codes used by the
 * OpenIPC/PixelPilot default profile (MCS1).  The 12 base parity-check matrices
 * in the corresponding source file are Annex F data, cross-checked against
 * wifi-ldpc-codec and wifi7-eht-waveform-generator (both MIT).
 */
#ifndef N3_PHY_LDPC_H
#define N3_PHY_LDPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define N3_LDPC_MAX_CW 1944u
#define N3_LDPC_MAX_Z 81u
#define N3_LDPC_BASE_ROWS 12u
#ifndef N3_LDPC_MAX_ITERATIONS
#define N3_LDPC_MAX_ITERATIONS 30u
#endif

enum n3_ldpc_result {
    N3_LDPC_OK = 0,
    N3_LDPC_BAD_ARGUMENT = -1,
    N3_LDPC_UNSUPPORTED = -2,
    N3_LDPC_NO_MEMORY = -3,
    N3_LDPC_NOT_CONVERGED = -4
};

struct n3_ht_ldpc_params {
    unsigned l_cw;
    unsigned n_cw;
    unsigned n_shrt;
    unsigned n_punc;
    unsigned n_rep;
    unsigned n_sym;
    unsigned n_avbits;
    unsigned n_pld;
    bool extra_symbol;
};

struct n3_ldpc_workspace {
    int16_t lq[N3_LDPC_MAX_CW];
    int8_t lr[N3_LDPC_BASE_ROWS][N3_LDPC_MAX_CW];
};

/*
 * Compute HT-LDPC framing parameters for rate 1/2, including the exact
 * codeword-length selection, shortening, puncturing, repetition and STBC-aware
 * extra-symbol rules.  n_dbps/n_cbps are the MCS table values for one spatial
 * stream; m_stbc is 1 for no STBC and 2 for 1-SS STBC1.
 */
int n3_ht_ldpc_params_r12(unsigned length_bytes,
                          unsigned n_dbps,
                          unsigned n_cbps,
                          unsigned m_stbc,
                          struct n3_ht_ldpc_params *params);

/*
 * Encode one systematic rate-1/2 codeword from K information bits to N bits.
 * Its primary purpose is the standards KAT and synthetic-vector generation.
 */
int n3_ldpc_encode_codeword_r12(const uint8_t *info_bits,
                                uint8_t *codeword,
                                unsigned cw_len);

/*
 * Decode one rate-1/2 codeword using layered normalized min-sum.
 * llr_bit0 uses positive values for bit 0.  The output is the systematic
 * information prefix of length cw_len/2.
 */
int n3_ldpc_decode_codeword_r12(const int8_t *llr_bit0,
                                unsigned cw_len,
                                unsigned max_iterations,
                                uint8_t *info_bits,
                                unsigned *info_len,
                                unsigned *iterations_used,
                                struct n3_ldpc_workspace *workspace);

/*
 * Decode the complete HT DATA payload for one rate-1/2 frame.
 * soft_input uses the n3_demap_q12 convention (positive = bit 1) and contains
 * params->n_avbits soft bits in transmitted order.  decoded_out receives
 * exactly params->n_pld bits (SERVICE + PSDU).
 */
int n3_ldpc_decode_data_r12(const int8_t *soft_input,
                            size_t soft_count,
                            const struct n3_ht_ldpc_params *params,
                            uint8_t *decoded_out,
                            size_t decoded_capacity,
                            unsigned *converged_codewords);

#ifdef __cplusplus
}
#endif

#endif /* N3_PHY_LDPC_H */
