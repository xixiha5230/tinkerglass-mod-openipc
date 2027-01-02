/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include "wire.h"
#include "recovery.h"
#include "ceva.h"
#include "wide_gain.h"
#include <string.h>

int main(void)
{
    struct oi_transfer p = {.magic = OI_STREAM, .version = OI_ABI, .kind = OI_PACKET,
                            .number = UINT32_MAX, .length = 1271};
    assert(oi_valid(&p, UINT32_MAX));
    assert(!oi_valid(&p, 0));
    ++p.number;
    assert(oi_valid(&p, 0));
    p.length = 1272;
    assert(!oi_valid(&p, 0));
    p.length = 0;
    p.kind = OI_PROGRESS;
    assert(oi_valid(&p, 0));
    p.status = OI_RX_STALL;
    assert(!oi_valid(&p, 0));
    p.kind = OI_FINAL;
    assert(oi_valid(&p, 0));
    p.receiver = OI_DSP_RUNNING;
    assert(!oi_restart_allowed(OI_UNEXPECTED_END, &p, 1000, 0));
    p.valid = 1;
    assert(oi_restart_allowed(OI_UNEXPECTED_END, &p, 1000, 0));
    assert(!oi_restart_allowed(0, &p, 1000, 0));
    p.receiver = OI_DSP_BAD_ACK;
    assert(!oi_restart_allowed(OI_UNEXPECTED_END, &p, 1000, 0));
    p.status = OI_DSP_STALL;
    assert(!oi_restart_allowed(OI_UNEXPECTED_END, &p, 1000, 0));
    p.receiver = OI_DSP_NO_ACK;
    assert(oi_restart_allowed(OI_UNEXPECTED_END, &p, 1000, 0));
    p.kind = OI_PROGRESS;
    assert(!oi_restart_allowed(OI_UNEXPECTED_END, &p, 1000, 0));
    p.kind = OI_FINAL;
    assert(!oi_restart_allowed(OI_UNEXPECTED_END, &p, 1000, 2000));
    assert(!oi_restart_allowed(OI_UNEXPECTED_END, &p, 60999, 1000));
    assert(oi_restart_allowed(OI_UNEXPECTED_END, &p, 61000, 1000));
    p.status = OI_USB;
    assert(!oi_restart_allowed(OI_UNEXPECTED_END, &p, 61000, 1000));
    p.version = 99;
    assert(!oi_valid(&p, 0));

    assert(oi_transfer_bytes(OI_ABI) == 64 + OI_CAPACITY);
    assert(oi_antenna_mask(OI_ABI) == 0x0f);
    assert(oi_antenna_mask(OI_WIDE_ABI) == 0x0c);
    assert(oi_antenna_mask(0) == 0 && oi_antenna_mask(3) == 0 && oi_antenna_mask(2) == 0);
    assert(!oi_message_bytes(2, 1271) && !oi_message_bytes(2, 0));
    assert(oi_message_bytes(OI_ABI, 0) == 64);
    assert(!oi_message_bytes(OI_ABI, 55) && !oi_message_bytes(OI_ABI, 1272));
    assert(!oi_message_bytes(OI_ABI, UINT32_MAX));
    assert(oi_message_bytes(OI_ABI, 56) < 1024);
    assert(oi_initial_gain(OI_ABI) == 2 && oi_initial_gain(OI_WIDE_ABI) == -15);
    assert(oi_next_gain(-15, 100 * 16, 16) == -15);
    assert(oi_next_gain(-14, 35 * 16, 16) == -14);
    assert(oi_next_gain(-15, 6 * 16, 16) == -9);
    assert(oi_next_gain(1, 0, 16) == 2 && oi_next_gain(-5, 0, 0) == -5);
    memset(p.payload, 0x11, sizeof p.payload);
    struct oi_levels level = oi_wide_power(p.payload);
    assert(level.a2 == 50 && !level.a3);
    memset(p.payload, 0x1e, sizeof p.payload);
    level = oi_wide_power(p.payload);
    assert(level.a2 == 2 && level.a3 == 72);
    p.version = OI_WIDE_ABI;
    p.kind = OI_PACKET;
    p.length = 1271;
    p.status = 1;
    assert(oi_valid(&p, 0));
    p.status = 2;
    assert(!oi_valid(&p, 0));
    assert(oi_transfer_bytes(OI_WIDE_ABI) == sizeof p);
    assert(oi_message_bytes(OI_WIDE_ABI, 0) == 64);
    assert(!oi_message_bytes(OI_WIDE_ABI, 55) && !oi_message_bytes(OI_WIDE_ABI, 1272));
    assert(!oi_wide_samples(55) && !oi_wide_samples(1272));
    assert(offsetof(struct oi_control, done) == 0x2c);
    for (uint32_t n = 56; n <= 1271; ++n) {
        unsigned raw = 64 + 4 * q3_soft_words(n);
        unsigned ht20 = oi_message_bytes(OI_ABI, n);
        assert(ht20 == raw + (raw % 512 ? 0 : 64));
        assert(ht20 % 512 && ht20 % 64 == 0 && ht20 <= oi_transfer_bytes(OI_ABI));
        unsigned target = oi_wide_samples(n);
        assert(target && !(target % 32) && 2 * target <= OI_STORAGE);
        unsigned size = oi_message_bytes(OI_WIDE_ABI, n);
        assert(size % 512 && size <= sizeof p && size >= 64 + 2 * target);
        assert(size <= 128 + 2 * target);
        struct oi_result frame = {.magic = OI_DSP_TAG, .tag = 7, .length = n, .status = 5,
                                  .symbols = target};
        assert(oi_wide_payload(&frame, 7, n, target) == (int)n);
        assert(oi_wide_payload(&frame, 8, n, target) < 0);
        assert(oi_wide_payload(&frame, 7, n, target + 160) < 0);
        frame.reserved[0] = UINT32_MAX;
        assert(oi_wide_payload(&frame, 7, n, target) == (int)n);
        frame.reserved[0] = 1;
        assert(oi_wide_payload(&frame, 7, n, target) < 0);
        assert(oi_payload(&frame, 7, n) < 0);
        struct oi_result r = {.magic = OI_DSP_TAG, .tag = 13, .length = n,
                              .symbols = (n3_q3_samples(n) - 800u) / 80u};
        r.status = 4; /* Old firmware wrote local DMEM, not the USB buffer. */
        assert(oi_payload(&r, r.tag, n) < 0);
        r.status = Q3_SOFT_STATUS;
        assert(4u * q3_soft_words(n) <= sizeof p.payload);
        assert(oi_payload(&r, r.tag, n) == (int)n);
        assert(oi_payload(&r, r.tag + 1, n) < 0);
        assert(oi_payload(&r, r.tag, n - 1) < 0);
        ++r.symbols;
        assert(oi_payload(&r, r.tag, n) < 0);
        --r.symbols;
        ++r.phase;
        assert(oi_payload(&r, r.tag, n) < 0);
        --r.phase;
        ++r.words;
        assert(oi_payload(&r, r.tag, n) < 0);
    }
    return 0;
}
