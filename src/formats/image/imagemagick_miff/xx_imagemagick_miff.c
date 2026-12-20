/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Primary reference: https://imagemagick.org/miff/
 * MIFF1.0 uncompressed DirectClass RGB/sRGB8/16/32-bit images: complete bounded key/value descriptor, finite color metadata and exact interleaved raster rows;
 * concatenated images, indexed palettes, profiles and compression declined. Bounded32MiB input,4096 components and bounded work.
 * Every other ImageMagick MIFF (PseudoClass, Gray/CMYK, alpha, 8-64 bit, LSB, profiles, {comments}, quoted values,
 * RLE/Zip/BZip/other compression, several images) is validated by miff_general below: a strict key=value header
 * grammar ended by ':' Ctrl-Z, then profiles, colormap and pixels whose extent is checked exactly (None, RLE packet
 * walk, length-prefixed Zip/BZip chunks) up to the end of the file or the next image header. Those files export
 * each image's header and data as one member each.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/image/imagemagick_miff/xx_imagemagick_miff.h"
#include "../../common/xx_component_lexer.h"

static bool image_document_parse(Abstractformat *, pm_stream *, const uint8_t *, uint64_t, xx_pd_struct *);
static bool image_document_quick(Abstractformat *, uint64_t);
XX_COMPONENT_CHUNKED_READ_DRIVER(image_document, 33554432, if (ok) s->size = available;)
static bool image_document_quick(Abstractformat *f, uint64_t n)
{
    uint8_t b[13];
    return n >= 32 && pm_read(f, 0, b, 13) && component_tag(b, "id=ImageMagick", 13);
}
static bool image_document_miff_name(const uint8_t *b, uint64_t p, uint64_t z, const char *name)
{
    return z == xx_rt_strlen(name) && component_tag(b + p, name, (size_t)z);
}
static bool image_document_miff_uint(const uint8_t *b, uint64_t p, uint64_t z, uint32_t *value)
{
    uint32_t v = 0;
    uint64_t i;
    if (!z || z > 10) return false;
    for (i = 0; i < z; ++i) {
        unsigned d = b[p + i] - '0';
        if (d > 9 || v > (33554432U - d) / 10) return false;
        v = v * 10 + d;
    }
    *value = v;
    return true;
}
static bool image_document_miff_floats(const uint8_t *b, uint64_t p, uint64_t z, unsigned count, bool positive, xx_pd_struct *pd)
{
    component_lexer q = {b, p, p + z, pd, 0, false, true, false};
    unsigned i;
    double value;
    for (i = 0; i < count; ++i)
        if (!component_lexer_number_hash_cpp_comments(&q, &value) || (positive ? value <= 0 : value < 0) || value > 1) return false;
    return component_lexer_end_hash_cpp_comments(&q);
}
static bool image_document_parse_rgb(Abstractformat *f, pm_stream *s, const uint8_t *b, uint64_t n, xx_pd_struct *pd)
{
    uint64_t p = 0, at, kn, kz, vn, vz, stride;
    uint32_t seen = 0, w = 0, h = 0, depth = 8, alpha = 0, channels = 0, value, y;
    char label[48];
    static const char *const keys[] = {"id",           "version",          "class", "colors",      "alpha-trait",   "number-channels", "number-meta-channels",
                                       "channel-mask", "columns",          "rows",  "depth",       "colorspace",    "compression",     "quality",
                                       "page",         "rendering-intent", "gamma", "red-primary", "green-primary", "blue-primary",    "white-point"};
    if (n < 32 || !component_tag(b, "id=ImageMagick", 13)) return false;
    while (p < n && p < 16384) {
        unsigned key;
        while (p < n && (b[p] == 32 || b[p] == 9 || b[p] == 10 || b[p] == 13 || b[p] == 12)) ++p;
        if (p < n && b[p] == ':' && component_span(p, 2, n) && b[p + 1] == 26) {
            p += 2;
            break;
        }
        kn = p;
        while (p < n && component_lexer_identifier_char(b[p])) {
            if (p - kn > 63) return false;
            ++p;
        }
        kz = p - kn;
        if (!kz || p == n || b[p++] != '=') return false;
        vn = p;
        while (p < n && b[p] != 32 && b[p] != 9 && b[p] != 10 && b[p] != 13 && b[p] != 12) {
            if (b[p] < 33 || b[p] > 126 || p - vn > 255) return false;
            ++p;
        }
        vz = p - vn;
        if (!vz) return false;
        for (key = 0; key < 21 && !image_document_miff_name(b, kn, kz, keys[key]); ++key) {
        }
        if (key == 21 || (seen & (1U << key))) return false;
        seen |= 1U << key;
        switch (key) {
            case 0:
                if (kn || !image_document_miff_name(b, vn, vz, "ImageMagick")) return false;
                break;
            case 1:
                if (!image_document_miff_name(b, vn, vz, "1.0")) return false;
                break;
            case 2:
                if (!image_document_miff_name(b, vn, vz, "DirectClass")) return false;
                break;
            case 3:
            case 6:
                if (!image_document_miff_uint(b, vn, vz, &value) || value) return false;
                break;
            case 4:
                if (image_document_miff_name(b, vn, vz, "Undefined")) alpha = 0;
                else if (image_document_miff_name(b, vn, vz, "Blend")) alpha = 1;
                else return false;
                break;
            case 5:
                if (!image_document_miff_uint(b, vn, vz, &channels) || (channels != 3 && channels != 4)) return false;
                break;
            case 7: {
                uint64_t i;
                if (vz < 3 || vz > 18 || b[vn] != '0' || b[vn + 1] != 'x') return false;
                for (i = vn + 2; i < vn + vz; ++i)
                    if (!((b[i] >= '0' && b[i] <= '9') || (b[i] >= 'a' && b[i] <= 'f') || (b[i] >= 'A' && b[i] <= 'F'))) return false;
            } break;
            case 8:
                if (!image_document_miff_uint(b, vn, vz, &w) || !w || w > 8192) return false;
                break;
            case 9:
                if (!image_document_miff_uint(b, vn, vz, &h) || !h || h > 4095) return false;
                break;
            case 10:
                if (!image_document_miff_uint(b, vn, vz, &depth) || (depth != 8 && depth != 16 && depth != 32)) return false;
                break;
            case 11:
                if (!image_document_miff_name(b, vn, vz, "RGB") && !image_document_miff_name(b, vn, vz, "sRGB")) return false;
                break;
            case 12:
                if (!image_document_miff_name(b, vn, vz, "None")) return false;
                break;
            case 13:
                if (!image_document_miff_uint(b, vn, vz, &value) || value > 100) return false;
                break;
            case 14: {
                component_text_cursor q = {b, vn, vn + vz, 0, vn + vz, vn};
                int32_t width, height, x, yoff;
                uint64_t end;
                if (!component_text_integer_delimited(&q, &width)) /* geometry has explicit separators */ {
                    end = vn;
                    while (end < vn + vz && b[end] >= '0' && b[end] <= '9') ++end;
                    q.stop = end;
                    if (!component_text_integer_delimited(&q, &width) || end == vn + vz || b[end] != 'x') return false;
                    q.t = end + 1;
                    q.stop = vn + vz;
                } else return false;
                end = q.t;
                while (end < vn + vz && b[end] >= '0' && b[end] <= '9') ++end;
                q.stop = end;
                if (!component_text_integer_delimited(&q, &height) || end == vn + vz || (b[end] != '+' && b[end] != '-')) return false;
                q.t = end;
                q.stop = vn + vz;
                end = q.t + 1;
                while (end < vn + vz && b[end] >= '0' && b[end] <= '9') ++end;
                q.stop = end;
                if (!component_text_integer_delimited(&q, &x) || end == vn + vz) return false;
                q.t = end;
                q.stop = vn + vz;
                if (!component_text_integer_delimited(&q, &yoff) || q.t != q.stop || width < 1 || height < 1 || x < -8192 || x > 8192 || yoff < -8192 || yoff > 8192)
                    return false;
            } break;
            case 15:
                if (!image_document_miff_name(b, vn, vz, "Perceptual") && !image_document_miff_name(b, vn, vz, "Saturation") &&
                    !image_document_miff_name(b, vn, vz, "Relative") && !image_document_miff_name(b, vn, vz, "Absolute"))
                    return false;
                break;
            case 16:
                if (!image_document_miff_floats(b, vn, vz, 1, true, pd)) return false;
                break;
            default:
                if (!image_document_miff_floats(b, vn, vz, 2, false, pd)) return false;
                break;
        }
        if (xx_component_parser_stopped(pd)) return false;
    }
    at = p;
    if (at < 2 || at > 16384 || b[at - 2] != ':' || b[at - 1] != 26 || (seen & ((1U << 0) | (1U << 8) | (1U << 9))) != ((1U << 0) | (1U << 8) | (1U << 9)) ||
        (channels && channels != 3 + alpha) || (uint64_t)w * h > 8388608)
        return false;
    stride = (uint64_t)w * (3 + alpha) * (depth / 8);
    if (n - at != stride * h || !component_emit(f, s, "descriptor.miff", 0, at, n)) return false;
    for (y = 0; y < h; ++y) {
        xx_rt_snprintf(label, sizeof(label), "sample-row-%u.bin", y);
        if (xx_component_parser_stopped(pd) || !component_emit(f, s, label, at + (uint64_t)y * stride, stride, n)) return false;
    }
    return true;
}

