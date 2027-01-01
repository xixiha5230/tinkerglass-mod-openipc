/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RECOVERY_H
#define OPENIPC_RECOVERY_H
#include <stdbool.h>
#include "wire.h"

/* Only a completed, well-formed transaction leaves the resident controller
 * available for another DSP boot. Do not retry a bad sequence, a USB
 * fault, cancellation or a second failure within the same minute. */
static inline bool oi_restart_allowed(int rc, const struct oi_transfer *p,
                                      uint64_t now, uint64_t last)
{
    return rc == OI_UNEXPECTED_END && p->kind == OI_FINAL && p->valid &&
           ((p->status == OI_RX_STALL && p->receiver == OI_DSP_RUNNING) ||
            (p->status == OI_DSP_STALL && p->receiver == OI_DSP_NO_ACK)) &&
           (!last || (now >= last && now - last >= 60000));
}
#endif
