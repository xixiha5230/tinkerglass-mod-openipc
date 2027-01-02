/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <string.h>
#include "quad_dc.h"

static enum oi_dc_result observe(struct oi_dc_probe *p, const int8_t dc[8], int swing)
{
    int8_t iq[OI_DC_BYTES];
    for (unsigned i = 0; i < OI_DC_SAMPLES; ++i)
        for (unsigned j = 0; j < 8; ++j)
            iq[8*i+j] = (int8_t)(dc[j] + (i & 1 ? swing : -swing));
    return oi_dc_sample(p, iq);
}

int main(void)
{
    const int8_t idle[8] = {-1, 0, -1, -1, 0, -1, 0, 0};
    const int8_t bias[8] = {6, -5, -6, 5, 9, 0, -9, 0};
    const int8_t opposite[8] = {-6, 5, 6, -5, -9, 0, 9, 0};
    struct oi_dc_probe p = {0};
    /* Traffic and inconsistent means cannot qualify a refresh. */
    for (int i = 0; i < 16; ++i)
        assert(observe(&p, bias, 96) == OI_DC_MORE);
    assert(p.count == 0);
    for (int i = 0; i < 8; ++i)
        assert(observe(&p, i & 1 ? bias : opposite, 1) == OI_DC_MORE);
    /* Equal and opposite lane offsets must not cancel one another. */
    assert(observe(&p, bias, 0) == OI_DC_MORE);
    assert(observe(&p, bias, 48) == OI_DC_MORE);
    assert(observe(&p, bias, 1) == OI_DC_REFRESH);
    p.count = 0;
    assert(observe(&p, idle, 1) == OI_DC_MORE);
    assert(observe(&p, idle, 0) == OI_DC_MORE);
    assert(observe(&p, idle, 2) == OI_DC_CLEAN);
    for (int j = 0; j < 8; ++j) {
        int8_t single[8] = {0};
        single[j] = j & 1 ? -4 : 4;
        p.count = 0;
        assert(observe(&p, single, 1) == OI_DC_MORE);
        assert(observe(&p, single, 1) == OI_DC_MORE);
        assert(observe(&p, single, 1) == OI_DC_REFRESH);
    }
    /* Signed IQ8 extremes exercise the energy and drift bounds. */
    int8_t full[8];
    p.count = 0;
    memset(full, -128, sizeof full);
    assert(observe(&p, full, 0) == OI_DC_MORE);
    memset(full, 127, sizeof full);
    assert(observe(&p, full, 0) == OI_DC_MORE);
    assert(p.count == 1);
    return 0;
}
