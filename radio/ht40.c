/* SPDX-License-Identifier: GPL-3.0-or-later */
/* HT-mixed MCS1, long GI, 2x1 STBC, LDPC. Each branch of the N3 shares
 * one sampling clock and receives 57 occupied tones of the same packet.
 * The sub-band rotations (including the projection weight) are constant
 * over an MPDU and are estimated by the two HT-LTFs on each tone. */
#include "ht40.h"
#include <string.h>
#include "n3_phy_fft64.h"
#if defined(N3_PHY_NEON) && defined(__aarch64__)
#include "n3_phy_fft64_neon.h"
#define WIDE_NEON 1
#endif

struct wide_rx {
    int16_t iq[2][4 * HT40_MAX_WORDS];
    double correction;
#if defined(N3_PHY_NEON) && defined(__aarch64__)
    struct ofdm_vector carrier[16];
#else
    struct cpx carrier[64];
#endif
};

#ifdef WIDE_NEON
/* The upper nibble and the sign-extended lower nibble are the two
 * signed Q4 projections. U+V needs the same one-count bias as below. */
static inline void split16(int8x16_t bytes, int8x16_t *sum, int8x16_t *diff)
{
    int8x16_t u = vshrq_n_s8(bytes, 4);
    int8x16_t v = vshrq_n_s8(vshlq_n_s8(bytes, 4), 4);
    *sum = vaddq_s8(vshlq_n_s8(vaddq_s8(u, v), 1), vdupq_n_s8(1));
    *diff = vshlq_n_s8(vsubq_s8(u, v), 1);
}

static inline void store16(int16_t *dest, int8x16_t i, int8x16_t q, int sign)
{
    int16x8x2_t lo = {{vmovl_s8(vget_low_s8(i)), vmulq_n_s16(vmovl_s8(vget_low_s8(q)), sign)}};
    int16x8x2_t hi = {{vmovl_high_s8(i), vmulq_n_s16(vmovl_high_s8(q), sign)}};
    vst2q_s16(dest, lo);
    vst2q_s16(dest + 16, hi);
}
#else
static inline int centered(unsigned x)
{
    return 2 * (int)((x & 15) ^ 8) - 15;
}
#endif

/* CEVA groups two vectors of 16 samples into alternate bytes. Undo
 * U=(A+wB)/2 and V=(A-wB)/2. Never mix distinct HT40 data carriers. */
static void unpack(struct wide_rx *r, const uint32_t *src, unsigned words, int sign)
{
#ifdef WIDE_NEON
    /* ht40_words always includes an even number of symbols. */
    for (unsigned j = 0; j < words; j += 16) {
        int8x16x4_t bytes = vld4q_s8((const int8_t *)(src + j));
        for (unsigned lane = 0; lane < 2; ++lane) {
            int8x16_t ai, aq, bi, bq;
            split16(bytes.val[lane], &ai, &bi);
            split16(bytes.val[lane + 2], &aq, &bq);
            unsigned at = 4 * j + lane * 32;
            store16(r->iq[0] + at, ai, aq, sign);
            store16(r->iq[1] + at, bi, bq, sign);
        }
    }
#else
    for (unsigned t = 0; t < 2 * words; ++t) {
        uint32_t x = src[(t / 32) * 16 + t % 16] >> (t & 16 ? 8 : 0);
        int ui = centered(x >> 4), vi = centered(x);
        int uq = centered(x >> 20), vq = centered(x >> 16);
        /* A Q5 rounded value discards one bit per projection. The
         * half-step correction adds exactly one count to A, none to B. */
        r->iq[0][2*t] = ui + vi - 1;
        r->iq[0][2*t+1] = (uq + vq - 1) * sign;
        r->iq[1][2*t] = ui - vi;
        r->iq[1][2*t+1] = (uq - vq) * sign;
    }
#endif
}

static struct cpx correlate(const struct wide_rx *r, unsigned start, unsigned n, unsigned lag)
{
    /* Max 2 x 112 products of signed values bounded by 31. Accumulate
     * as integers so the compiler can reduce several lanes together. */
    int re = 0, im = 0;
    for (unsigned lane = 0; lane < 2; ++lane) {
        const int16_t *p = r->iq[lane] + 2 * start, *q = p + 2 * lag;
        for (unsigned i = 0; i < 2 * n; i += 2) {
            re += p[i] * q[i] + p[i+1] * q[i+1];
            im += p[i+1] * q[i] - p[i] * q[i+1];
        }
    }
    return (struct cpx){re, im};
}

