/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RADIO_WIRE_H
#define OPENIPC_RADIO_WIRE_H
#include <stdint.h>

/* One short-terminated USB transfer per payload or progress report.
 * ABI 1 carries an MPDU, ABI 2 carries HT20 soft decisions.
 * ABI 4 is internal only, from the CEVA to the paired A55 decoders.
 * It carries only the two packed projections of a recognized HT40 frame. */
enum { OI_STREAM = 0x4943504f, OI_PULSE = 0x5043504f, OI_END = 0x4543504f };
enum { OI_ABI = 2, OI_CAPACITY = 10240 };
enum { OI_WIDE_ABI = 4, OI_STORAGE = 2 * (800 + 96 * 80) };
enum { OI_RATE = 30720000, OI_GAIN = 2 };
/* The N3 RXDFE packs either four signed IQ8 lanes on the same channel
 * or two IQ16 half-channels into each 64-bit sample. Both sides of the
 * USB handshake must agree with the DSP selected before tuning. */
static inline unsigned oi_antenna_mask(unsigned abi)
{
    return abi == OI_ABI ? 0x0fu : abi == OI_WIDE_ABI ? 0x0cu : 0u;
}

static inline int oi_initial_gain(unsigned abi)
{
    if (abi == OI_WIDE_ABI) return -15;
    return OI_GAIN;
}
enum { OI_PACKET = 1, OI_PROGRESS, OI_FINAL };
enum { OI_FINISHED, OI_CLIENT_GONE, OI_DSP_STALL, OI_RX_STALL, OI_BAD_FRAME, OI_USB, OI_COMMAND };
enum { OI_DSP_RUNNING = 1, OI_DSP_NO_ACK = 0x86, OI_DSP_BAD_ACK = 0x88 };
enum { OI_UNEXPECTED_END = -9 };
struct oi_transfer {
    uint32_t magic, version, kind, number;
    uint32_t length, status;
    /* A final transfer has no live clock, scan or cursor sample. Reuse
     * those three slots for a bounded postmortem on both radio profiles. */
    union { uint32_t ticks, usb_peak_ticks; };
    uint32_t receiver, blocks;
    union { uint32_t scans, ack_peak_ticks; };
    uint32_t found, missing, done, valid, gaps;
    union { uint32_t ring, ack_long; };
    uint8_t payload[OI_STORAGE];
};
_Static_assert(sizeof(struct oi_transfer) == 64 + OI_STORAGE, "OpenIPC transfer ABI");

static inline unsigned oi_transfer_bytes(unsigned abi)
{
    if (abi == OI_WIDE_ABI) return 64 + OI_STORAGE;
    return 64 + OI_CAPACITY;
}

_Static_assert((64 + OI_STORAGE) % 512, "short USB transfer required");
/* M7 does not link the decoder. Validate the exact 802.11n LDPC block
 * count independently before copying the committed DSP buffer. */
static inline unsigned oi_wide_samples(unsigned length)
{
    if (length < 56 || length > 1271) return 0;
    unsigned pl = 16 + 8 * length, n = 2 * ((pl + 215) / 216), av = 216 * n;
    unsigned k = av <= 1296 ? (av - pl >= 732 ? 972 : 648) :
                 av <= 1944 ? 972 : av <= 2592 ? (av - pl >= 1458 ? 1944 : 1296) :
                 972 * ((pl + 971) / 972);
    unsigned p = pl + k > av ? pl + k - av : 0;
    if ((10*p > k && 5*(k - pl) < 6*p) || 10*p > 3*k) n += 2;
    return n <= 96 ? 800 + 80 * n : 0;
}

/* HT40 gives DWC3 a direct lease on a single payload buffer. Control
 * reports transmit just the header. A possible pad is always cleared
 * by the AP so a short frame cannot disclose the previous tail. */
static inline unsigned oi_message_bytes(unsigned abi, unsigned length)
{
    if (abi == OI_WIDE_ABI) {
        if (!length) return 64;
        unsigned samples = oi_wide_samples(length);
        if (!samples) return 0;
        unsigned bytes = 64 + 2 * samples;
        return bytes + (bytes % 512 ? 0 : 64);
    }
    return oi_transfer_bytes(abi);
}

static inline int oi_valid(const struct oi_transfer *p, uint32_t expected)
{
    if (p->magic != OI_STREAM || p->number != expected)
        return 0;
    unsigned max_status = 0;
    if (p->version == OI_WIDE_ABI) max_status = 1; /* Q orientation */
    else
    if (p->version != OI_ABI) return 0;
    if (p->kind == OI_PACKET)
        return p->status <= max_status && p->length >= 56 && p->length <= 1271;
    if (p->length) return 0;
    return (p->kind == OI_PROGRESS && !p->status) ||
           (p->kind == OI_FINAL && p->status <= OI_COMMAND);
}
#endif
