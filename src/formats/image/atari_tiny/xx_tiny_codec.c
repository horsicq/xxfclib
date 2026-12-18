/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Tiny Stuff (Atari ST, .tny/.tn1/.tn2/.tn3, David Mumper):
 *   u8 resolution: 0..2, or 3..5 = resolution + 3 followed by 4 bytes of
 *      colour-animation data (limits, speed/direction, u16 duration);
 *   16 palette words; u16 control byte count; u16 data word count;
 *   the control bytes, then the data words (big endian).
 * Control byte x (signed): x < 0: -x literal data words; x == 0: a u16 count
 * n follows in the control bytes, the next data word repeats n times;
 * x == 1: a u16 count n follows, n literal data words; x >= 2: the next data
 * word repeats x times.  The 16000 words fill the screen down the columns:
 * for each word of a 4-word (8-byte) group, for each of the 20 groups of a
 * 160-byte line, the 200 lines top to bottom.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_tiny_format.h"

#include <stdlib.h>
#include <string.h>

/* Decodes into scr (32000 bytes) or only validates when scr is NULL. */

static xx_image_status tny_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    tny_header h;
    uint8_t *scr;
    xx_image_status st;
    if (!tny_parse_header(d, n, &h)) return XX_IMAGE_ERR_CORRUPT;
    scr = (uint8_t *)calloc(1, XX_ST_SCREEN_SIZE);
    if (!scr) return XX_IMAGE_ERR_MEMORY;
    if (!tny_unpack(d, &h, scr)) {
        free(scr);
        return XX_IMAGE_ERR_CORRUPT;
    }
    st = xx_st_emit_screen(img, scr, h.res, d + h.pal_at, o);
    free(scr);
    if (st != XX_IMAGE_OK) return st;
    xx_st_set_info(img, h.res, "Tiny RLE");
    img->info.is_compressed = true;
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "Tiny", "resolution", h.res);
        xx_image_add_prop_uint(img, "Tiny", "control bytes", h.ctrl_count);
        xx_image_add_prop_uint(img, "Tiny", "data words", h.data_count);
        xx_image_add_prop_bool(img, "Tiny", "color animation", d[0] > 2);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_tiny = {
    "tiny",
    "Tiny Stuff (Atari ST)",
    "tny;tn1;tn2;tn3",
    "image/x-tiny",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_ATARI_TINY,
    tny_probe,
    tny_load,
    NULL
};
