/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_RX_IMAGES_H
#define OPENIPC_RX_IMAGES_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

/* The whole asset is checked by the existing image manifest. Decompress
 * one image in process before handing it to OpenOFDM's standard loader.
 * No extra file on N3, no second DSP image resident during reception. */
enum { RX_IMAGE_BYTES = 0x3f000, RX_ARCHIVE_LIMIT = 0x40000, RX_HEADER_BYTES = 12 };
static unsigned rx_width = 20;

static uint8_t *rx_read_image(const char *path, size_t *out_len)
{
    size_t size = 0;
    uint8_t *bundle = read_file_all(path, RX_ARCHIVE_LIMIT, &size);
    uint8_t *result = NULL;
    if (!bundle || size <= RX_HEADER_BYTES || memcmp(bundle, "OIR1", 4)) goto end;
    uint32_t lengths[2];
    memcpy(lengths, bundle + 4, sizeof lengths); /* Android arm64 is little endian */
    if (!lengths[0] || lengths[0] >= size - RX_HEADER_BYTES ||
        lengths[1] != size - RX_HEADER_BYTES - lengths[0]) goto end;
    const unsigned wide = rx_width == 40;
    const size_t offset = RX_HEADER_BYTES + (wide ? lengths[0] : 0);
    result = malloc(RX_IMAGE_BYTES);
    if (!result) goto end;
    uLongf got = RX_IMAGE_BYTES;
    if (uncompress(result, &got, bundle + offset, lengths[wide]) != Z_OK ||
        got != RX_IMAGE_BYTES) {
        free(result);
        result = NULL;
    } else {
        *out_len = got;
    }
end:
    free(bundle);
    return result;
}
#endif