/* General MIFF layout (see the file comment). */
#define MIFF_GEN_HEADER_LIMIT 1048576U
#define MIFF_GEN_IMAGES 2000U
typedef struct miff_gen_header {
    uint64_t columns, rows, colors, depth, profiles;
    bool pseudo, alpha, has_version, seen_columns, seen_rows;
    unsigned channels, compression; /* 0 None, 1 RLE, 2 Zip/BZip, 3 other */
} miff_gen_header;
static bool miff_gen_space(uint8_t c)
{
    return c == 32 || c == 9 || c == 10 || c == 13 || c == 12 || c == 11;
}
static bool miff_gen_starts(const uint8_t *b, uint64_t p, uint64_t n)
{
    return component_span(p, 14, n) && component_tag(b + p, "id=ImageMagick", 14);
}
static bool miff_gen_eq(const uint8_t *a, uint64_t an, const char *t)
{
    uint64_t i, tn = xx_rt_strlen(t);
    if (an != tn) return false;
    for (i = 0; i < an; ++i) {
        uint8_t c = a[i] >= 'A' && a[i] <= 'Z' ? (uint8_t)(a[i] + 32) : a[i], d = (uint8_t)t[i];
        if (d >= 'A' && d <= 'Z') d = (uint8_t)(d + 32);
        if (c != d) return false;
    }
    return true;
}
static bool miff_gen_prefix(const uint8_t *a, uint64_t an, const char *t)
{
    uint64_t tn = xx_rt_strlen(t);
    return an >= tn && miff_gen_eq(a, tn, t);
}
static bool miff_gen_uint(const uint8_t *v, uint64_t vn, uint64_t limit, uint64_t *out)
{
    uint64_t x = 0, i;
    if (!vn || vn > 12) return false;
    for (i = 0; i < vn; ++i) {
        if (v[i] < '0' || v[i] > '9') return false;
        x = x * 10 + (uint64_t)(v[i] - '0');
    }
    if (x > limit) return false;
    *out = x;
    return true;
}
/* Parses one header at *p; on success *p is just after ':' Ctrl-Z. */
static bool miff_gen_parse_header(const uint8_t *b, uint64_t n, uint64_t *p, miff_gen_header *h, xx_pd_struct *pd)
{
    uint64_t q = *p, start = *p;
    unsigned keys = 0;
    xx_mem_zero(h, sizeof(*h));
    h->depth = 8;
    if (!miff_gen_starts(b, q, n)) return false;
    while (q < n) {
        uint64_t kn, kz, vn, vz;
        uint8_t c = b[q];
        if (q - start > MIFF_GEN_HEADER_LIMIT || xx_component_parser_stopped(pd)) return false;
        if (miff_gen_space(c)) {
            ++q;
            continue;
        }
        if (c == ':') {
            if (q + 1 >= n || b[q + 1] != 26 || !keys) return false;
            *p = q + 2;
            return h->seen_columns && h->seen_rows;
        }
        if (c == '{') { /* comment */
            while (++q < n && b[q] != '}')
                if (!b[q]) return false;
            if (q >= n) return false;
            ++q;
            continue;
        }
        kn = q;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
        while (q < n && ((b[q] >= 'A' && b[q] <= 'Z') || (b[q] >= 'a' && b[q] <= 'z') || (b[q] >= '0' && b[q] <= '9') || b[q] == ':' || b[q] == '-' ||
                         b[q] == '_' || b[q] == '.'))
            if (++q - kn > 256) return false;
        kz = q - kn;
        if (q >= n || b[q] != '=') return false;
        ++q;
        if (q < n && (b[q] == '{' || b[q] == '"' || b[q] == '\'')) {
            uint8_t close = b[q] == '{' ? '}' : b[q];
            vn = ++q;
            while (q < n && b[q] != close)
                if (!b[q++]) return false;
            if (q >= n) return false;
            vz = q - vn;
            ++q;
        } else {
            vn = q;
            while (q < n && !miff_gen_space(b[q])) {
                if (b[q] < 33 || b[q] > 126 || q - vn > 4096) return false;
                ++q;
            }
            vz = q - vn;
            if (!vz) return false;
        }
        if (!keys && (!miff_gen_eq(b + kn, kz, "id") || !miff_gen_eq(b + vn, vz, "ImageMagick"))) return false;
        ++keys;
        if (miff_gen_eq(b + kn, kz, "columns")) {
            if (h->seen_columns || !miff_gen_uint(b + vn, vz, 1U << 24, &h->columns) || !h->columns) return false;
            h->seen_columns = true;
        } else if (miff_gen_eq(b + kn, kz, "rows")) {
            if (h->seen_rows || !miff_gen_uint(b + vn, vz, 1U << 24, &h->rows) || !h->rows) return false;
            h->seen_rows = true;
        } else if (miff_gen_eq(b + kn, kz, "depth")) {
            if (!miff_gen_uint(b + vn, vz, 64, &h->depth) || (h->depth != 8 && h->depth != 16 && h->depth != 32 && h->depth != 64)) return false;
        } else if (miff_gen_eq(b + kn, kz, "colors")) {
            if (!miff_gen_uint(b + vn, vz, 1U << 24, &h->colors)) return false;
        } else if (miff_gen_eq(b + kn, kz, "class")) {
            if (miff_gen_eq(b + vn, vz, "PseudoClass")) h->pseudo = true;
            else if (miff_gen_eq(b + vn, vz, "DirectClass")) h->pseudo = false;
            else return false;
        } else if (miff_gen_eq(b + kn, kz, "colorspace")) {
            h->channels = miff_gen_prefix(b + vn, vz, "gray") ? 1U : miff_gen_eq(b + vn, vz, "CMYK") ? 4U : 3U;
        } else if (miff_gen_eq(b + kn, kz, "alpha-trait")) {
            h->alpha = !miff_gen_eq(b + vn, vz, "Undefined");
        } else if (miff_gen_eq(b + kn, kz, "matte")) {
            h->alpha = miff_gen_eq(b + vn, vz, "True");
        } else if (miff_gen_eq(b + kn, kz, "version")) {
            h->has_version = true;
        } else if (miff_gen_prefix(b + kn, kz, "profile:") || miff_gen_prefix(b + kn, kz, "profile-")) {
            uint64_t len;
            if (!miff_gen_uint(b + vn, vz, (uint64_t)1 << 32, &len)) return false;
            h->profiles += len;
        } else if (miff_gen_eq(b + kn, kz, "compression")) {
            if (miff_gen_eq(b + vn, vz, "None") || miff_gen_eq(b + vn, vz, "Undefined")) h->compression = 0;
            else if (miff_gen_eq(b + vn, vz, "RLE") || miff_gen_eq(b + vn, vz, "RunlengthEncoded")) h->compression = 1;
            else if (miff_gen_eq(b + vn, vz, "Zip") || miff_gen_eq(b + vn, vz, "BZip")) h->compression = 2;
            else h->compression = 3;
        }
    }
    return false;
}
/* Validates one image's data from *p; on success *p is just after it. */
static bool miff_gen_data(const uint8_t *b, uint64_t n, uint64_t *p, const miff_gen_header *h, xx_pd_struct *pd)
{
    uint64_t at = *p, bytes = h->depth / 8, samples, packet, pixels = h->columns * h->rows;
    if (h->profiles > n - at) return false;
    at += h->profiles;
    if (h->pseudo) {
        if (!h->colors || h->colors > 65536 || (h->depth == 8 && h->colors > 256) || h->colors * 3 * bytes > n - at) return false;
        at += h->colors * 3 * bytes;
        samples = 1;
    } else samples = h->channels ? h->channels : 3;
    if (h->alpha) ++samples;
    packet = samples * bytes;
    if (pixels > ((uint64_t)1 << 40) / packet) return false;
    if (h->compression == 0) {
        if (pixels * packet > n - at) return false;
        at += pixels * packet;
    } else if (h->compression == 1) {
        uint64_t done = 0;
        while (done < pixels) {
            if (xx_component_parser_stopped(pd) || packet + 1 > n - at) return false;
            done += (uint64_t)b[at + packet] + 1U;
            at += packet + 1;
        }
        if (done != pixels) return false; /* a run never crosses the end of the image */
    } else if (h->compression == 2 && h->has_version) {
        unsigned chunks = 0;
        while (at < n && !miff_gen_starts(b, at, n)) {
            uint32_t len;
            if (xx_component_parser_stopped(pd) || 4 > n - at) return false;
            len = (uint32_t)b[at] << 24 | (uint32_t)b[at + 1] << 16 | (uint32_t)b[at + 2] << 8 | b[at + 3];
            if (!len || len > n - at - 4) return false;
            at += 4 + (uint64_t)len;
            ++chunks;
        }
        if (!chunks) return false;
    } else {
        if (at >= n) return false; /* one stream (or another codec) to the end */
        at = n;
    }
    *p = at;
    return true;
}
static bool miff_general(Abstractformat *f, pm_stream *s, const uint8_t *b, uint64_t n, xx_pd_struct *pd)
{
    uint64_t p = 0;
    unsigned images = 0;
    char label[48];
    while (p < n) {
        miff_gen_header h;
        uint64_t head = p, data;
        if (images >= MIFF_GEN_IMAGES || !miff_gen_parse_header(b, n, &p, &h, pd)) return false;
        data = p;
        if (!miff_gen_data(b, n, &p, &h, pd)) return false;
        xx_rt_snprintf(label, sizeof(label), "image-%u-header.miff", images);
        if (!component_emit(f, s, label, head, data - head, n)) return false;
        if (p > data) {
            xx_rt_snprintf(label, sizeof(label), "image-%u-data.bin", images);
            if (!component_emit(f, s, label, data, p - data, n)) return false;
        }
        ++images;
        while (p < n && (miff_gen_space(b[p]) || !b[p])) ++p;
        if (p < n && !miff_gen_starts(b, p, n)) return false;
    }
    return images > 0;
}
static bool image_document_parse(Abstractformat *f, pm_stream *s, const uint8_t *b, uint64_t n, xx_pd_struct *pd)
{
    if (image_document_parse_rgb(f, s, b, n, pd)) return true;
    return !s->count && !xx_component_parser_stopped(pd) && miff_general(f, s, b, n, pd);
}

void xx_imagemagick_miff_init(xx_imagemagick_miff *r, xx_io_device *d, int64_t at)
XX_PAYLOAD_INIT_BODY(r, d, at, XX_FILE_TYPE_IMAGEMAGICK_MIFF, "miff")
xx_imagemagick_miff *xx_imagemagick_miff_create(xx_io_device *d, int64_t at)
XX_ARCHIVE_CREATE_BODY(xx_imagemagick_miff, r, xx_imagemagick_miff_init, d, at)
void xx_imagemagick_miff_destroy(xx_imagemagick_miff *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_imagemagick_miff_free(xx_imagemagick_miff *r)
{
    if (r) {
        xx_imagemagick_miff_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_imagemagick_miff_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_imagemagick_miff_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
