/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Extend the pinned OpenOFDM USB client with one stream type. Reuse its
 * board selection, calibration, claim, release and RPC framing unchanged. */
#define _GNU_SOURCE
#include "view/s2_radio.c"
#include "input.h"
#include "channel.h"
#include "n3_q3_mpdu.h"
#include "ht40.h"
#define Q3_JOB_WORDS HT40_MAX_WORDS
/* Each HT40 job contains both half-channels, two FFTs per symbol and
 * variable-cost LDPC. The third worker sleeps until a burst arrives. */
#define Q3_WORKER_CAPACITY 3
_Static_assert(4 * HT40_MAX_WORDS == OI_STORAGE, "HT40 wire layout");
#include "n3_q3_soft_worker.h"
static struct q3_soft_worker decoder;
static int emit_checked(void *ctx, const uint8_t *mpdu, uint32_t size)
{
    const struct oi_client *client = ctx;
    return client->emit(mpdu, size);
}

#if TG_TUNE_LAYOUT != 2
#error "N3 only"
#endif
enum { OI_WINDOW = 24 };
static struct usbdevfs_urb urbs[OI_WINDOW];
static struct oi_transfer packets[OI_WINDOW];

static uint64_t oi_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static int submit(int fd, unsigned i, unsigned bytes)
{
    struct usbdevfs_urb *u = &urbs[i];
    memset(u, 0, sizeof *u);
    u->type = USBDEVFS_URB_TYPE_BULK;
    u->endpoint = S2_USB_EP_IN;
    u->buffer_length = (int)bytes;
    u->buffer = &packets[i];
    u->usercontext = u;
    return ioctl(fd, USBDEVFS_SUBMITURB, u);
}

static int control_packet(int fd, uint32_t op, unsigned abi)
{
    struct s2_usb_cmd cmd = {.magic = S2_USB_PROTO_MAGIC, .op = op, .a0 = abi};
    return bulk_xfer(fd, S2_USB_EP_OUT, &cmd, sizeof cmd, 300u) == sizeof cmd ? 0 : -1;
}

/* A reception gap never fires the watchdog. The AP sends progress while
 * the ring advances even if there is no recognizable Wi-Fi traffic. */
static int transfer(int fd, const struct oi_client *client, unsigned abi)
{
    const unsigned bytes = oi_transfer_bytes(abi);
    const unsigned antennas = oi_antenna_mask(abi);
    struct s2_usb_rsp r = {0};
    if (s2_rpc(fd, OI_STREAM, abi, OI_RATE, antennas, (uint32_t)oi_initial_gain(abi), &r, NULL, 0) ||
        r.status || r.v0 != abi || r.v1 != OI_RATE || r.v2 != antennas ||
        r.v3 != bytes) {
        fprintf(stderr, "OpenIPC radio handshake failed (%u)\n", r.status);
        return -1;
    }
    for (unsigned i = 0; i != OI_WINDOW; ++i) if (submit(fd, i, bytes)) return -2;
    uint32_t number = 0;
    unsigned slot = 0;
    uint64_t last = oi_ms(), next = last, report = last, ending = 0;
#if OPENIPC_DEBUG
    uint64_t emitted = 0, dropped = 0;
#endif
    for (;;) {
        uint64_t now = oi_ms();
        if (now - last > 1300 || (ending && now - ending > 600)) return -3;
        if (!ending && now >= next) {
            if (!client->active()) ending = now;
            if (control_packet(fd, ending ? OI_END : OI_PULSE, abi)) return -4;
            next = now + 250;
        }
        struct pollfd poller = {fd, POLLOUT, 0};
        int rc = poll(&poller, 1, 60);
        if (!rc || (rc < 0 && errno == EINTR)) continue;
        if (rc < 0 || (poller.revents & (POLLHUP | POLLNVAL | POLLERR))) return -5;
        struct usbdevfs_urb *u = NULL;
        if (ioctl(fd, USBDEVFS_REAPURBNDELAY, &u)) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return -6;
        }
        unsigned i = slot;
        slot = (slot + 1u) % OI_WINDOW;
        if (u != &urbs[i] || u->usercontext != u || u->buffer != &packets[i] ||
            u->status || u->actual_length < 64 || u->actual_length > (int)bytes) return -7;
        const struct oi_transfer *p = &packets[i];
        if (p->version != abi || !oi_valid(p, ++number) ||
            u->actual_length != (int)oi_message_bytes(abi, p->length)) return -8;
        last = oi_ms();
        if (last >= report || p->kind == OI_FINAL) {
            client->progress(p);
            report = last + 1000;
        }
        if (p->kind == OI_FINAL) {
#if OPENIPC_DEBUG
            fprintf(stderr, "OpenIPC radio end status=%u sent=%llu full=%llu\n", p->status,
                    (unsigned long long)emitted, (unsigned long long)dropped);
#endif
            return ending && p->status == OI_FINISHED ? 0 : OI_UNEXPECTED_END;
        }
        if (p->kind == OI_PACKET && !ending) {
            if (soft_failed(&decoder)) return -10;
            int ret;
            if (abi == OI_WIDE_ABI) {
                unsigned words = ht40_words(p->length);
                if (!words || words * 2 != oi_wide_samples(p->length)) return -10;
                ret = soft_submit_frame(&decoder, p->payload, p->length, words, p->status, ht40_decode);
            } else
            ret = soft_submit(&decoder, p->payload, p->length);
            if (ret < 0) return -11;
#if OPENIPC_DEBUG
            if (ret) ++emitted;
            else ++dropped;
            client->metrics->queue_full = dropped;
#endif
        }
        if (submit(fd, i, bytes)) return -12;
    }
}

