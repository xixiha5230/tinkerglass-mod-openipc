/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_LIVE_AU_H
#define N3_LIVE_AU_H

#include <signal.h>
#include <stdint.h>
#include "build_mode.h"

/* Fixed-size input to the existing 1080p Main 8-bit NV12 pipeline. */
typedef struct {
    int fd;
    uint8_t *data;
    uint32_t capacity, length;
    int64_t end_ms;
    int record_ms;
    volatile sig_atomic_t *stop;
    unsigned delivered;
    int irap;
    struct nir_live_queue *queue;
    unsigned queued_after; /* consumer only, taken under the reader lock */
#if OPENIPC_DEBUG
    unsigned records, busy, skipped, restarts;
    unsigned peak_records, peak_bytes, trimmed;
    uint64_t bytes;
    uint64_t queued_at_us; /* consumer only */
#endif
    int cancelled;
} nir_live_t;

enum {
    NIR_LIVE_OK = 0,
    NIR_LIVE_RECORD = 1,
    NIR_LIVE_IO = -1,
    NIR_LIVE_TIMEOUT = -2,
    NIR_LIVE_TRUNCATED = -3,
    NIR_LIVE_SIZE = -4,
    NIR_LIVE_FORMAT = -5,
    NIR_LIVE_NO_IRAP = -6,
    NIR_LIVE_STOP = -7,
    NIR_LIVE_SINK_ERROR = -8,
};

/* The callback must consume or copy the AU before returning. A positive
 * result means no buffer was available, a negative result aborts input.
 * The continuous player also receives (NULL, 0) on a verified idle tick
 * after startup. It must handle this without submitting a decoder frame. */
typedef int (*nir_live_sink)(void *ctx, const uint8_t *data, uint32_t length);

/* Reads and checks the first complete parameterized IRAP before any HAL use.
 * The continuous caller may retry WAIT. No other result extends the deadline. */
int nir_live_prime(nir_live_t *s, int fd, uint8_t *data, uint32_t capacity,
                   volatile sig_atomic_t *stop, int run_ms, int record_ms);
/* Start after prime and before display initialization. Drain joins the
 * reader and releases all queued AUs, including on a sink error. */
int nir_live_prefetch(nir_live_t *s);
int nir_live_drain(nir_live_t *s, nir_live_sink sink, void *ctx);
uint32_t nir_hevc_config_bytes(const uint8_t *data, uint32_t size);
int nir_live_hevc(const uint8_t *data, uint32_t size, int *irap);

#endif
