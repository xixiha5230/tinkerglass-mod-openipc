/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Compiled into the standalone OpenOFDM receive firmware. The public
 * platform driver owns the radio, DMA and USB. Our command starts only
 * the Q3 application and publishes its OFDM payloads.
 * No original DJI executable is built, changed or packaged here. */
#ifndef OPENIPC_AP_RX_H
#define OPENIPC_AP_RX_H
#include "wire.h"
#include "ceva.h"

#define OI_MS 416000u
#define OI_DSP_PAGE(type, address) ((volatile struct type *)(uintptr_t)(S2_DSP_MEM_GLOBAL + (address)))
_Static_assert(S2_IQ_RING_SAFE_BASE == 0x73280000u, "Q3 native ring");
_Static_assert(S2_DSP_MEM_GLOBAL == 0x72000000u, "Q3 local SRAM");
/* The sample ring ends at base+0x8a000. Use the upper portion of the
 * OpenOFDM stream's USB staging area, with a guard on both sides. */
#define OI_SEND_BASE (S2_IQ_RING_SAFE_BASE + 0x8b000u)
_Static_assert(OI_SEND_BASE >= S2_IQ_RING_SAFE_BASE + OI_RING_BYTES &&
               OI_SEND_BASE + sizeof(struct oi_transfer) <= 0x73310000u, "DWC3 scratch");
_Static_assert(offsetof(struct s2_dsp_rpc_mbox, cmd_op) == 4, "RPC ABI");

_Static_assert(OI_SEND_BASE + offsetof(struct oi_transfer, payload) == 0x7330b040u, "DSP DDMA");
/* The 40 MHz DSP holds off the next publication until USB has consumed
 * the current buffer. A missing client cannot pin the foreground task. */
static int oi_send(volatile struct oi_transfer *p, volatile struct oi_control *rx, unsigned bytes)
{
    cm7_dsb();
    if (bytes < 64 || bytes > oi_transfer_bytes(p->version) ||
        s2_dwc3_bulk_tx_start(&g_usb, (uint32_t)(uintptr_t)p, bytes))
        return -1;
    uint32_t start = cm7_cycles();
    while (g_usb.ep1_in_busy && g_usb.configured) {
        (void)s2_dwc3_poll(&g_usb);
        if (rx) rx->pulse = cm7_cycles();
        if ((uint32_t)(cm7_cycles() - start) > 80u * OI_MS) return -1;
    }
    return g_usb.configured ? 0 : -1;
}

#include "wide_gain.h"
#include "quad_dc.h"

/* AMT starts a 512 KiB ring before we arm the DSP's larger one. Only
 * the zero-offset, four-lane profile can reapply its current NCO step
 * to strobe the RXDFE descriptors without changing the tuned channel.
 * No observation or refresh is allowed once packet processing begins. */
static void oi_quad_settle(void)
{
    const volatile struct s2_amt_lite_mailbox *mb =
        (const volatile struct s2_amt_lite_mailbox *)(uintptr_t)S2_AMT_LITE_MAILBOX_GLOBAL;
    if (mb->state != S2_AMT_LITE_RUNNING || mb->tune.ant_mask != 0x0fu || mb->tune.nco_step) return;
    const uint32_t base = S2_IQ_RING_SAFE_BASE, size = 0x80000u;
    const uint32_t start = cm7_cycles();
    uint32_t previous = s2_rxdfe_write_ptr();
    struct oi_dc_probe probe = {0};
    unsigned retries = 0;
    while ((uint32_t)(cm7_cycles() - start) < 15u * OI_MS) {
        uint32_t cur = s2_rxdfe_write_ptr() & ~7u;
        /* Stay behind the writer and never reuse a window after wrap. */
        if (cur < base + 2 * OI_DC_BYTES || cur >= base + size ||
            ((cur - previous) & (size - 1)) < 2 * OI_DC_BYTES) continue;
        previous = cur;
        const volatile int8_t *iq = (const volatile int8_t *)(uintptr_t)(cur - 2 * OI_DC_BYTES);
        enum oi_dc_result result = oi_dc_sample(&probe, iq);
        if (result == OI_DC_MORE) continue;
        if (result == OI_DC_CLEAN || retries == 6) break;
        if (s2_amt_lite_rpc_fast(S2_AMT_LITE_SET_NCO, 0, 0, 0)) break;
        ++retries;
        cm7_delay_cycles(OI_MS / 4);
        previous = s2_rxdfe_write_ptr();
        probe.count = 0;
    }
}

