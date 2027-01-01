/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_PHY_FFT64_NEON_H
#define N3_PHY_FFT64_NEON_H

#include "n3_phy_fft64.h"
#include <arm_neon.h>
#include <pthread.h>

struct ofdm_vector {
    float32x4_t real;
    float32x4_t imag;
};

struct ofdm_bins {
    float real[64];
    float imag[64];
};

static struct ofdm_vector twiddle64[4][4];
static struct ofdm_vector twiddle16[4];
static pthread_once_t twiddles_ready = PTHREAD_ONCE_INIT;

static struct ofdm_vector vector_phases(double increment, unsigned base)
{
    float real[4], imag[4];
    for (unsigned lane = 0; lane < 4; ++lane) {
        struct cpx unit = cpx_unit(increment * (base + lane));
        real[lane] = unit.re;
        imag[lane] = unit.im;
    }
    return (struct ofdm_vector){vld1q_f32(real), vld1q_f32(imag)};
}

static void prepare_twiddles(void)
{
    for (unsigned branch = 1; branch < 4; ++branch) {
        for (unsigned group = 0; group < 4; ++group)
            twiddle64[branch][group] = vector_phases(-2 * M_PI * branch / 64, 4 * group);
        twiddle16[branch] = vector_phases(-2 * M_PI * branch / 16, 0);
    }
}

static inline struct ofdm_vector complex_product(struct ofdm_vector left,
                                                 struct ofdm_vector right)
{
    return (struct ofdm_vector){
        vfmsq_f32(vmulq_f32(left.real, right.real), left.imag, right.imag),
        vfmaq_f32(vmulq_f32(left.real, right.imag), left.imag, right.real)
    };
}

static inline struct ofdm_vector vector_sum(struct ofdm_vector left,
                                             struct ofdm_vector right)
{
    return (struct ofdm_vector){vaddq_f32(left.real, right.real),
                                vaddq_f32(left.imag, right.imag)};
}

static inline struct ofdm_vector vector_difference(struct ofdm_vector left,
                                                    struct ofdm_vector right)
{
    return (struct ofdm_vector){vsubq_f32(left.real, right.real),
                                vsubq_f32(left.imag, right.imag)};
}

static inline void radix_four(struct ofdm_vector values[4])
{
    struct ofdm_vector even = vector_sum(values[0], values[2]);
    struct ofdm_vector odd = vector_sum(values[1], values[3]);
    struct ofdm_vector even_diff = vector_difference(values[0], values[2]);
    struct ofdm_vector odd_diff = vector_difference(values[1], values[3]);
    struct ofdm_vector rotated = {odd_diff.imag, vnegq_f32(odd_diff.real)};
    values[0] = vector_sum(even, odd);
    values[1] = vector_sum(even_diff, rotated);
    values[2] = vector_difference(even, odd);
    values[3] = vector_difference(even_diff, rotated);
}

static inline void transpose_lanes(float32x4_t *first, float32x4_t *second,
                                   float32x4_t *third, float32x4_t *fourth)
{
    float32x4x2_t even = vtrnq_f32(*first, *second);
    float32x4x2_t odd = vtrnq_f32(*third, *fourth);
    *first = vcombine_f32(vget_low_f32(even.val[0]), vget_low_f32(odd.val[0]));
    *second = vcombine_f32(vget_low_f32(even.val[1]), vget_low_f32(odd.val[1]));
    *third = vcombine_f32(vget_high_f32(even.val[0]), vget_high_f32(odd.val[0]));
    *fourth = vcombine_f32(vget_high_f32(even.val[1]), vget_high_f32(odd.val[1]));
}

static void fft_rotated(const int16_t *iq, const struct ofdm_vector carrier[16],
                        struct ofdm_bins *output)
{
    struct ofdm_vector stage[4][4];
    for (unsigned group = 0; group < 4; ++group) {
        struct ofdm_vector values[4];
        for (unsigned branch = 0; branch < 4; ++branch) {
            unsigned index = 4 * branch + group;
            int16x4x2_t pair = vld2_s16(iq + 8 * index);
            struct ofdm_vector raw = {
                vcvtq_f32_s32(vmovl_s16(pair.val[0])),
                vcvtq_f32_s32(vmovl_s16(pair.val[1]))
            };
            values[branch] = complex_product(raw, carrier[index]);
        }
        radix_four(values);
        stage[0][group] = values[0];
        for (unsigned branch = 1; branch < 4; ++branch)
            stage[branch][group] = complex_product(values[branch], twiddle64[branch][group]);
    }
    for (unsigned branch = 0; branch < 4; ++branch) {
        radix_four(stage[branch]);
        for (unsigned group = 1; group < 4; ++group)
            stage[branch][group] = complex_product(stage[branch][group], twiddle16[group]);
    }
    for (unsigned group = 0; group < 4; ++group) {
        struct ofdm_vector values[4];
        for (unsigned branch = 0; branch < 4; ++branch)
            values[branch] = stage[branch][group];
        transpose_lanes(&values[0].real, &values[1].real, &values[2].real, &values[3].real);
        transpose_lanes(&values[0].imag, &values[1].imag, &values[2].imag, &values[3].imag);
        radix_four(values);
        for (unsigned branch = 0; branch < 4; ++branch) {
            unsigned index = 16 * branch + 4 * group;
            vst1q_f32(output->real + index, values[branch].real);
            vst1q_f32(output->imag + index, values[branch].imag);
        }
    }
}

static void prepare_carrier(double cfo, struct ofdm_vector carrier[16])
{
    carrier[0] = vector_phases(cfo, 0);
    struct cpx step = cpx_unit(4 * cfo);
    struct ofdm_vector rotation = {vdupq_n_f32(step.re), vdupq_n_f32(step.im)};
    for (unsigned index = 1; index < 16; ++index)
        carrier[index] = complex_product(carrier[index - 1], rotation);
}

#endif
