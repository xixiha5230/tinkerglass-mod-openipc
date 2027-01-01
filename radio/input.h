/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RADIO_INPUT_H
#define OPENIPC_RADIO_INPUT_H
#include <stdbool.h>
#include <stdint.h>
#include "build_mode.h"
#include "wire.h"

#if OPENIPC_DEBUG
struct oi_metrics {
    uint64_t sent, full, queue_full, failed, invalid, max_age_us, age_p50_us, age_p95_us;
    uint32_t peak;
};
#endif

/* The Android session owns cancellation. The USB reader must not depend
 * on a responsive media service. A full video pipe discards one radio
 * frame, never a partial record or an in-flight USB request. */
struct oi_client {
    bool (*active)(void);
    int (*emit)(const uint8_t *data, uint32_t length);
    void (*progress)(const struct oi_transfer *sample);
#if OPENIPC_DEBUG
    struct oi_metrics *metrics;
#endif
};
int oi_receive(const char *boot, const char *dsp, unsigned channel, unsigned width,
               const volatile int *stop, const struct oi_client *client);
#endif
