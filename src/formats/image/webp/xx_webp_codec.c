/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * WebP image codec: the RIFF container (WebP Container Specification, RFC
 * 9649 section 2) over the VP8L lossless decoder (xx_webp_vp8l.c) and the VP8
 * lossy key-frame decoder (xx_webp_vp8.c).
 *
 * Load: simple lossy ("VP8 "), simple lossless ("VP8L") and extended ("VP8X")
 * files; the ALPH chunk of lossy images (raw or lossless-compressed, the
 * horizontal / vertical / gradient filters); animations (ANIM / ANMF).
 *
 * Animation frames are composed the way the container specifies (blend or
 * replace, dispose to background) and every xx_image frame is the complete
 * canvas as it is shown, with its duration: frame x / y are 0, dispose is 0
 * and blend is 1 (replace), so a viewer shows the frames one after another
 * (and xxvis_compose_frame returns them unchanged) without knowing WebP's
 * blending rules.  The canvas starts transparent and "dispose to background"
 * clears to transparent, as the reference decoder does; the ANIM background
 * colour is reported in xx_image.background.
 */

#include "xx_webp_internal.h"

#include <stdlib.h>
#include <string.h>

#define WEBP_FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define WEBP_MAX_TOTAL_PIXELS ((uint64_t)1 << 28) /* all composed animation frames together */

static int webp_probe(const uint8_t *d, size_t n)
{
    uint32_t t;
    if (n < 16 || memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "WEBP", 4) != 0) return 0;
    t = xx_image_rd_u32le(d + 12);
    return (t == WEBP_FOURCC('V', 'P', '8', ' ') || t == WEBP_FOURCC('V', 'P', '8', 'L') || t == WEBP_FOURCC('V', 'P', '8', 'X')) ? 100 : 60;
}

static inline uint32_t webp_u24(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16); }

/* Next chunk inside [*p, end): payload pointer and size; false at the end.  A
 * chunk cut by the end of the data is returned with what is there. */
static bool webp_chunk(const uint8_t *d, size_t end, size_t *p, uint32_t *fourcc, const uint8_t **data, size_t *size)
{
    size_t len;
    if (*p > end || end - *p < 8) return false;
    *fourcc = xx_image_rd_u32le(d + *p);
    len = xx_image_rd_u32le(d + *p + 4);
    *data = d + *p + 8;
    if (len > end - *p - 8) {
        *size = end - *p - 8;
        *p = end;
    } else {
        *size = len;
        *p += 8 + len;
        if ((len & 1) && *p < end) ++*p;
    }
    return true;
}

/* Decodes the alpha plane of an ALPH chunk into alpha[w * h]. */
static bool webp_decode_alpha(const uint8_t *d, size_t n, uint32_t w, uint32_t h, uint8_t *alpha)
{
    int method, filter;
    size_t count = (size_t)w * h;
    if (n < 1) return false;
    method = d[0] & 3;
    filter = (d[0] >> 2) & 3;
    memset(alpha, 0, count);
    if (method == 0) {
        size_t have = n - 1 < count ? n - 1 : count;
        memcpy(alpha, d + 1, have);
    } else if (method == 1) {
        uint32_t *argb = NULL, ww = w, hh = h;
        bool partial;
        if (xx_webp_vp8l_decode(d + 1, n - 1, true, &ww, &hh, (uint64_t)count, &argb, &partial) != XX_IMAGE_OK) return false;
        for (size_t i = 0; i < count; ++i) alpha[i] = (uint8_t)(argb[i] >> 8); /* the green channel carries alpha */
        free(argb);
    } else return false;
    if (filter) {
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t *row = alpha + (size_t)y * w, *up = row - w;
            for (uint32_t x = 0; x < w; ++x) {
                int pred;
                if (y == 0) pred = x ? row[x - 1] : 0;
                else if (x == 0) pred = up[0];
                else if (filter == 1) pred = row[x - 1];
                else if (filter == 2) pred = up[x];
                else {
                    pred = row[x - 1] + up[x] - up[x - 1];
                    pred = pred < 0 ? 0 : pred > 255 ? 255 : pred;
                }
                row[x] = (uint8_t)(row[x] + pred);
            }
        }
    }
    return true;
}

/* Decodes one still image (the chunks of a simple file, of a VP8X file or of
 * an ANMF frame, starting at p) into RGBA.  *lossy / *alpha describe it. */