static int prepare(struct wide_rx *r, unsigned symbols)
{
    struct cpx short_repeat = correlate(r, 24, 112, 16);
    struct cpx long_repeat = correlate(r, 188, 64, 64);
    /* Average the cyclic prefixes too. A single noisy L-LTF is a poor
     * estimate of the residual phase across a 96-symbol payload. */
    for (unsigned n = 0; n < symbols + 2; ++n)
        long_repeat = cpx_add(long_repeat, correlate(r, 646 + 80*n, 8, 64));
    double coarse = atan2(short_repeat.im, short_repeat.re) / 16;
    struct cpx fine = cpx_mul(long_repeat, cpx_unit(-64 * coarse));
    r->correction = coarse + atan2(fine.im, fine.re) / 64;
#if defined(N3_PHY_NEON) && defined(__aarch64__)
    if (pthread_once(&twiddles_ready, prepare_twiddles)) return 0;
    prepare_carrier(r->correction, r->carrier);
#else
    for (unsigned i = 0; i < 64; ++i) r->carrier[i] = cpx_unit(i * r->correction);
#endif
    return 1;
}

/* Output ordered by physical subcarrier, -58..-2 then +2..+58. */
static void symbol(const struct wide_rx *r, unsigned index, struct cpx out[114])
{
    /* Start two samples inside the guard to absorb early multipath. */
    unsigned at = 654 + 80 * index;
    struct cpx rot = cpx_unit((at - 654) * r->correction);
    for (unsigned lane = 0; lane < 2; ++lane) {
        const int16_t *iq = r->iq[lane] + 2*at;
#if defined(N3_PHY_NEON) && defined(__aarch64__)
        struct ofdm_bins freq;
        fft_rotated(iq, r->carrier, &freq);
#else
        struct cpx freq[64];
        for (unsigned i = 0; i < 64; ++i)
            freq[i] = cpx_mul(read_iq(iq, i), r->carrier[i]);
        fft64_float(freq);
#endif
        for (unsigned k = 0; k < 57; ++k) {
            unsigned bin = (k - (lane ? 30 : 26)) & 63;
#if defined(N3_PHY_NEON) && defined(__aarch64__)
            struct cpx value = {freq.real[bin], freq.imag[bin]};
#else
            struct cpx value = freq[bin];
#endif
            out[57 * lane + k] = cpx_mul(value, rot);
        }
    }
}

static const unsigned pilots[6] = {5, 33, 47, 66, 80, 108};
static struct cpx correction(const struct cpx a[114], const struct cpx b[114],
                    const struct cpx y[114], unsigned n, unsigned side)
{
    /* IEEE 802.11-2012 table 20-20. Pilots have their own space-time
     * sequences. Alamouti combining is only defined for the data. */
    static const int8_t p[2][6] = {{1, 1, -1, -1, -1, -1}, {1, 1, 1, -1, 1, 1}};
    struct cpx sum = {0};
    for (unsigned i = 3 * side; i < 3 * side + 3; ++i) {
        unsigned k = pilots[i], j = (n + i) % 6;
        struct cpx ref = cpx_add(cpx_scale(a[k], p[0][j]), cpx_scale(b[k], p[1][j]));
        sum = cpx_add(sum, cpx_mul(ref, cpx_conj(y[k])));
    }
    return cpx_scale(sum, bin_sign(k_legacy_polarity[(n + 3) % 127]));
}

static inline int8_t metric(float x)
{
    return (int8_t)lrintf(fminf(24, fmaxf(-24, x)));
}

/* The finite RXDFE and rate-conversion filters pass some energy from
 * the adjacent 20 MHz segment. Its image folds onto the same FFT bin
 * in the other branch. Estimate adjacent-segment coupling from independent data tones,
 * excluding the training symbols, then subtract it from training too. */
static void suppress_image(struct cpx z[][114], unsigned n)
{
    if (n < 14) return;
    for (unsigned side = 0; side < 2; ++side) {
        unsigned k = side ? 96 : 0, ref = side ? 35 : 61;
        struct cpx alpha[18] = {{0}};
        float power[18] = {0};
        /* Scan complete, contiguous strips. A tone-by-tone scan would
         * re-read a 90 KiB FFT matrix 36 times on the A55. */
        for (unsigned t = 2; t < n + 2; ++t) {
            for (unsigned i = 0; i < 18; ++i) {
                struct cpx v = z[t][ref+i];
                alpha[i] = cpx_add(alpha[i], cpx_mul(z[t][k+i], cpx_conj(v)));
                power[i] += cpx_abs2(v);
            }
        }
        for (unsigned i = 0; i < 18; ++i)
            alpha[i] = cpx_scale(alpha[i], 1 / fmaxf(power[i], 1));
        for (unsigned t = 0; t < n + 2; ++t)
            for (unsigned i = 0; i < 18; ++i)
                z[t][k+i] = cpx_sub(z[t][k+i], cpx_mul(alpha[i], z[t][ref+i]));
    }
}

