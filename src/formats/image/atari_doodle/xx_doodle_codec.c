/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Doodle (Atari ST, .doo): a bare 32000-byte high-resolution screen, 640x400
 * with 1 bit per pixel, set bits black.  There is no header and no magic, so
 * the codec is never auto-detected (probe NULL): it is chosen by the .doo
 * extension or by name.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "../xx_atari_st.h"

#include <string.h>

static xx_image_status doo_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    xx_image_status st;
    if (n < XX_ST_SCREEN_SIZE) return XX_IMAGE_ERR_CORRUPT;
    if (n > XX_ST_SCREEN_SIZE + 128U) return XX_IMAGE_ERR_FORMAT;
    st = xx_st_emit_screen(img, d, 2, NULL, o);
    if (st != XX_IMAGE_OK) return st;
    xx_st_set_info(img, 2, "none");
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_doodle = {
    "doodle",
    "Doodle (Atari ST)",
    "doo",
    "image/x-doodle",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_ATARI_DOODLE,
    NULL,
    doo_load,
    NULL
};