static xx_image_status webp_decode_still(const uint8_t *d, size_t end, size_t p, uint64_t max_pixels, uint32_t *w, uint32_t *h, uint8_t **rgba, bool *lossy, bool *alpha)
{
    const uint8_t *alph = NULL, *data;
    size_t alph_size = 0, size;
    uint32_t fourcc;
    *rgba = NULL;
    while (webp_chunk(d, end, &p, &fourcc, &data, &size)) {
        if (fourcc == WEBP_FOURCC('A', 'L', 'P', 'H')) {
            alph = data;
            alph_size = size;
        } else if (fourcc == WEBP_FOURCC('V', 'P', '8', ' ')) {
            xx_image_status st = xx_webp_vp8_decode(data, size, w, h, max_pixels, rgba);
            if (st != XX_IMAGE_OK) return st;
            *lossy = true;
            if (alph) {
                uint8_t *a = (uint8_t *)malloc((size_t)*w * *h);
                if (!a) {
                    free(*rgba);
                    *rgba = NULL;
                    return XX_IMAGE_ERR_MEMORY;
                }
                if (webp_decode_alpha(alph, alph_size, *w, *h, a)) {
                    size_t count = (size_t)*w * *h;
                    for (size_t i = 0; i < count; ++i) (*rgba)[i * 4 + 3] = a[i];
                    *alpha = true;
                }
                free(a);
            }
            return XX_IMAGE_OK;
        } else if (fourcc == WEBP_FOURCC('V', 'P', '8', 'L')) {
            uint32_t *argb = NULL;
            bool partial, has_alpha = false;
            size_t count;
            uint8_t *out;
            xx_image_status st = xx_webp_vp8l_decode(data, size, false, w, h, max_pixels, &argb, &partial);
            if (st != XX_IMAGE_OK) return st;
            xx_webp_vp8l_info(data, size, w, h, &has_alpha);
            count = (size_t)*w * *h;
            out = (uint8_t *)malloc(count * 4);
            if (!out) {
                free(argb);
                return XX_IMAGE_ERR_MEMORY;
            }
            for (size_t i = 0; i < count; ++i) {
                uint32_t v = argb[i];
                out[i * 4] = (uint8_t)(v >> 16);
                out[i * 4 + 1] = (uint8_t)(v >> 8);
                out[i * 4 + 2] = (uint8_t)v;
                out[i * 4 + 3] = has_alpha ? (uint8_t)(v >> 24) : 255; /* without the header's alpha flag the image is opaque, as the reference decoder's users treat it */
            }
            free(argb);
            *rgba = out;
            *lossy = false;
            if (has_alpha) *alpha = true;
            return XX_IMAGE_OK;
        } else if (fourcc == WEBP_FOURCC('A', 'N', 'M', 'F')) break; /* not a still */
    }
    return XX_IMAGE_ERR_CORRUPT;
}

/* Non-premultiplied "source over" of one pixel, as the WebP reference animation decoder computes it. */
static inline void webp_blend(uint8_t *dst, const uint8_t *src)
{
    uint32_t sa = src[3];
    if (sa == 255) memcpy(dst, src, 4);
    else if (sa != 0) {
        uint32_t da = dst[3];
        uint32_t dfa = (da * (256 - sa)) >> 8;
        uint32_t ba = sa + dfa;
        uint32_t scale = ((uint32_t)1 << 24) / ba;
        for (int c = 0; c < 3; ++c) dst[c] = (uint8_t)(((src[c] * sa + dst[c] * dfa) * scale) >> 24);
        dst[3] = (uint8_t)ba;
    }
}

