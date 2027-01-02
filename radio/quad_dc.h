/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_QUAD_DC_H
#define OPENIPC_QUAD_DC_H
#include <stdint.h>

/* Only used before the HT20 stream starts. The four signed IQ8 pairs
 * can have large, different offsets even when the transmitter is quiet
 * between packets. Estimate variance about each component's own mean. */
enum { OI_DC_SAMPLES = 32, OI_DC_BYTES = 8 * OI_DC_SAMPLES };
enum oi_dc_result { OI_DC_MORE, OI_DC_CLEAN, OI_DC_REFRESH };

struct oi_dc_probe {
    int first[8];
    unsigned count;
};

static inline enum oi_dc_result oi_dc_sample(struct oi_dc_probe *probe, const volatile int8_t *iq)
{
    int sum[8] = {0};
    int energy = 0;
    for (unsigned i = 0; i < OI_DC_SAMPLES; ++i) {
        for (unsigned j = 0; j < 8; ++j) {
            int x = *iq++;
            sum[j] += x;
            energy += x * x;
        }
    }
    /* Keep squared means in units of N^2. At N=32 even the largest
     * difference of two signed windows fits in a signed 32-bit sum. */
    const int scale = OI_DC_SAMPLES * OI_DC_SAMPLES;
    int dc = 0, drift = 0;
    for (unsigned j = 0; j < 8; ++j) {
        dc += sum[j] * sum[j];
        int diff = sum[j] - probe->first[j];
        drift += diff * diff;
    }
    /* Reject modulated windows (>2 counts RMS per component). Require
     * three independent quiet windows agreeing within one count RMS. */
    if (energy * OI_DC_SAMPLES - dc > 8 * 4 * scale) return OI_DC_MORE;
    if (!probe->count || drift > 8 * scale) {
        for (unsigned j = 0; j < 8; ++j) probe->first[j] = sum[j];
        probe->count = 1;
        return OI_DC_MORE;
    }
    if (++probe->count < 3) return OI_DC_MORE;
    /* A four-count offset alone can trip the DSP's preamble tail test. */
    return dc >= 16 * scale ? OI_DC_REFRESH : OI_DC_CLEAN;
}
#endif