/* The short-training correlation may lock four samples earlier when
 * the second antenna gets stronger. Estimate the actual fractional FFT
 * window offset from adjacent training tones. The STS cyclic shift
 * contributes eight samples to B only. Skip both weak band edges. */
static float training_offset(const struct cpx a[114], const struct cpx b[114])
{
    struct cpx ca = {0}, cb = {0};
    for (unsigned side = 0; side < 2; ++side) {
        for (unsigned i = 10; i < 48; ++i) {
            unsigned k = 57 * side + i;
            ca = cpx_add(ca, cpx_mul(a[k], cpx_conj(a[k-1])));
            cb = cpx_add(cb, cpx_mul(b[k], cpx_conj(b[k-1])));
        }
    }
    struct cpx c = cpx_add(ca, cpx_mul(cb, cpx_unit(-2 * M_PI * 8 / 64)));
    return cpx_abs2(c) < 1 ? -2 : atan2f(c.im, c.re) * (float)(64 / (2 * M_PI));
}

/* Average neighboring tones after removing their deterministic phase
 * slope. Never average across the 40 MHz center or between antennas. */
static void smooth(struct cpx h[114], float advance)
{
    struct cpx phase[57], step = cpx_unit(-2 * M_PI * advance / 64);
    phase[0] = (struct cpx){1, 0};
    for (unsigned i = 1; i < 57; ++i) phase[i] = cpx_mul(phase[i-1], step);
    for (unsigned side = 0; side < 2; ++side) {
        struct cpx prefix[58] = {{0}};
        struct cpx *c = h + 57 * side;
        for (unsigned i = 0; i < 57; ++i)
            prefix[i+1] = cpx_add(prefix[i], cpx_mul(c[i], phase[i]));
        for (unsigned i = 0; i < 57; ++i) {
            unsigned first = i > 6 ? i - 6 : 0, end = i < 51 ? i + 7 : 57;
            struct cpx sum = cpx_sub(prefix[end], prefix[first]);
            c[i] = cpx_scale(cpx_mul(sum, cpx_conj(phase[i])), 1.0f / (end - first));
        }
    }
}

