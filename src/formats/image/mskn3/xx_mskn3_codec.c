/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../mskn1/xx_mskn_codec_common.h"
static int mskn3_probe(const uint8_t *d, size_t n)
{
    return n >= 13 && !memcmp(d, "KSMSSTL", 7) && (d[7] & 15) == 8 && (d[7] >> 4) <= 7 && (((unsigned)d[7] << 8) | d[8]) % 31 == 0 ? 95 : 0;
}
static xx_image_status mskn3_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{ return mskn_load_version(d, n, o, img, 3); }
const xx_image_codec xx_image_codec_mskn3 = {"mskn3", "MediaMonkey skin v3 bitmap resources", "mskn", "application/x-mskn", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, 2908, mskn3_probe, mskn3_load, NULL};
