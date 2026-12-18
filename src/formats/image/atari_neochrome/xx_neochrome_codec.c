/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * NEOchrome (Atari ST, .neo): 128-byte header (u16 flag 0, u16 resolution
 * 0..2, 16 palette words, 12-byte file name, colour-cycling and slide-show
 * words, reserved) followed by the 32000-byte interleaved screen.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_neochrome_format.h"

#include <string.h>

static xx_image_status neo_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    unsigned res;
    xx_image_status st;
    if (!neo_header_ok(d, n)) return n < NEO_SIZE ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    res = xx_image_rd_u16be(d + 2);
    st = xx_st_emit_screen(img, d + NEO_HEADER, res, d + 4, o);
    if (st != XX_IMAGE_OK) return st;
    xx_st_set_info(img, res, "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "NEOchrome", "resolution", res);
        xx_image_add_prop_textn(img, "NEOchrome", "file name", (const char *)d + 36, 12);
        xx_image_add_prop_uint(img, "NEOchrome", "color animation limits", xx_image_rd_u16be(d + 48));
        xx_image_add_prop_uint(img, "NEOchrome", "color animation speed", xx_image_rd_u16be(d + 50));
        xx_image_add_prop_uint(img, "NEOchrome", "color animation steps", xx_image_rd_u16be(d + 52));
        xx_image_add_prop_uint(img, "NEOchrome", "x offset", xx_image_rd_u16be(d + 54));
        xx_image_add_prop_uint(img, "NEOchrome", "y offset", xx_image_rd_u16be(d + 56));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_neochrome = {
    "neochrome",
    "NEOchrome (Atari ST)",
    "neo",
    "image/x-neochrome",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_ATARI_NEOCHROME,
    neo_probe,
    neo_load,
    NULL
};