static int demap(struct wide_rx *r, unsigned n_sym, int8_t *llr)
{
    /* Both halves contain the 53 legacy tones with +1 at their DC.
     * The eight central HT tones straddle the gap at -1,0,+1. */
    static const int8_t lts[53] = {
        1,1,-1,-1,1,1,-1,1,-1,1,1,1,1,1,1,-1,-1,1,1,-1,1,-1,1,1,1,1,
        1,1,-1,-1,1,1,-1,1,-1,1,-1,-1,-1,-1,-1,1,1,-1,-1,1,-1,1,-1,1,1,1,1
    };
    static const int8_t inner[8] = {-1,-1,-1,1,-1,1,1,-1};
    struct cpx a[114], b[114], z[HT40_MAX_SYMBOLS+2][114];
    for (unsigned n = 0; n < n_sym + 2; ++n) symbol(r, n, z[n]);
    suppress_image(z, n_sym);
    for (unsigned k = 0; k < 114; ++k) {
        float sign = 0.5f * (k < 53 ? lts[k] : k < 61 ? inner[k-53] : lts[k-61]);
        a[k] = cpx_scale(cpx_sub(z[0][k], z[1][k]), sign);
        b[k] = cpx_scale(cpx_add(z[0][k], z[1][k]), sign);
    }
    float offset = training_offset(a, b);
    smooth(a, offset);
    smooth(b, 8 + offset);  /* -400 ns cyclic shift on the second STS */
    float h[114], power = 0;
    for (unsigned k = 0; k < 114; ++k) {
        h[k] = cpx_abs2(a[k]) + cpx_abs2(b[k]);
        power += h[k];
    }
    if (power < 1) return 0;
    float mean = power / 114;
    /* Each half has its own mixer. Allow separate residual phase, and
     * give stronger pilot observations more say in the 7-symbol mean. */
    for (unsigned side = 0; side < 2; ++side) {
        struct cpx phase[HT40_MAX_SYMBOLS+1] = {{0}};
        for (unsigned n = 0; n < n_sym; ++n)
            phase[n+1] = cpx_add(phase[n], correction(a, b, z[n+2], n, side));
        for (unsigned n = 0; n < n_sym; ++n) {
            struct cpx rot = cpx_sub(phase[n+4 < n_sym ? n+4 : n_sym], phase[n>3 ? n-3 : 0]);
            rot = cpx_scale(rot, 1 / sqrtf(fmaxf(1, cpx_abs2(rot))));
            struct cpx *y = z[n+2] + 57 * side;
            for (unsigned k = 0; k < 57; ++k) y[k] = cpx_mul(y[k], rot);
        }
    }
    /* Soft decisions use each tone's measured scatter. A deep notch
     * or an adjacent-channel interferer should not dominate the LDPC. */
    float energy[114] = {0}, amplitude[114] = {0};
    for (unsigned n = 0; n < n_sym; n += 2) {
        struct cpx *x = z[n+2], *y = z[n+3];
        for (unsigned k = 0; k < 114; ++k) {
            struct cpx first = cpx_add(cpx_mul(cpx_conj(a[k]), x[k]), cpx_mul(b[k], cpx_conj(y[k])));
            struct cpx second = cpx_sub(cpx_mul(cpx_conj(a[k]), y[k]), cpx_mul(b[k], cpx_conj(x[k])));
            x[k] = first;
            y[k] = second;
            energy[k] += cpx_abs2(first) + cpx_abs2(second);
            amplitude[k] += fabsf(first.re) + fabsf(first.im) + fabsf(second.re) + fabsf(second.im);
        }
    }
    float weights[114];
    for (unsigned k = 0; k < 114; ++k) {
        float mean_abs = amplitude[k] / n_sym;
        float noise = (energy[k] / n_sym - 0.5f * mean_abs * mean_abs) / (h[k] + 0.03f * mean);
        weights[k] = 5 / fmaxf(0.20f * mean, noise);
    }
    for (unsigned n = 0; n < n_sym; ++n) {
#ifdef WIDE_NEON
        /* Pack four QPSK tones together. Strip the six pilots in
         * contiguous runs instead of branching on every tone. */
        int8_t soft[228];
        for (unsigned k = 0; k < 112; k += 4) {
            float32x4x2_t v = vld2q_f32(&z[n+2][k].re);
            float32x4_t w = vld1q_f32(weights + k);
            int32x4_t i = vcvtnq_s32_f32(vmulq_f32(v.val[0], w));
            int32x4_t q = vcvtnq_s32_f32(vmulq_f32(v.val[1], w));
            int16x8_t both = vcombine_s16(vqmovn_s32(i), vqmovn_s32(q));
            int8x8_t bytes = vqmovn_s16(both);
            bytes = vmax_s8(vdup_n_s8(-24), vmin_s8(vdup_n_s8(24), bytes));
            vst1_s8(soft + 2*k, vzip1_s8(bytes, vext_s8(bytes, bytes, 4)));
        }
        for (unsigned k = 112; k < 114; ++k) {
            soft[2*k] = metric(z[n+2][k].re * weights[k]);
            soft[2*k+1] = metric(z[n+2][k].im * weights[k]);
        }
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
        for (unsigned i = 0; i <= 6; ++i) {
            unsigned first = i ? pilots[i-1] + 1 : 0;
            unsigned end = i < 6 ? pilots[i] : 114;
            memcpy(llr + 2*(first - i), soft + 2*first, 2*(end - first));
        }
        llr += 216;
#else
        for (unsigned k = 0, pilot = 0; k < 114; ++k) {
            if (pilot < 6 && k == pilots[pilot]) { ++pilot; continue; }
            *llr++ = metric(z[n+2][k].re * weights[k]);
            *llr++ = metric(z[n+2][k].im * weights[k]);
        }
#endif
    }
    return 1;
}

enum q3_decoded ht40_decode(const uint32_t *src, unsigned length, unsigned mirror,
                            uint8_t *mpdu)
{
    struct n3_ht_ldpc_params p;
    unsigned words = ht40_words(length);
    if (!words || n3_ht_ldpc_params_r12(length, 108, 216, 2, &p) ||
        p.n_pld != 16 + 8 * length || mirror > 1) return SOFT_ERROR;
    struct wide_rx r;
    unpack(&r, src, words, mirror ? -1 : 1);
    int8_t llr[216 * HT40_MAX_SYMBOLS];
    uint8_t bits[16 + 8 * N3_CP_CEVA_Q3_PHY_MPDU_BYTES];
    unsigned symbols = p.n_avbits / 216;
    if (!prepare(&r, symbols)) return SOFT_ERROR;
    if (!demap(&r, symbols, llr)) return SOFT_INVALID;
    unsigned converged = 0;
    int rc = n3_ldpc_decode_data_r12(llr, p.n_avbits, &p, bits, sizeof bits, &converged);
    if (rc == N3_LDPC_NOT_CONVERGED) return SOFT_LDPC;
    if (rc || converged != p.n_cw) return SOFT_ERROR;
    descramble_and_pack(bits, p.n_pld, mpdu, length);
    return n3_q3_valid_mpdu(mpdu, length) ? SOFT_VALID : SOFT_INVALID;
}
