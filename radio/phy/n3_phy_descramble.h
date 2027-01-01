/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef N3_PHY_DESCRAMBLE_H
#define N3_PHY_DESCRAMBLE_H

#include <stdint.h>
#include <string.h>

/* Parallel form of the standard HT data scrambler. State bit 0 is
 * the oldest bit, so feedback i is the XOR at offsets i and i+3.
 * For i >= 4 the second tap uses an earlier output in this byte. */
static inline uint8_t n3_ht_feedback(unsigned state)
{
    unsigned first = state ^ (state >> 3);
    return (uint8_t)(first ^ (first << 4) ^ (first << 7));
}

static inline uint8_t n3_ht_pack_byte(const uint8_t *bits)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    /* Each byte contains one decoded bit. Move bit 8*i to bit 56+i.
     * memcpy permits unaligned input and avoids type aliasing. */
    uint64_t lanes;
    memcpy(&lanes, bits, sizeof(lanes));
    return (uint8_t)((lanes * UINT64_C(0x0102040810204080)) >> 56);
#else
    uint8_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= bits[i] << i;
    return value;
#endif
}

static void descramble_and_pack(const uint8_t *bits, size_t bit_count,
                                uint8_t *bytes, size_t byte_count)
{
    uint8_t x[7];
    x[0] = bits[2] ^ bits[6];
    x[1] = bits[1] ^ bits[5];
    x[2] = bits[0] ^ bits[4];
    x[3] = x[0] ^ bits[3];
    x[4] = x[1] ^ bits[2];
    x[5] = x[2] ^ bits[1];
    x[6] = x[3] ^ bits[0];

    /* The caller supplies exactly SERVICE followed by the complete PSDU. */
    if (bit_count == 16 + 8 * byte_count) {
        unsigned state = 0;
        for (unsigned i = 0; i < 7; ++i) state = (state << 1) | x[i];
        state = n3_ht_feedback(n3_ht_feedback(state) >> 1) >> 1;
        for (size_t i = 0; i < byte_count; ++i) {
            uint8_t mask = n3_ht_feedback(state);
            bytes[i] = n3_ht_pack_byte(bits + 16 + i * 8) ^ mask;
            state = mask >> 1;
        }
        return;
    }
    memset(bytes, 0, byte_count);
    size_t begin = 16u;
    for (size_t i = 0; i < bit_count; ++i) {
        uint8_t feedback = x[6] ^ x[3];
        uint8_t plain = feedback ^ bits[i];
        memmove(x + 1u, x, 6u);
        x[0] = feedback;
        if (i >= begin) {
            size_t out_bit = i - begin;
            if (out_bit / 8u >= byte_count) {
                break;
            }
            bytes[out_bit / 8u] |=
                (uint8_t)((plain != 0u) << (out_bit % 8u));
        }
    }
}

#endif
