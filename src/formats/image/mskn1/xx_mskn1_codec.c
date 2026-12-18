/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_mskn_codec_common.h"
static int mskn1_probe(const uint8_t *d, size_t n)
{
    return n >= 10 && !memcmp(d, "KSLZ", 4) && (d[4] & 15) == 8 && (d[4] >> 4) <= 7 && (((unsigned)d[4] << 8) | d[5]) % 31 == 0 ? 95 : 0;
}
static xx_image_status mskn1_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{ return mskn_load_version(d, n, o, img, 1); }
const xx_image_codec xx_image_codec_mskn1 = {"mskn1", "MediaMonkey skin v1 bitmap resources", "mskn", "application/x-mskn", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, 2906, mskn1_probe, mskn1_load, NULL};
