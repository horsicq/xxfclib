/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Fujifilm RAF codec, load only: decodes the embedded JPEG preview (offset
 * and length are big-endian words at 84 and 88 of the "FUJIFILMCCD-RAW "
 * header).  The raw CFA data is not demosaiced.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

/* Decodes an embedded JPEG (or another image the codecs detect) and appends
 * its first frame. */
static xx_image_status raf_embedded(const uint8_t *p, size_t n, const xx_image_load_options *o, xx_image *img)
{
    const xx_image_codec *jpeg = xx_image_codec_find("jpeg");
    xx_image inner;
    xx_image_load_options io = *o;
    xx_image_status st;
    if (!jpeg) return XX_IMAGE_ERR_UNSUPPORTED;
    io.first_frame_only = true;
    io.skip_metadata = true;
    io.keep_source = false;
    st = xx_image_load_memory(p, n, jpeg, &io, &inner);
    if (st == XX_IMAGE_OK) {
        const xx_image_frame *s = &inner.frames[0];
        xx_image_frame *f = xx_image_add_frame(img, s->width, s->height);
        if (f) memcpy(f->rgba, s->rgba, (size_t)s->width * s->height * 4);
        else st = XX_IMAGE_ERR_MEMORY;
    }
    xx_image_free(&inner);
    return st;
}

static void raf_info(xx_image *img)
{
    img->info.color_model = XX_IMAGE_COLOR_YCBCR;
    img->info.channels = 3;
    img->info.bits_per_pixel = 24;
    img->info.bits_per_sample = 8;
    img->info.is_compressed = true;
    img->info.is_lossy = true;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, "JPEG (embedded preview)");
}

static int raf_probe(const uint8_t *d, size_t n)
{
    return (n >= 92 && memcmp(d, "FUJIFILMCCD-RAW ", 16) == 0) ? 100 : 0;
}

static xx_image_status raf_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t off, len;
    xx_image_status st;
    if (!raf_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    off = xx_image_rd_u32be(d + 84);
    len = xx_image_rd_u32be(d + 88);
    if (off < 92 || len < 4 || off >= n) return XX_IMAGE_ERR_CORRUPT;
    if (len > n - off) len = (uint32_t)(n - off); /* truncated: let the JPEG decoder do what it can */
    st = raf_embedded(d + off, len, o, img);
    if (st != XX_IMAGE_OK) return st;
    raf_info(img);
    if (!o->skip_metadata) {
        size_t camera_len = 0;
        while (camera_len < 32 && d[28 + camera_len] != '\0') ++camera_len;
        xx_image_add_prop_textn(img, "RAF", "camera", (const char *)d + 28, camera_len);
        xx_image_add_prop_textn(img, "RAF", "format version", (const char *)d + 16, 4);
        xx_image_add_prop_uint(img, "RAF", "preview offset", off);
        xx_image_add_prop_uint(img, "RAF", "preview length", len);
        xx_image_add_prop_text(img, "RAF", "decoded", "embedded JPEG preview (raw CFA not demosaiced)");
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_raf = {"raf", "Fujifilm RAF (embedded JPEG preview)", "raf", "image/x-fuji-raf",
                                           XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_FUJIFILM_RAF, raf_probe, raf_load, NULL};
