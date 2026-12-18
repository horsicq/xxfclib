/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Crack Art (Atari ST, .ca1/.ca2/.ca3, Detlef Roettger and Jan Borchers):
 * "CA", u8 compressed flag (0/1), u8 resolution (0..2), the palette (16 words
 * in low, 4 in medium, none in high resolution), then the 32000-byte
 * interleaved screen, raw or compressed:
 *
 *   u8 ESC, u8 DELTA, u16 OFFSET (big endian), then a byte stream that fills
 *   a screen preset to DELTA, visiting the bytes in columns: offsets
 *   0, OFFSET, 2*OFFSET, ... then 1, 1 + OFFSET, ... until 32000 bytes.
 *     b (b != ESC)        one byte b
 *     ESC ESC             one byte ESC
 *     ESC 0 n b           n + 1 bytes b
 *     ESC 1 m n b         256 * m + n + 1 bytes b
 *     ESC 2 0             end of data (the rest stays DELTA)
 *     ESC 2 m n           skip 256 * m + n + 1 bytes (they stay DELTA)
 *     ESC c b  (c >= 3)   c + 1 bytes b
 *
 * Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_crackart_format.h"

#include <stdlib.h>
#include <string.h>

/* Decodes the compressed stream at src; scr may be NULL to only validate.
 * Returns false when the stream is truncated or inconsistent. */

static xx_image_status ca_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t at;
    unsigned res;
    uint8_t *tmp = NULL;
    const uint8_t *scr;
    uint8_t pal[32];
    xx_image_status st;
    if (!ca_header_ok(d, n, &at)) return n < 4 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    res = d[3];
    if (d[2] == 0) {
        if (n - at < XX_ST_SCREEN_SIZE) return XX_IMAGE_ERR_CORRUPT;
        scr = d + at;
    } else {
        tmp = (uint8_t *)malloc(XX_ST_SCREEN_SIZE);
        if (!tmp) return XX_IMAGE_ERR_MEMORY;
        if (!ca_decompress(d + at, n - at, tmp)) {
            free(tmp);
            return XX_IMAGE_ERR_CORRUPT;
        }
        scr = tmp;
    }
    memset(pal, 0, sizeof(pal));
    memcpy(pal, d + 4, ca_palette_words(res) * 2U);
    if (res == 2) pal[1] = 1; /* no palette in high resolution: GEM default */
    st = xx_st_emit_screen(img, scr, res, pal, o);
    free(tmp);
    if (st != XX_IMAGE_OK) return st;
    xx_st_set_info(img, res, d[2] ? "Crack Art RLE" : "none");
    img->info.is_compressed = d[2] != 0;
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "Crack Art", "resolution", res);
        xx_image_add_prop_bool(img, "Crack Art", "compressed", d[2] != 0);
        if (d[2] && n - at >= 4) {
            xx_image_add_prop_uint(img, "Crack Art", "escape byte", d[at]);
            xx_image_add_prop_uint(img, "Crack Art", "delta byte", d[at + 1]);
            xx_image_add_prop_uint(img, "Crack Art", "offset", xx_image_rd_u16be(d + at + 2));
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_crackart = {
    "crackart",
    "Crack Art (Atari ST)",
    "ca1;ca2;ca3",
    "image/x-crackart",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_ATARI_CRACKART,
    ca_probe,
    ca_load,
    NULL
};
