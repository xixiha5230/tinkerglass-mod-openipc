/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_Q3_MPDU_H
#define N3_Q3_MPDU_H

#include "frame_layout.h"
#include <stdint.h>
#include <string.h>
#include <zlib.h>

/* Return 1 for a complete write, 0 for a full pipe, -1 on a fatal error. */
typedef int (*n3_q3_emit_fn)(void *, const uint8_t *, uint32_t);

static inline int n3_q3_valid_mpdu(const uint8_t *mpdu, uint32_t length)
{
    static const uint8_t channel[] = {0x75, 0x05, 0xd6, 0x00};
    if (!n3_q3_length_valid(length) ||
        mpdu[0] != 0x08 || mpdu[1] != 0x01 || mpdu[10] != mpdu[16] ||
        memcmp(mpdu + 12, channel, sizeof(channel)) ||
        memcmp(mpdu + 18, channel, sizeof(channel)) ||
        (mpdu[24] != 1 && mpdu[24] != 2))
        return 0;
    const uint8_t *fcs = mpdu + length - 4u;
    uint32_t supplied = (uint32_t)fcs[0] | (uint32_t)fcs[1] << 8 |
                        (uint32_t)fcs[2] << 16 | (uint32_t)fcs[3] << 24;
    return (uint32_t)crc32(0, mpdu, length - 4u) == supplied;
}

#endif