int oi_receive(const char *boot, const char *dsp, unsigned channel, unsigned width,
               const volatile int *stop, const struct oi_client *client)
{
    unsigned center = tune_center(channel, width), abi = OI_ABI;
    if (!center || !client->active()) return -20;
    rx_width = width;
    if (width == 40) abi = OI_WIDE_ABI;
    /* s2_radio_tune uses the OpenOFDM antenna mode, not the bitmask.
     * Mode 4 enables all four RF paths and the IQ8x4 descriptor tags. */
    const int mode = abi == OI_ABI ? 4 : 1;
    if (s2_ant_mask_from_mode(mode) != oi_antenna_mask(abi)) return -20;
    s2_radio_set_stop(stop);
    if (s2_radio_open(boot, dsp)) return -21;
    int rc = -22;
    if (g_s2.amt_lite && client->active() && radio_set_s2_lo_khz(0) == 0) {
        s2_radio_set_upstream_cal(1);
        if (!s2_radio_tune((int)center, width == 40, mode, oi_initial_gain(abi), 1, 0) && client->active()) {
            int started;
            if (width == 40)
                started = soft_start_count(&decoder, emit_checked, (void *)client, Q3_WORKER_CAPACITY);
            else
                started = soft_start(&decoder, emit_checked, (void *)client);
            if (!started) {
                rc = transfer(g_s2.fd, client, abi);
                /* Only a fully drained decoder can be reused on a DSP restart. */
                if (soft_finish(&decoder)) rc = -23;
#if OPENIPC_DEBUG
                client->metrics->sent = decoder.decoded;
                client->metrics->full = decoder.pressure;
                client->metrics->failed = decoder.ldpc_failed;
                client->metrics->invalid = decoder.invalid;
                client->metrics->peak = decoder.peak;
                client->metrics->max_age_us = decoder.age.peak;
                client->metrics->age_p50_us = timing_percentile(&decoder.age, 50);
                client->metrics->age_p95_us = timing_percentile(&decoder.age, 95);
                fprintf(stderr, "OpenIPC LDPC passed=%llu failed=%llu invalid=%llu full=%llu queue=%u\n",
                        (unsigned long long)decoder.decoded, (unsigned long long)decoder.ldpc_failed,
                        (unsigned long long)decoder.invalid, (unsigned long long)decoder.pressure, decoder.peak);
#endif
            }
        }
    }
    /* Closing the interface cancels and reaps pending bulk requests.
     * Their buffers have static lifetime. No outstanding RPC can run
     * concurrently with the data stream, even after an AP timeout. */
    s2_radio_drop();
    return rc;
}
