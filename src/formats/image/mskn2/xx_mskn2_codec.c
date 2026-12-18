/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../mskn1/xx_mskn_codec_common.h"
static int mskn2_probe(const uint8_t *d, size_t n)
{
    return n >= 15 && !memcmp(d, "_MCT\0KSLZ", 9) && (d[9] & 15) == 8 && (d[9] >> 4) <= 7 && (((unsigned)d[9] << 8) | d[10]) % 31 == 0 ? 95 : 0;
}
static xx_image_status mskn2_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{ return mskn_load_version(d, n, o, img, 2); }
const xx_image_codec xx_image_codec_mskn2 = {"mskn2", "MediaMonkey skin v2 bitmap resources", "mskn", "application/x-mskn", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, 2907, mskn2_probe, mskn2_load, NULL};
