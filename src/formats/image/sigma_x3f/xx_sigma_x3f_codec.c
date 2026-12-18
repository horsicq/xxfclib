/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Sigma X3F codec, load only: decodes the embedded preview images.  The
 * section directory ("SECd", offset in the last word of the file) lists the
 * sections; every image section ("SECi", IMA2/IMAG) of type 2 (processed
 * preview) with data format 18 (JPEG) or 3 (uncompressed 8-bit RGB rows of
 * row-stride bytes) is a frame, in directory order.  Huffman-coded previews
 * (format 11) and the raw Foveon sections are not decoded (counted in the
 * "sections not decoded" property).
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

/* Decodes an embedded JPEG (or another image the codecs detect) and appends
 * its first frame. */
static xx_image_status x3f_embedded(const uint8_t *p, size_t n, const xx_image_load_options *o, xx_image *img)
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

static void x3f_info(xx_image *img)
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

static int x3f_probe(const uint8_t *d, size_t n)
{
    uint32_t v;
    if (n < 40 || memcmp(d, "FOVb", 4) != 0) return 0;
    v = xx_image_rd_u32le(d + 4);
    return (v >= 0x20000 && v <= 0x40000) ? 100 : 0;
}

static xx_image_status x3f_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t dir, count, skipped = 0;
    uint64_t used = 0;
    xx_image_status last = XX_IMAGE_ERR_UNSUPPORTED;
    if (!x3f_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    dir = xx_image_rd_u32le(d + n - 4);
    if (!xx_image_in_range(n, dir, 12) || memcmp(d + dir, "SECd", 4) != 0) return XX_IMAGE_ERR_CORRUPT;
    count = xx_image_rd_u32le(d + dir + 8);
    if (count > 4096) count = 4096;
    for (uint32_t i = 0; i < count; ++i) {
        size_t e = (size_t)dir + 12 + (size_t)i * 12;
        uint32_t off, len, kind, w, h, stride;
        const uint8_t *s;
        xx_image_status st;
        if (!xx_image_in_range(n, e, 12)) break;
        off = xx_image_rd_u32le(d + e);
        len = xx_image_rd_u32le(d + e + 4);
        if (memcmp(d + e + 8, "IMA2", 4) != 0 && memcmp(d + e + 8, "IMAG", 4) != 0) continue;
        if (!xx_image_in_range(n, off, 28) || len < 28 || memcmp(d + off, "SECi", 4) != 0) {
            ++skipped;
            last = XX_IMAGE_ERR_CORRUPT;
            continue;
        }
        if (len > n - off) len = (uint32_t)(n - off);
        s = d + off;
        kind = (xx_image_rd_u32le(s + 8) << 16) | (xx_image_rd_u32le(s + 12) & 0xFFFF);
        w = xx_image_rd_u32le(s + 16);
        h = xx_image_rd_u32le(s + 20);
        stride = xx_image_rd_u32le(s + 24);
        if (xx_image_rd_u32le(s + 8) != 2) {
            ++skipped;
            continue;
        }
        if (kind == 0x20012) {
            st = x3f_embedded(s + 28, len - 28, o, img);
        } else if (kind == 0x20003) {
            xx_image_frame *f;
            st = xx_image_check_dimensions(w, h, o);
            if (st == XX_IMAGE_OK && used + (uint64_t)w * h > xx_image_codec_max_pixels(o)) st = XX_IMAGE_ERR_LIMIT;
            if (st == XX_IMAGE_OK && (stride < (uint64_t)w * 3 || (uint64_t)stride * h > len - 28)) st = XX_IMAGE_ERR_CORRUPT;
            if (st == XX_IMAGE_OK) {
                f = xx_image_add_frame(img, w, h);
                if (!f) return XX_IMAGE_ERR_MEMORY;
                for (uint32_t y = 0; y < h; ++y)
                    for (uint32_t x = 0; x < w; ++x) {
                        const uint8_t *q = s + 28 + (size_t)y * stride + (size_t)x * 3;
                        uint8_t *p = f->rgba + ((size_t)y * w + x) * 4;
                        p[0] = q[0];
                        p[1] = q[1];
                        p[2] = q[2];
                        p[3] = 255;
                    }
            }
        } else {
            ++skipped;
            continue;
        }
        if (st == XX_IMAGE_OK) used += (uint64_t)img->frames[img->frame_count - 1].width * img->frames[img->frame_count - 1].height;
        else last = st;
        if (st == XX_IMAGE_ERR_MEMORY) return st;
        if (o->first_frame_only && img->frame_count) break;
    }
    if (img->frame_count == 0) return last;
    x3f_info(img);
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "X3F", "version", xx_image_rd_u32le(d + 4));
        xx_image_add_prop_uint(img, "X3F", "previews decoded", img->frame_count);
        xx_image_add_prop_uint(img, "X3F", "sections not decoded", skipped);
        xx_image_add_prop_text(img, "X3F", "decoded", "embedded previews only (raw Foveon data not decoded)");
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_x3f = {"x3f", "Sigma X3F (embedded preview)", "x3f", "image/x-sigma-x3f",
                                           XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_SIGMA_X3F, x3f_probe,
                                           x3f_load, NULL};