static void oi_stream(const struct s2_usb_cmd *request, struct s2_usb_rsp *reply)
{
    volatile struct oi_control *rx = OI_DSP_PAGE(oi_control, OI_CONTROL);
    const volatile struct oi_result *out = OI_DSP_PAGE(oi_result, OI_RESULT);
    volatile struct s2_dsp_rpc_mbox *mb = s2_dsp_rpc_mbox();
    const unsigned abi = request->a0;
    const unsigned antennas = oi_antenna_mask(abi);
    if (!s2_amt_lite_active() || !antennas || request->a1 != OI_RATE ||
        request->a2 != antennas || request->a3 != (uint32_t)oi_initial_gain(abi) || mb->magic != S2_DSP_RPC_MAGIC ||
        mb->cmd_op || rx->state || rx->done) {
        reply->status = OI_COMMAND;
        send_rsp(reply);
        return;
    }
    if (abi == OI_ABI) oi_quad_settle();
    reply->v0 = abi;
    reply->v1 = OI_RATE;
    reply->v2 = antennas;
    reply->v3 = oi_transfer_bytes(abi);
    send_rsp(reply);
    if (!g_usb.configured || g_usb.ep1_in_busy) return;

    uint32_t status = OI_FINISHED, seq = 0, done = 0, valid = 0, beat = 0, blocks = 0;
    uint32_t usb_peak = 0;
    uint32_t began = cm7_cycles(), lease = began, progress = began, advance = began, alive = began;
    int gain2 = oi_initial_gain(abi), gain3 = gain2;
    struct oi_levels level = {0};
    uint32_t last_gain = began, last_frame = began, measures = 0;
    unsigned settling = 4;
    volatile struct oi_transfer *p = (volatile struct oi_transfer *)(uintptr_t)OI_SEND_BASE;
    p->magic = OI_STREAM;
    p->version = abi;
    p->status = 0;
    g_usb.ep1_out_done = 0;
    if (s2_dwc3_bulk_rx_arm(&g_usb, 1024)) return;
    rx->grant = 0;
    rx->ack = 0;
    rx->pulse = began;
    s2_rxdfe_arm_ring(S2_IQ_RING_SAFE_BASE, OI_RING_BYTES, antennas, 1);
    cm7_dsb();
    mb->cmd_op = OI_START;
    cm7_dsb();

    for (;;) {
        (void)s2_dwc3_poll(&g_usb);
        uint32_t now = cm7_cycles();
        rx->pulse = now;
        if (!g_usb.configured) { status = OI_USB; break; }
        if (g_usb.ep1_out_done) {
            const volatile struct s2_usb_cmd *c = (const volatile struct s2_usb_cmd *)(const void *)g_usb.dma->bulk_rx_buf;
            g_usb.ep1_out_done = 0;
            if (g_usb.ep1_out_len != sizeof(*c) || c->magic != S2_USB_PROTO_MAGIC ||
                c->a0 != abi || (c->op != OI_PULSE && c->op != OI_END)) {
                status = OI_COMMAND;
                break;
            }
            if (c->op == OI_END) break;
            lease = now;
            if (s2_dwc3_bulk_rx_arm(&g_usb, 1024)) { status = OI_USB; break; }
        }
        if ((uint32_t)(now - lease) > 3000u * OI_MS) { status = OI_CLIENT_GONE; break; }
        if (rx->beat != beat) { beat = rx->beat; alive = now; }
        if (rx->state > 1 || (uint32_t)(now - alive) > 800u * OI_MS) { status = OI_DSP_STALL; break; }
        if (rx->blocks != blocks) { blocks = rx->blocks; advance = now; }
        if ((uint32_t)(now - advance) > 1000u * OI_MS) { status = OI_RX_STALL; break; }

        uint32_t n = 0, used = 0, tag = rx->done;
        p->status = 0;
        if (tag != rx->ack) {
            cm7_dsb();
            int size;
            unsigned target = rx->job_target;
            if (abi == OI_WIDE_ABI) {
                size = oi_wide_payload(out, tag, rx->job_length, target);
                p->status = !!out->reserved[0];
            } else
            size = oi_payload(out, tag, rx->job_length);
            if (size < 0) { status = OI_BAD_FRAME; break; }
            if (size > 0) {
                n = (uint32_t)size;
                /* Expose only the validated prefix of the staged data.
                 * The M7 owns the header and the optional zero pad. */
                used = abi == OI_WIDE_ABI ? target * 2 : 4u * q3_soft_words(n);
                ++valid;
            }
            ++done;
        }
        if (abi == OI_WIDE_ABI) {
            if (n) {
                last_frame = now;
                if (measures < 16) {
                    struct oi_levels sample = oi_wide_power(p->payload);
                    level.a2 += sample.a2;
                    level.a3 += sample.a3;
                    ++measures;
                }
            }
            /* Bounded hysteresis. Restore sensitivity when no preamble
             * is recognized. Change RFIC gain through the stock upstream
             * fast path without interrupting the running DMA ring. */
            if ((uint32_t)(now - last_gain) >= (settling ? 32u : 120u) * OI_MS) {
                int next2 = gain2, next3 = gain3;
                if ((uint32_t)(now - last_frame) > 500u * OI_MS) {
                    next2 = next3 = OI_GAIN;
                    settling = 4;
                } else if (measures >= 8) {
                    next2 = oi_next_gain(gain2, level.a2, measures);
                    next3 = oi_next_gain(gain3, level.a3, measures);
                    if (settling) --settling;
                }
                level = (struct oi_levels){0};
                measures = 0;
                if ((next2 != gain2 || next3 != gain3) &&
                    !s2_amt_lite_rpc_fast(S2_AMT_LITE_SET_GAIN, antennas, (uint32_t)next2, (uint32_t)next3)) {
                    gain2 = next2;
                    gain3 = next3;
                }
                last_gain = now;
            }
        }
        if (!n && (uint32_t)(now - progress) < 200u * OI_MS) continue;
        p->kind = n ? OI_PACKET : OI_PROGRESS;
        p->number = ++seq;
        p->length = n;
        p->ticks = now;
        p->receiver = rx->state;
        p->blocks = blocks;
        p->scans = rx->scans;
        p->found = rx->ready_count;
        p->missing = rx->drops;
        p->done = done;
        p->valid = valid;
        p->gaps = rx->gaps;
        p->ring = s2_rxdfe_write_ptr() - S2_IQ_RING_SAFE_BASE;
        unsigned bytes = oi_padded_bytes(used);
        if (bytes < 64 + used || bytes > oi_transfer_bytes(abi)) { status = OI_BAD_FRAME; break; }
        for (uint32_t i = used; i < bytes - 64; ++i) p->payload[i] = 0;
        uint32_t tx = cm7_cycles();
        if (oi_send(p, rx, bytes)) { status = OI_USB; break; }
        uint32_t elapsed = cm7_cycles() - tx;
        if (elapsed > usb_peak) usb_peak = elapsed;
        if (n) {
            /* The next DDMA may overwrite the payload as soon as we ACK. */
            cm7_dsb();
            rx->ack = tag;
        }
        progress = now;
    }
    rx->grant = UINT32_MAX;
    cm7_dsb();
    s2_rxdfe_stop();
    if (status == OI_USB || !g_usb.configured || g_usb.ep1_in_busy) return;
    p->kind = OI_FINAL;
    p->number = ++seq;
    p->length = 0;
    p->status = status;
    p->usb_peak_ticks = usb_peak;
    p->receiver = rx->state;
    p->blocks = rx->blocks;
    p->ack_peak_ticks = rx->ack_peak;
    p->found = rx->ready_count;
    p->missing = rx->drops;
    p->done = done;
    p->valid = valid;
    p->gaps = rx->gaps;
    p->ack_long = rx->ack_long;
    (void)oi_send(p, NULL, oi_padded_bytes(0));
}
#endif
