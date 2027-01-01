/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_PHY_FFT64_H
#define N3_PHY_FFT64_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

struct cpx {
    float re;
    float im;
};

static const uint8_t k_legacy_polarity[127] = {
    1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 1, 1, 0, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 0, 0, 1,
    1, 1, 0, 1, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1,
    0, 0, 1, 1, 0, 0, 1, 0, 1, 0, 1, 1, 0, 0, 0, 1, 1, 0, 0,
    0, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1, 0, 1, 0, 1, 0, 1, 0, 0,
    0, 0, 0, 1, 0, 1, 1, 0, 1, 0, 1, 1, 1, 0, 0, 1, 0, 0, 0,
    1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
};

static inline struct cpx cpx_add(struct cpx a, struct cpx b)
{
    return (struct cpx){a.re + b.re, a.im + b.im};
}
#ifndef N3_PHY_FIXED_DSP
static inline struct cpx cpx_sub(struct cpx a, struct cpx b)
{
    return (struct cpx){a.re - b.re, a.im - b.im};
}
#endif

static inline struct cpx cpx_mul(struct cpx a, struct cpx b)
{
    return (struct cpx){
        a.re * b.re - a.im * b.im,
        a.re * b.im + a.im * b.re,
    };
}

static inline struct cpx cpx_scale(struct cpx a, float scale)
{
    return (struct cpx){a.re * scale, a.im * scale};
}

static inline struct cpx cpx_conj(struct cpx a)
{
    return (struct cpx){a.re, -a.im};
}

static inline float cpx_abs2(struct cpx a)
{
    return a.re * a.re + a.im * a.im;
}

static inline struct cpx cpx_unit(double rad)
{
    return (struct cpx){(float)cos(rad), (float)sin(rad)};
}

static inline int8_t bin_sign(uint8_t code)
{
    return code ? 1 : -1;
}

static inline int8_t ref_sign(int8_t value)
{
    return value < 0 ? -1 : 1;
}

static inline struct cpx read_iq(const int16_t *iq, size_t sample)
{
    return (struct cpx){(float)iq[2u * sample], (float)iq[2u * sample + 1u]};
}

#ifndef N3_PHY_FIXED_DSP
static inline void fft64_float(struct cpx x[64])
{
    unsigned j = 0;
    for (unsigned i = 1; i < 64; ++i) {
        unsigned bit = 32;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            struct cpx t = x[i];
            x[i] = x[j];
            x[j] = t;
        }
    }

    for (unsigned len = 2; len <= 64; len <<= 1) {
        double angle = -2.0 * M_PI / (double)len;
        for (unsigned base = 0; base < 64; base += len) {
            for (unsigned k = 0; k < len / 2; ++k) {
                struct cpx w = cpx_unit(angle * (double)k);
                struct cpx a = x[base + k];
                struct cpx b = cpx_mul(x[base + k + len / 2], w);
                x[base + k] = cpx_add(a, b);
                x[base + k + len / 2] = cpx_sub(a, b);
            }
        }
    }
}
#endif

#endif
