/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RADIO_CEVA_H
#define OPENIPC_RADIO_CEVA_H
#include <stddef.h>
#include <stdint.h>
#include "frame_layout.h"

/* The producer is the selected Q3 resident program. The supervisor
 * needs only its public control page and the committed result page.
 * Keep offsets synchronized with dsp/resident.py and verify the
 * program digest when building. The AP never controls the DSP cursor. */
enum { OI_CONTROL = 0x6e040, OI_RESULT = 0x7c700, OI_START = 35 };
enum { OI_RING_BYTES = 23 * 3072 * 8, OI_DSP_TAG = 0x34513253 };
struct oi_control {
    uint32_t grant, ack, pulse;
    const uint32_t header_skips;
    const uint32_t state, claim, blocks, scans, slices, pending, drops, done;
    const uint32_t job_block, job_length, job_target, beat, waits, peak, gaps, flags;
    const uint32_t kernel, source, mode, left, last_pulse, idle, backlog, held;
    const uint32_t phy_command, ack_wait, cached, saves, ready_count;
    const uint32_t packed_saves, dma_fence, ack_since, slots[2], ack_peak, ack_long;
};
struct oi_result {
    uint32_t magic, status, tag, reserved[4], length;
    uint32_t calculated, transmitted, fcs_ok, words, wfb, unused, symbols, phase;
    uint32_t bytes[318];
};
_Static_assert(offsetof(struct oi_control, ready_count) == 0x80, "Q3 counters");
_Static_assert(offsetof(struct oi_control, ack_peak) == 0x98, "Q3 ACK counters");
_Static_assert(offsetof(struct oi_result, bytes) == 0x40, "OP34 result");
_Static_assert(OI_RESULT + sizeof(struct oi_result) < 0x80000, "DSP output page");

/* The DSP holds the snapshot until the matching acknowledgement. A
 * failed decode is a normal RF event and must not stall the receiver. */
static inline int oi_payload(const volatile struct oi_result *r, uint32_t tag, uint32_t expected)
{
    if (r->tag != tag || r->magic != OI_DSP_TAG || expected < 56 || expected > 1271) return -1;
    if (r->phase || r->symbols != (n3_q3_samples(expected) - 800u) / 80u) return -1;
    if (r->status != Q3_SOFT_STATUS || r->length != expected || r->fcs_ok || r->wfb ||
        r->words || r->calculated || r->transmitted) return -1;
    uint32_t words = q3_soft_words(expected);
    return words && words <= Q3_SOFT_MAX_WORDS ? (int)expected : -1;
}

static inline int oi_wide_payload(const volatile struct oi_result *r, uint32_t tag,
                                  unsigned expected, unsigned target)
{
    if (!target || target > OI_STORAGE / 2 || target != oi_wide_samples(expected) ||
        r->tag != tag || r->magic != OI_DSP_TAG || r->status != 5 || r->phase ||
        r->length != expected || r->symbols != target ||
        (r->reserved[0] && r->reserved[0] != UINT32_MAX)) return -1;
    return (int)expected;
}
#endif
