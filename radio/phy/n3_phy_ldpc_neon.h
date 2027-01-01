/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_PHY_LDPC_NEON_H
#define N3_PHY_LDPC_NEON_H

#include <arm_neon.h>

enum {
    LDPC_LANES = 16,
    LDPC_GROUPS = (N3_LDPC_MAX_Z + LDPC_LANES - 1) / LDPC_LANES,
    LDPC_ROW_EDGES = 8,
    LDPC_EDGE_BYTES = LDPC_GROUPS * LDPC_LANES
};

_Static_assert(LDPC_ROW_EDGES * LDPC_EDGE_BYTES <= N3_LDPC_MAX_CW,
               "row messages exceed workspace");
_Static_assert(LDPC_VAR_MAX == 127 && LDPC_CHK_MAX == 31 &&
               LDPC_SCALE_NUM == 13, "expected signed byte metrics");

struct neon_row {
    unsigned count;
    int8_t *read[LDPC_ROW_EDGES];
    int8_t *write[LDPC_ROW_EDGES];
    int8_t *check[LDPC_ROW_EDGES];
};

static inline unsigned group_offset(unsigned group, unsigned width)
{
    unsigned offset = group * LDPC_LANES;
    /* Overlap the last vector with its predecessor. Both compute the same
     * lanes, and no store crosses into the adjacent cyclic copy. */
    if (offset + LDPC_LANES > width) offset = width - LDPC_LANES;
    return offset;
}

static inline int8x16_t normalize_check(int8x16_t magnitude)
{
    const uint8x8_t scale = vdup_n_u8(LDPC_SCALE_NUM);
    uint8x16_t positive = vreinterpretq_u8_s8(magnitude);
    uint16x8_t low = vmull_u8(vget_low_u8(positive), scale);
    uint16x8_t high = vmull_high_u8(positive, vcombine_u8(scale, scale));
    uint8x16_t rounded = vrshrn_high_n_u16(vrshrn_n_u16(low, 4), high, 4);
    return vminq_s8(vreinterpretq_s8_u8(rounded), vdupq_n_s8(LDPC_CHK_MAX));
}

__attribute__((always_inline))
static inline void update_row(const struct neon_row *row, unsigned width,
                              int8_t *restrict messages, bool initial)
{
    int8x16_t residual[LDPC_ROW_EDGES][LDPC_GROUPS];
    int8x16_t first[LDPC_GROUPS], second[LDPC_GROUPS], signs[LDPC_GROUPS];
    const unsigned groups = (width + LDPC_LANES - 1) / LDPC_LANES;
    for (unsigned group = 0; group < groups; ++group) {
        first[group] = second[group] = vdupq_n_s8(LDPC_VAR_MAX);
        signs[group] = vdupq_n_s8(0);
    }
    for (unsigned edge = 0; edge < row->count; ++edge) {
        const int8_t *belief = row->read[edge];
        const int8_t *previous = messages + LDPC_EDGE_BYTES * edge;
        for (unsigned group = 0; group < groups; ++group) {
            unsigned offset = group_offset(group, width);
            int8x16_t value = vld1q_s8(belief + offset);
            if (!initial) {
                value = vqsubq_s8(value, vld1q_s8(previous + offset));
                value = vmaxq_s8(value, vdupq_n_s8(-LDPC_VAR_MAX));
            }
            residual[edge][group] = value;
            signs[group] = veorq_s8(signs[group], value);
            int8x16_t magnitude = vabsq_s8(value);
            second[group] = vminq_s8(second[group], vmaxq_s8(first[group], magnitude));
            first[group] = vminq_s8(first[group], magnitude);
        }
    }
    int8x16_t scaled_first[LDPC_GROUPS];
    for (unsigned group = 0; group < groups; ++group) {
        scaled_first[group] = normalize_check(first[group]);
        second[group] = normalize_check(second[group]);
    }
    for (unsigned edge = 0; edge < row->count; ++edge) {
        int8_t *restrict destination = row->write[edge];
        int8_t *next = messages + LDPC_EDGE_BYTES * edge;
        /* Keep the independent SIMD groups visible to the in-order
         * A55 scheduler before issuing the overlapping cyclic stores. */
        int8x16_t checks[LDPC_GROUPS], updates[LDPC_GROUPS];
        for (unsigned group = 0; group < groups; ++group) {
            int8x16_t value = residual[edge][group];
            int8x16_t check = vbslq_s8(vceqq_s8(vabsq_s8(value), first[group]),
                                        second[group], scaled_first[group]);
            uint8x16_t negative = vcltzq_s8(veorq_s8(signs[group], value));
            check = vbslq_s8(negative, vnegq_s8(check), check);
            checks[group] = check;
            updates[group] = vmaxq_s8(vqaddq_s8(value, check), vdupq_n_s8(-LDPC_VAR_MAX));
        }
        for (unsigned group = 0; group < groups; ++group) {
            unsigned offset = group_offset(group, width);
            vst1q_s8(next + offset, checks[group]);
            int8x16_t updated = updates[group];
            vst1q_s8(destination + offset, updated);
            vst1q_s8(destination + width + offset, updated);
        }
    }
}

