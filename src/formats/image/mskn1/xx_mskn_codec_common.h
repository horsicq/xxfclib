/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Private image adapter for the explicit MSKN member grammars in xx_msknN.c.
 * Theme objects have no canvas/compositing contract: bitmap members are frames.
 */
#ifndef XX_MSKN_CODEC_COMMON_H
#define XX_MSKN_CODEC_COMMON_H
#include "xxfclib/formats/image/xx_image_codec.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include <stdlib.h>
#include <string.h>

#define MSKN_DECODE_LIMIT ((size_t)256 * 1024 * 1024)
typedef struct mskn_image_cursor { const uint8_t *d; size_t n, p; } mskn_image_cursor;
typedef struct mskn_inflate_buffer { xx_image_buffer b; xx_image_status status; } mskn_inflate_buffer;
static ssize_t mskn_inflate_write(xx_io_device *sink, const void *p, size_t n)
{
    mskn_inflate_buffer *out = (mskn_inflate_buffer *)sink->priv;
    if (n > MSKN_DECODE_LIMIT - out->b.size) { out->status = XX_IMAGE_ERR_LIMIT; return -1; }
    if (!xx_image_buf_append(&out->b, p, n)) { out->status = XX_IMAGE_ERR_MEMORY; return -1; }
    return (ssize_t)n;
}
static xx_image_status mskn_inflate(const uint8_t *d, size_t n, uint8_t **data, size_t *size)
{
    mskn_inflate_buffer out = {0};
    xx_io_device sink = {0};
    size_t consumed = 0;
    bool ok;
    if (n < 6) return XX_IMAGE_ERR_CORRUPT;
    if (d[1] & 32) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!xx_zlib_stream_header_is_valid(d, n)) return XX_IMAGE_ERR_CORRUPT;
    sink.priv = &out; sink.write = mskn_inflate_write;
    ok = xx_deflate_unpack_memory_to_device_flags(d + 2, n - 6, &sink, &consumed, false, XX_DEFLATE_UNPACK_ZLIB_STRICT, NULL);
    if (!ok || consumed != n - 6 || xx_image_adler32(1, out.b.data, out.b.size) != xx_image_rd_u32be(d + n - 4)) {
        xx_image_buf_free(&out.b);
        return out.status != XX_IMAGE_OK ? out.status : XX_IMAGE_ERR_CORRUPT;
    }
    *data = out.b.data; *size = out.b.size;
    return XX_IMAGE_OK;
}
static uint64_t mskn_pixel_limit(const xx_image_load_options *o)
{
    uint64_t limit = xx_image_codec_max_pixels(o);
    return limit < (UINT64_C(1) << 28) ? limit : (UINT64_C(1) << 28);
}
static bool mskn_take(mskn_image_cursor *c, size_t n, const uint8_t **p)
{
    if (!xx_image_in_range(c->n, c->p, n)) return false;
    if (p) *p = c->d + c->p;
    c->p += n;
    return true;
}
static bool mskn_word(mskn_image_cursor *c, uint32_t *v)
{
    const uint8_t *p;
    if (!mskn_take(c, 4, &p)) return false;
    *v = xx_image_rd_u32le(p);
    return true;
}
static bool mskn_string(mskn_image_cursor *c, const uint8_t **p, uint32_t *n)
{
    uint32_t len;
    if (!mskn_word(c, &len) || len > 4096 || !mskn_take(c, len, p)) return false;
    if (n) *n = len;
    return true;
}
static const xx_image_codec *mskn_embedded_codec(const uint8_t *d, size_t n);
static bool mskn_entries_fit(mskn_image_cursor c, uint32_t count, bool raw)
{
    uint32_t i, w, h;
    for (i = 0; i < count; ++i) {
        uint64_t n;
        const uint8_t *pixels;
        if (!mskn_string(&c, NULL, NULL) || !mskn_word(&c, &w)) return false;
        n = w;
        if (raw) {
            if (!w || !mskn_word(&c, &h) || !h) return false;
            n = (uint64_t)w * h;
            if (n > MSKN_DECODE_LIMIT / 4) return false;
            n *= 4;
        }
        if (n > MSKN_DECODE_LIMIT || !mskn_take(&c, (size_t)n, &pixels)) return false;
        /* An early raw member also fits a stored prefix: its width becomes
         * a byte count and its height becomes the payload. Require the stored
         * image signature before choosing that interpretation. */
        if (!raw && !mskn_embedded_codec(pixels, (size_t)n)) return false;
    }
    return true;
}
/* Fixed embedded types prevent malicious recursively nested skin packages. */
static const xx_image_codec *mskn_embedded_codec(const uint8_t *d, size_t n)
{
    if (n >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return xx_image_codec_find("png");
    if (n >= 2 && d[0] == 'B' && d[1] == 'M') return xx_image_codec_find("bmp");
    if (n >= 3 && d[0] == 255 && d[1] == 216 && d[2] == 255) return xx_image_codec_find("jpeg");
    return NULL;
}
static xx_image_status mskn_copy_embedded(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img, uint64_t *total)
{
    const xx_image_codec *codec = mskn_embedded_codec(d, n);
    xx_image inner;
    xx_image_load_options opts = *o;
    xx_image_status st;
    xx_image_frame *dst;
    uint64_t pixels;
    if (!codec) return XX_IMAGE_ERR_UNSUPPORTED;
    opts.first_frame_only = true;
    opts.keep_source = false;
    opts.skip_metadata = true;
    opts.max_pixels = mskn_pixel_limit(o) - *total;
    if (!opts.max_pixels) return XX_IMAGE_ERR_LIMIT;
    st = xx_image_load_memory(d, n, codec, &opts, &inner);
    if (st == XX_IMAGE_OK && inner.frame_count == 0) st = XX_IMAGE_ERR_CORRUPT;
    if (st == XX_IMAGE_OK) {
        pixels = (uint64_t)inner.frames[0].width * inner.frames[0].height;
        if (pixels > mskn_pixel_limit(o) - *total) st = XX_IMAGE_ERR_LIMIT;
        else {
            dst = xx_image_add_frame(img, inner.frames[0].width, inner.frames[0].height);
            if (!dst) st = XX_IMAGE_ERR_MEMORY;
            else {
                memcpy(dst->rgba, inner.frames[0].rgba, (size_t)pixels * 4);
                *total += pixels;
                img->info.has_alpha |= inner.info.has_alpha;
                img->info.is_lossy |= inner.info.is_lossy;
            }
        }
    }
    xx_image_free(&inner);
    return st;
}
static xx_image_status mskn_load_version(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img, unsigned version)
{
    static const char *const sigs[] = {"KSLZ", "_MCT\0KSLZ", "KSMSSTL"};
    static const size_t lens[] = {4, 9, 7};
    uint8_t *unpacked = NULL;
    size_t size = 0, head = lens[version - 1];
    uint32_t count, i, v, flags = 0;
    uint64_t total = 0;
    bool raw = version != 1;
    xx_image_status st;
    mskn_image_cursor c;
    if (n < head + 6 || memcmp(d, sigs[version - 1], head)) return XX_IMAGE_ERR_FORMAT;
    if ((d[head] >> 4) > 7) return XX_IMAGE_ERR_CORRUPT;
    st = mskn_inflate(d + head, n - head, &unpacked, &size);
    if (st != XX_IMAGE_OK) return st;
    c.d = unpacked; c.n = size; c.p = 0;
    if (version == 3) {
        if (!mskn_string(&c, NULL, NULL) || !mskn_word(&c, &v) || !mskn_take(&c, v, NULL) || !mskn_word(&c, &count) || count > 65535) goto corrupt;
    } else {
        for (i = 0; i < 5; ++i) if (!mskn_string(&c, NULL, NULL)) goto corrupt;
        if (version == 1) {
            if (!mskn_word(&c, &flags) || ((flags >> 16) != 0 && (flags >> 16) != 15)) goto corrupt;
            count = flags & 65535;
            raw = (flags >> 16) == 15;
            if (!raw && !mskn_entries_fit(c, count, false)) {
                if (!mskn_entries_fit(c, count, true)) goto corrupt;
                raw = true;
            }
        } else {
            const uint8_t *p;
            if (!mskn_take(&c, 2, &p)) goto corrupt;
            count = xx_image_rd_u16le(p) & 4095;
        }
    }
    if (!count) { st = XX_IMAGE_ERR_NO_DECODER; goto done; }
    for (i = 0; i < count; ++i) {
        const uint8_t *name, *pixels;
        uint32_t name_len, w, h;
        bool decode = !o->first_frame_only || !img->frame_count;
        if (version == 2 && !mskn_take(&c, 2, NULL)) goto corrupt;
        if (!mskn_string(&c, &name, &name_len) || !mskn_word(&c, &w)) goto corrupt;
        if (raw) {
            uint64_t bytes;
            xx_image_frame *f;
            if (!mskn_word(&c, &h)) goto corrupt;
            st = xx_image_check_dimensions(w, h, o);
            if (st != XX_IMAGE_OK) goto done;
            if ((uint64_t)w * h > MSKN_DECODE_LIMIT / 4) { st = XX_IMAGE_ERR_LIMIT; goto done; }
            bytes = (uint64_t)w * h * 4;
            if (bytes > MSKN_DECODE_LIMIT || !mskn_take(&c, (size_t)bytes, &pixels)) goto corrupt;
            if (decode) {
                if ((uint64_t)w * h > mskn_pixel_limit(o) - total) { st = XX_IMAGE_ERR_LIMIT; goto done; }
                f = xx_image_add_frame(img, w, h);
                if (!f) { st = XX_IMAGE_ERR_MEMORY; goto done; }
                for (size_t j = 0; j < (size_t)bytes; j += 4) {
                    f->rgba[j] = pixels[j + 2]; f->rgba[j + 1] = pixels[j + 1]; f->rgba[j + 2] = pixels[j]; f->rgba[j + 3] = pixels[j + 3];
                }
                total += (uint64_t)w * h;
                img->info.has_alpha = true;
            }
        } else {
            if (!mskn_take(&c, w, &pixels)) goto corrupt;
            if (decode) {
                st = mskn_copy_embedded(pixels, w, o, img, &total);
                if (st != XX_IMAGE_OK) goto done;
            }
        }
        if (decode && !o->skip_metadata) xx_image_add_prop_textn(img, "MSKN", "resource name", (const char *)name, name_len);
        if (version == 3 && (!mskn_string(&c, NULL, NULL) || !mskn_take(&c, 2, NULL))) goto corrupt;
    }
    img->info.color_model = XX_IMAGE_COLOR_RGBA;
    img->info.channels = 4; img->info.bits_per_sample = 8; img->info.bits_per_pixel = 32;
    img->info.frame_count = count; img->info.is_compressed = true;
    XX_IMAGE_SET_STR(img->info.compression, "zlib");
    XX_IMAGE_SET_STR(img->info.pixel_format, raw ? "BGRA8" : "embedded image");
    if (!o->skip_metadata && c.p < c.n) xx_image_add_prop_uint(img, "MSKN", "theme metadata bytes", c.n - c.p);
    st = XX_IMAGE_OK;
    goto done;
corrupt:
    st = XX_IMAGE_ERR_CORRUPT;
done:
    free(unpacked);
    return st;
}
#endif
