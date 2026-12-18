/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Minolta MRW codec, load only: decodes the embedded JPEG preview.  The
 * "\0MRM" block list holds a "\0TTW" block with a TIFF; the preview is found,
 * in this order, by the Minolta maker note tags 0x0088/0x0089 (preview start
 * and length, offsets from the TIFF start) and 0x0081 (thumbnail bytes), or
 * by IFD1 JPEGInterchangeFormat/Length (0x0201/0x0202).  Minolta writes the
 * preview with 0x00 in place of the first 0xFF of the SOI marker: that byte
 * is restored.  The raw Bayer data is not demosaiced.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

/* Decodes an embedded JPEG (or another image the codecs detect) and appends
 * its first frame. */
static xx_image_status mrw_embedded(const uint8_t *p, size_t n, const xx_image_load_options *o, xx_image *img)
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

static void mrw_info(xx_image *img)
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

typedef struct mrw_tiff {
    const uint8_t *t;
    size_t n;
    bool be;
} mrw_tiff;

static uint32_t mrw_u16(const mrw_tiff *t, size_t at)
{
    return t->be ? xx_image_rd_u16be(t->t + at) : xx_image_rd_u16le(t->t + at);
}

static uint32_t mrw_u32(const mrw_tiff *t, size_t at)
{
    return t->be ? xx_image_rd_u32be(t->t + at) : xx_image_rd_u32le(t->t + at);
}

/* Finds @p tag in the IFD at @p ifd; *value gets its value / offset, *count its count. */
static bool mrw_tag(const mrw_tiff *t, size_t ifd, uint32_t tag, uint32_t *value, uint32_t *count)
{
    uint32_t entries;
    if (!xx_image_in_range(t->n, ifd, 2)) return false;
    entries = mrw_u16(t, ifd);
    if (entries > 1000 || !xx_image_in_range(t->n, ifd + 2, (size_t)entries * 12)) return false;
    for (uint32_t i = 0; i < entries; ++i) {
        size_t e = ifd + 2 + (size_t)i * 12;
        if (mrw_u16(t, e) == tag) {
            uint32_t type = mrw_u16(t, e + 2);
            *count = mrw_u32(t, e + 4);
            *value = (type == 3 && *count == 1) ? mrw_u16(t, e + 8) : mrw_u32(t, e + 8);
            return true;
        }
    }
    return false;
}

static int mrw_probe(const uint8_t *d, size_t n)
{
    return (n >= 16 && memcmp(d, "\0MRM", 4) == 0 && d[8] == 0) ? 100 : 0;
}

static xx_image_status mrw_try(const uint8_t *p, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint8_t *copy;
    xx_image_status st;
    if (n < 4) return XX_IMAGE_ERR_CORRUPT;
    if (p[0] == 0xFF) return mrw_embedded(p, n, o, img);
    if (p[0] != 0x00 || p[1] != 0xD8) return XX_IMAGE_ERR_CORRUPT;
    copy = (uint8_t *)malloc(n);
    if (!copy) return XX_IMAGE_ERR_MEMORY;
    memcpy(copy, p, n);
    copy[0] = 0xFF;
    st = mrw_embedded(copy, n, o, img);
    free(copy);
    return st;
}

static xx_image_status mrw_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t end, pos = 8;
    mrw_tiff t;
    uint32_t ifd0, v, c, start = 0, length = 0;
    const char *source = NULL;
    xx_image_status st = XX_IMAGE_ERR_UNSUPPORTED;
    if (!mrw_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    end = 8 + (size_t)xx_image_rd_u32be(d + 4);
    if (end > n) end = n;
    memset(&t, 0, sizeof(t));
    for (int k = 0; k < 64 && pos + 8 <= end; ++k) {
        uint32_t len = xx_image_rd_u32be(d + pos + 4);
        if (len > end - pos - 8) len = (uint32_t)(end - pos - 8);
        if (memcmp(d + pos, "\0TTW", 4) == 0 && len >= 8) {
            t.t = d + pos + 8;
            t.n = len;
        }
        pos += 8 + (size_t)len;
    }
    if (!t.t) return XX_IMAGE_ERR_UNSUPPORTED; /* no TIFF block: no preview */
    if (memcmp(t.t, "MM", 2) == 0) t.be = true;
    else if (memcmp(t.t, "II", 2) != 0) return XX_IMAGE_ERR_CORRUPT;
    ifd0 = mrw_u32(&t, 4);
    if (mrw_tag(&t, ifd0, 0x8769, &v, &c)) {
        uint32_t mn;
        if (mrw_tag(&t, v, 0x927C, &mn, &c)) {
            uint32_t s2, l2;
            if (mrw_tag(&t, mn, 0x0088, &s2, &c) && mrw_tag(&t, mn, 0x0089, &l2, &c) && l2) {
                start = s2;
                length = l2;
                source = "maker note 0x0088";
            } else if (mrw_tag(&t, mn, 0x0081, &s2, &l2) && l2 > 4) {
                start = s2;
                length = l2;
                source = "maker note 0x0081";
            }
        }
    }
    if (!source && xx_image_in_range(t.n, ifd0, 2)) {
        size_t next = ifd0 + 2 + (size_t)mrw_u16(&t, ifd0) * 12;
        if (xx_image_in_range(t.n, next, 4)) {
            uint32_t ifd1 = mrw_u32(&t, next), s2, l2;
            if (ifd1 && mrw_tag(&t, ifd1, 0x0201, &s2, &c) && mrw_tag(&t, ifd1, 0x0202, &l2, &c) && l2) {
                start = s2;
                length = l2;
                source = "IFD1 JPEGInterchangeFormat";
            }
        }
    }
    if (source) {
        if (start >= t.n) return XX_IMAGE_ERR_CORRUPT;
        if (length > t.n - start) length = (uint32_t)(t.n - start);
        st = mrw_try(t.t + start, length, o, img);
    }
    if (st != XX_IMAGE_OK) return st;
    mrw_info(img);
    if (!o->skip_metadata) {
        xx_image_add_prop_text(img, "MRW", "preview source", source);
        xx_image_add_prop_uint(img, "MRW", "preview length", length);
        xx_image_add_prop_text(img, "MRW", "decoded", "embedded JPEG preview (raw Bayer data not demosaiced)");
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_mrw = {"mrw", "Minolta MRW (embedded JPEG preview)", "mrw", "image/x-minolta-mrw",
                                           XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_MINOLTA_MRW, mrw_probe, mrw_load, NULL};