static inline bool parity_neon(const struct neon_row *rows, unsigned width)
{
    for (unsigned layer = 0; layer < N3_LDPC_BASE_ROWS; ++layer) {
        const struct neon_row *row = rows + layer;
        int8x16_t failed = vdupq_n_s8(0);
        for (unsigned end = width;; end -= LDPC_LANES) {
            unsigned offset = end > LDPC_LANES ? end - LDPC_LANES : 0;
            int8x16_t parity = vdupq_n_s8(0);
            for (unsigned edge = 0; edge < row->count; ++edge) {
                const int8_t *belief = row->check[edge];
                parity = veorq_s8(parity, vld1q_s8(belief + offset));
            }
            failed = vorrq_s8(failed, parity);
            if (!offset) break;
        }
        if (vminvq_s8(failed) < 0) return false;
    }
    return true;
}

/* One HT packet uses one base matrix for all its codewords. The pending
 * messages occupy row->count blocks of up to LDPC_EDGE_BYTES each.
 * Row pointers refer to this worker's own columns. Do not copy a plan. */
struct neon_plan {
    int8_t beliefs[24][3 * LDPC_EDGE_BYTES];
    int8_t messages[N3_LDPC_BASE_ROWS][LDPC_ROW_EDGES * LDPC_EDGE_BYTES];
    struct neon_row rows[N3_LDPC_BASE_ROWS];
};

static int prepare_neon(struct neon_plan *plan, const int8_t *base, unsigned width)
{
    /* After writing shift s, [s, s + 2*width) holds the new column
     * twice. Precompute the rotations used by the next reader, parity
     * check and next pass, including the wrap from the final layer. */
    unsigned last[24] = {0}, prior[24];
    for (unsigned layer = 0; layer < N3_LDPC_BASE_ROWS; ++layer)
        for (unsigned column = 0; column < 24; ++column) {
            int shift = base[layer * 24 + column];
            if (shift >= 0) last[column] = (unsigned)shift;
        }
    memcpy(prior, last, sizeof prior);
    for (unsigned layer = 0; layer < N3_LDPC_BASE_ROWS; ++layer) {
        struct neon_row *row = plan->rows + layer;
        row->count = 0;
        for (unsigned column = 0; column < 24; ++column) {
            int shift = base[layer * 24 + column];
            if (shift < 0) continue;
            if (row->count == LDPC_ROW_EDGES || (unsigned)shift >= width)
                return N3_LDPC_BAD_ARGUMENT;
            unsigned edge = row->count++;
            int8_t *dst = plan->beliefs[column] + shift;
            row->write[edge] = dst;
            row->read[edge] = dst + ((unsigned)shift < prior[column] ? width : 0);
            row->check[edge] = dst + ((unsigned)shift < last[column] ? width : 0);
            prior[column] = (unsigned)shift;
        }
    }
    return N3_LDPC_OK;
}

__attribute__((always_inline))
static inline int decode_prepared(struct neon_plan *plan, unsigned width,
                                  const int8_t *input, unsigned max_iterations,
                                  uint8_t *info_bits, unsigned *info_len,
                                  unsigned *iterations_used)
{
    const unsigned groups = (width + LDPC_LANES - 1) / LDPC_LANES;
    for (unsigned column = 0; column < 24; ++column) {
        for (unsigned group = 0; group < groups; ++group) {
            unsigned offset = group_offset(group, width);
            int8x16_t value = vld1q_s8(input + column * width + offset);
            value = vminq_s8(value, vdupq_n_s8(LDPC_CHK_MAX));
            value = vmaxq_s8(value, vdupq_n_s8(-LDPC_CHK_MAX));
            int8_t *dst = plan->beliefs[column] + offset;
            vst1q_s8(dst, value);
            vst1q_s8(dst + width, value);
            vst1q_s8(dst + 2 * width, value);
        }
    }

    /* Previous messages are identically zero on pass one. All beliefs
     * are already within [-127,127], including earlier layer updates.
     * Write every active lane before any later pass can read it. */
    for (unsigned layer = 0; layer < N3_LDPC_BASE_ROWS; ++layer)
        update_row(plan->rows + layer, width, plan->messages[layer], true);
    unsigned used = 1;
    bool converged = parity_neon(plan->rows, width);
    while (!converged && used < max_iterations) {
        ++used;
        for (unsigned layer = 0; layer < N3_LDPC_BASE_ROWS; ++layer)
            update_row(plan->rows + layer, width, plan->messages[layer], false);
        converged = parity_neon(plan->rows, width);
    }
    for (unsigned column = 0; column < 12; ++column) {
        for (unsigned group = 0; group < groups; ++group) {
            unsigned offset = group_offset(group, width);
            int8x16_t v = vld1q_s8(plan->beliefs[column] + width + offset);
            vst1q_u8(info_bits + column * width + offset,
                     vshrq_n_u8(vreinterpretq_u8_s8(v), 7));
        }
    }
    *info_len = width * 12;
    if (iterations_used) *iterations_used = used;
    return converged ? N3_LDPC_OK : N3_LDPC_NOT_CONVERGED;
}

static int decode_plan(struct neon_plan *plan, unsigned width,
                       const int8_t *input, unsigned max_iterations,
                       uint8_t *info_bits, unsigned *info_len,
                       unsigned *iterations_used)
{
    switch (width) {
    case 81: return decode_prepared(plan, 81, input, max_iterations, info_bits, info_len, iterations_used);
    case 54: return decode_prepared(plan, 54, input, max_iterations, info_bits, info_len, iterations_used);
    case 27: return decode_prepared(plan, 27, input, max_iterations, info_bits, info_len, iterations_used);
    default: return N3_LDPC_BAD_ARGUMENT;
    }
}
#endif /* N3_PHY_LDPC_NEON_H */