static xx_image_status webp_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t end, p = 12;
    uint32_t first, canvas_w = 0, canvas_h = 0, flags = 0;
    uint64_t max_pixels = xx_image_codec_max_pixels(o);
    bool lossy = false, alpha = false, animated = false;
    xx_image_status st;

    if (!webp_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    end = (size_t)xx_image_rd_u32le(d + 4) + 8;
    if (end > n || end < 12) end = n; /* a wrong RIFF size: use the data that is there */
    first = xx_image_rd_u32le(d + 12);
    if (first == WEBP_FOURCC('V', 'P', '8', 'X')) {
        if (end < 30 || xx_image_rd_u32le(d + 16) < 10) return XX_IMAGE_ERR_CORRUPT;
        flags = d[20];
        canvas_w = webp_u24(d + 24) + 1;
        canvas_h = webp_u24(d + 27) + 1;
        animated = (flags & 0x02) != 0;
        st = xx_image_check_dimensions(canvas_w, canvas_h, o);
        if (st != XX_IMAGE_OK) return st;
    }
    if (!animated) {
        uint32_t w = 0, h = 0;
        uint8_t *rgba = NULL;
        xx_image_frame *f;
        st = webp_decode_still(d, end, p, max_pixels, &w, &h, &rgba, &lossy, &alpha);
        if (st != XX_IMAGE_OK) return st;
        f = xx_image_add_frame(img, w, h);
        if (!f) {
            free(rgba);
            return XX_IMAGE_ERR_MEMORY;
        }
        memcpy(f->rgba, rgba, (size_t)w * h * 4);
        free(rgba);
        canvas_w = canvas_h = 0; /* the bitstream size rules */
    } else {
        uint32_t fourcc;
        const uint8_t *data;
        size_t size, count = (size_t)canvas_w * canvas_h;
        uint8_t *canvas = (uint8_t *)calloc(count, 4);
        uint32_t px = 0, py = 0, pw = 0, ph = 0; /* previous frame rectangle */
        bool prev_dispose = false;
        uint64_t total = 0;
        uint32_t nframes = 0;
        if (!canvas) return XX_IMAGE_ERR_MEMORY;
        while (webp_chunk(d, end, &p, &fourcc, &data, &size)) {
            if (fourcc == WEBP_FOURCC('A', 'N', 'I', 'M') && size >= 6) {
                /* stored blue, green, red, alpha */
                img->background = ((uint32_t)data[2] << 24) | ((uint32_t)data[1] << 16) | ((uint32_t)data[0] << 8) | data[3];
                img->loop_count = xx_image_rd_u16le(data + 4);
            } else if (fourcc == WEBP_FOURCC('A', 'N', 'M', 'F') && size >= 16) {
                uint32_t fx = webp_u24(data) * 2, fy = webp_u24(data + 3) * 2, fw = webp_u24(data + 6) + 1, fh = webp_u24(data + 9) + 1;
                uint32_t duration = webp_u24(data + 12), w = 0, h = 0;
                bool no_blend = (data[15] & 2) != 0, dispose = (data[15] & 1) != 0, fl = false, fa = false;
                uint8_t *rgba = NULL;
                xx_image_frame *f;
                ++nframes;
                if (o->first_frame_only && img->frame_count) continue;
                if (total + count > WEBP_MAX_TOTAL_PIXELS && img->frame_count) continue; /* too many frames to hold: the rest is only counted */
                if (prev_dispose) {
                    for (uint32_t y = py; y < canvas_h && y - py < ph; ++y)
                        if (px < canvas_w) memset(canvas + ((size_t)y * canvas_w + px) * 4, 0, (size_t)(pw > canvas_w - px ? canvas_w - px : pw) * 4);
                }
                /* a frame that fails to decode still takes its slot: the canvas is shown unchanged */
                if ((uint64_t)fw * fh <= max_pixels && webp_decode_still(data, size, 16, (uint64_t)fw * fh, &w, &h, &rgba, &fl, &fa) == XX_IMAGE_OK) {
                    if (fl) lossy = true;
                    for (uint32_t y = 0; y < h && y < fh && (uint64_t)fy + y < canvas_h; ++y) {
                        const uint8_t *src = rgba + (size_t)y * w * 4;
                        uint8_t *dst = canvas + ((size_t)(fy + y) * canvas_w) * 4;
                        for (uint32_t x = 0; x < w && x < fw && (uint64_t)fx + x < canvas_w; ++x) {
                            if (no_blend) memcpy(dst + ((size_t)fx + x) * 4, src + (size_t)x * 4, 4);
                            else webp_blend(dst + ((size_t)fx + x) * 4, src + (size_t)x * 4);
                        }
                    }
                    free(rgba);
                }
                f = xx_image_add_frame(img, canvas_w, canvas_h);
                if (!f) {
                    if (img->frame_count) break;
                    free(canvas);
                    return XX_IMAGE_ERR_MEMORY;
                }
                memcpy(f->rgba, canvas, count * 4);
                f->delay_ms = duration;
                f->blend = 1; /* the whole canvas: replaces the previous frame */
                total += count;
                px = fx;
                py = fy;
                pw = fw;
                ph = fh;
                prev_dispose = dispose;
            }
        }
        free(canvas);
        if (!img->frame_count) return XX_IMAGE_ERR_CORRUPT;
        img->info.frame_count = nframes;
        img->info.is_animated = true;
        alpha = true; /* the canvas starts transparent */
    }
    if (canvas_w && canvas_h) {
        img->width = canvas_w;
        img->height = canvas_h;
    }
    img->info.color_model = alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
    img->info.channels = alpha ? 4 : 3;
    img->info.bits_per_sample = 8;
    img->info.bits_per_pixel = alpha ? 32 : 24;
    img->info.has_alpha = alpha;
    img->info.is_compressed = true;
    img->info.is_lossy = lossy;
    XX_IMAGE_SET_STR(img->info.compression, lossy ? "VP8" : "VP8L");
    XX_IMAGE_SET_STR(img->info.color_space, "sRGB");
    if (!o->skip_metadata) {
        uint32_t fourcc;
        const uint8_t *data;
        size_t size;
        xx_image_add_prop_text(img, "WebP", "format", first == WEBP_FOURCC('V', 'P', '8', 'X') ? "extended" : lossy ? "lossy" : "lossless");
        if (first == WEBP_FOURCC('V', 'P', '8', 'X')) xx_image_add_prop_uint(img, "WebP", "VP8X flags", flags);
        if (animated) xx_image_add_prop_uint(img, "WebP", "loop count", img->loop_count);
        p = 12;
        while (webp_chunk(d, end, &p, &fourcc, &data, &size)) {
            if (fourcc == WEBP_FOURCC('I', 'C', 'C', 'P')) xx_image_add_prop_bytes(img, "WebP", "ICC profile", data, size > 65536 ? 65536 : size);
            else if (fourcc == WEBP_FOURCC('E', 'X', 'I', 'F')) xx_image_add_prop_bytes(img, "WebP", "EXIF", data, size > 65536 ? 65536 : size);
            else if (fourcc == WEBP_FOURCC('X', 'M', 'P', ' ')) xx_image_add_prop_bytes(img, "WebP", "XMP", data, size > 65536 ? 65536 : size);
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_webp = {"webp", "WebP", "webp", "image/webp", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                            0 /* a RIFF form: xxfclib reports the file as RIFF */, webp_probe, webp_load, NULL};
