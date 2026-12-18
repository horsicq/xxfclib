/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded XCF 8-bit decoder. Visible ordinary layers are composited bottom
 * to top. Unsupported blend/composite spaces and groups fail explicitly.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <stdlib.h>
#include <string.h>

#define XC_PIXEL_LIMIT UINT64_C(67108864)
#define XC_LAYER_LIMIT 1024
typedef struct xc_context {
    const uint8_t *d;
    size_t n;
    unsigned version, pointer_bytes, compression;
    uint32_t base, colors;
    uint8_t palette[768];
    uint64_t work;
    const xx_image_load_options *options;
} xc_context;
typedef struct xc_layer {
    uint32_t w, h, type, opacity, mode, visible, apply_mask;
    uint32_t composite_mode, composite_space, blend_space;
    int32_t x, y;
    size_t hierarchy, mask;
    bool group, floating, item_path, fractional_opacity, float_opacity_set;
} xc_layer;

static bool xc_word(xc_context *x, size_t *p, uint32_t *v)
{
    if (!xx_image_in_range(x->n, *p, 4)) return false;
    *v = xx_image_rd_u32be(x->d + *p); *p += 4;
    return true;
}
static bool xc_pointer(xc_context *x, size_t *p, size_t *v)
{
    uint64_t z;
    if (!xx_image_in_range(x->n, *p, x->pointer_bytes)) return false;
    z = xx_image_rd_u32be(x->d + *p);
    if (x->pointer_bytes == 8) z = (z << 32) | xx_image_rd_u32be(x->d + *p + 4);
    *p += x->pointer_bytes;
    if (z > x->n) return false;
    *v = (size_t)z;
    return true;
}
static xx_image_status xc_properties(xc_context *x, size_t *p, xc_layer *l)
{
    uint64_t seen = 0;
    for (unsigned count = 0; count < 1024; ++count) {
        uint32_t type, bytes, value = 0;
        const uint8_t *s;
        if (!xc_word(x, p, &type) || !xc_word(x, p, &bytes)) return XX_IMAGE_ERR_CORRUPT;
        if (!type) return bytes ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_OK;
        if (bytes > 16777216 || !xx_image_in_range(x->n, *p, bytes)) return XX_IMAGE_ERR_CORRUPT;
        if (type < 64) {
            if (seen & (UINT64_C(1) << type)) return XX_IMAGE_ERR_CORRUPT;
            seen |= UINT64_C(1) << type;
        }
        s = x->d + *p;
        if (bytes >= 4) value = xx_image_rd_u32be(s);
        if (!l && type == 1) {
            if (bytes < 4 || !value || value > 256 || bytes != 4 + value * 3) return XX_IMAGE_ERR_CORRUPT;
            x->colors = value; memcpy(x->palette, s + 4, value * 3);
        } else if (!l && type == 17) {
            if (bytes != 1) return XX_IMAGE_ERR_CORRUPT;
            if (s[0] > 2) return XX_IMAGE_ERR_UNSUPPORTED;
            x->compression = s[0];
        } else if (l) {
            switch (type) {
            case 5: l->floating = true; break;
            case 6:
                if (bytes != 4 || value > 255) return XX_IMAGE_ERR_CORRUPT;
                if (!l->float_opacity_set) l->opacity = value;
                break;
            case 7:
                if (bytes != 4) return XX_IMAGE_ERR_CORRUPT;
                l->mode = value; break;
            case 8: case 11:
                if (bytes != 4 || value > 1) return XX_IMAGE_ERR_CORRUPT;
                if (type == 8) l->visible = value; else l->apply_mask = value;
                break;
            case 15:
                if (bytes != 8) return XX_IMAGE_ERR_CORRUPT;
                /* memcpy avoids implementation-defined unsigned-to-signed casts. */
                value = xx_image_rd_u32be(s); memcpy(&l->x, &value, 4);
                value = xx_image_rd_u32be(s + 4); memcpy(&l->y, &value, 4);
                break;
            case 29: l->group = true; break;
            case 30: l->item_path = bytes != 0; break;
            case 33: {
                float opacity;
                if (bytes != 4) return XX_IMAGE_ERR_CORRUPT;
                memcpy(&opacity, &value, 4);
                if (!(opacity >= 0.0f && opacity <= 1.0f)) return XX_IMAGE_ERR_CORRUPT;
                l->opacity = (uint32_t)(opacity * 255.0f + 0.5f);
                l->float_opacity_set = true;
                /* This RGBA8 compositor cannot preserve sub-byte opacity. */
                opacity = opacity * 255.0f - (float)l->opacity;
                l->fractional_opacity = opacity > 0.0001f || opacity < -0.0001f;
                break;
            }
            case 35: case 36: case 37:
                if (bytes != 4) return XX_IMAGE_ERR_CORRUPT;
                if (type == 35) l->composite_mode = value;
                else if (type == 36) l->composite_space = value;
                else l->blend_space = value;
                break;
            default: break; /* bounded non-rendering editing metadata */
            }
        }
        *p += bytes;
    }
    return XX_IMAGE_ERR_LIMIT;
}
static xx_image_status xc_read_layer(xc_context *x, size_t at, bool layer, xc_layer *l)
{
    uint32_t length;
    xx_image_status st;
    memset(l, 0, sizeof(*l)); l->opacity = 255; l->visible = 1; l->apply_mask = 1;
    if (!at || !xc_word(x, &at, &l->w) || !xc_word(x, &at, &l->h)) return XX_IMAGE_ERR_CORRUPT;
    st = xx_image_check_dimensions(l->w, l->h, x->options);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)l->w * l->h > XC_PIXEL_LIMIT) return XX_IMAGE_ERR_LIMIT;
    if (layer && (!xc_word(x, &at, &l->type) || l->type > 5 || l->type / 2 != x->base)) return XX_IMAGE_ERR_CORRUPT;
    if (!xc_word(x, &at, &length) || length > 65536 || !xx_image_in_range(x->n, at, length) || (length && x->d[at + length - 1]))
        return XX_IMAGE_ERR_CORRUPT;
    at += length;
    st = xc_properties(x, &at, l);
    if (st != XX_IMAGE_OK) return st;
    if (!xc_pointer(x, &at, &l->hierarchy) || (layer && !xc_pointer(x, &at, &l->mask))) return XX_IMAGE_ERR_CORRUPT;
    return XX_IMAGE_OK;
}
static xx_image_status xc_tile(xc_context *x, size_t at, size_t end, uint32_t pixels, unsigned bpp, uint8_t *out)
{
    size_t bytes = (size_t)pixels * bpp;
    if (!at || at >= end || end > x->n) return XX_IMAGE_ERR_CORRUPT;
    if (!x->compression) {
        if (!xx_image_in_range(end, at, bytes)) return XX_IMAGE_ERR_CORRUPT;
        memcpy(out, x->d + at, bytes);
    } else if (x->compression == 2) {
        uint8_t *raw = NULL;
        size_t length = 0, span = end - at;
        xx_image_status st;
        /* A tile has at most 16384 decoded bytes; this caps malformed stream
         * scanning even when the last tile has no following tile pointer. */
        if (span > bytes * 2 + 4096) span = bytes * 2 + 4096;
        st = xx_image_zlib_inflate(x->d + at, span, bytes, bytes, &raw, &length);
        if (st != XX_IMAGE_OK) { free(raw); return st; }
        if (length != bytes) { free(raw); return XX_IMAGE_ERR_CORRUPT; }
        memcpy(out, raw, bytes); free(raw);
    } else {
        for (unsigned c = 0; c < bpp; ++c) {
            uint32_t done = 0;
            while (done < pixels) {
                uint32_t count;
                uint8_t code;
                if (!xx_image_in_range(end, at, 1)) return XX_IMAGE_ERR_CORRUPT;
                code = x->d[at++];
                if (code == 127 || code == 128) {
                    if (!xx_image_in_range(end, at, 2)) return XX_IMAGE_ERR_CORRUPT;
                    count = xx_image_rd_u16be(x->d + at); at += 2;
                } else count = code < 128 ? (uint32_t)code + 1 : 256U - code;
                if (!count || count > pixels - done) return XX_IMAGE_ERR_CORRUPT;
                if (code < 128) {
                    uint8_t value;
                    if (!xx_image_in_range(end, at, 1)) return XX_IMAGE_ERR_CORRUPT;
                    value = x->d[at++];
                    for (uint32_t i = 0; i < count; ++i) out[((size_t)done + i) * bpp + c] = value;
                } else {
                    if (!xx_image_in_range(end, at, count)) return XX_IMAGE_ERR_CORRUPT;
                    for (uint32_t i = 0; i < count; ++i) out[((size_t)done + i) * bpp + c] = x->d[at++];
                }
                done += count;
            }
        }
    }
    return XX_IMAGE_OK;
}
static xx_image_status xc_pixels(xc_context *x, const xc_layer *l, unsigned bpp, uint8_t **out)
{
    size_t at = l->hierarchy, level, table;
    uint32_t w, h, stored_bpp, cols, rows;
    size_t pixels = (size_t)l->w * l->h;
    uint8_t *data;
    uint8_t tile[64 * 64 * 4];
    xx_image_status st;
    if (x->work > XC_PIXEL_LIMIT - pixels) return XX_IMAGE_ERR_LIMIT;
    x->work += pixels;
    data = (uint8_t *)calloc(pixels, bpp);
    if (!data) return XX_IMAGE_ERR_MEMORY;
    *out = data;
    if (!at) return XX_IMAGE_OK;
    if (!xc_word(x, &at, &w) || !xc_word(x, &at, &h) || !xc_word(x, &at, &stored_bpp) ||
        w != l->w || h != l->h || stored_bpp != bpp || !xc_pointer(x, &at, &level) || !level) return XX_IMAGE_ERR_CORRUPT;
    at = level;
    if (!xc_word(x, &at, &w) || !xc_word(x, &at, &h) || w != l->w || h != l->h) return XX_IMAGE_ERR_CORRUPT;
    table = at;
    if (!xc_pointer(x, &at, &level)) return XX_IMAGE_ERR_CORRUPT;
    if (!level) return XX_IMAGE_OK; /* unallocated all-zero drawable */
    cols = (l->w + 63) / 64; rows = (l->h + 63) / 64;
    if (!xx_image_in_range(x->n, table, ((size_t)cols * rows + 1) * x->pointer_bytes)) return XX_IMAGE_ERR_CORRUPT;
    for (uint32_t ty = 0; ty < rows; ++ty) for (uint32_t tx = 0; tx < cols; ++tx) {
        uint32_t tw = l->w - tx * 64, th = l->h - ty * 64;
        size_t p = table + ((size_t)ty * cols + tx) * x->pointer_bytes;
        size_t begin, end;
        if (tw > 64) tw = 64;
        if (th > 64) th = 64;
        if (!xc_pointer(x, &p, &begin) || !begin || !xc_pointer(x, &p, &end)) return XX_IMAGE_ERR_CORRUPT;
        if ((size_t)ty * cols + tx + 1 == (size_t)cols * rows) {
            if (end) return XX_IMAGE_ERR_CORRUPT;
            end = x->n;
        } else if (!end || end <= begin) return XX_IMAGE_ERR_CORRUPT;
        st = xc_tile(x, begin, end, tw * th, bpp, tile);
        if (st != XX_IMAGE_OK) return st;
        for (uint32_t row = 0; row < th; ++row)
            memcpy(data + (((size_t)ty * 64 + row) * l->w + tx * 64) * bpp, tile + (size_t)row * tw * bpp, (size_t)tw * bpp);
    }
    return XX_IMAGE_OK;
}
static xx_image_status xc_composite(xc_context *x, const xc_layer *l, xx_image_frame *f)
{
    uint8_t *data = NULL, *mask = NULL;
    unsigned bpp = l->type < 2 ? 3 + (l->type & 1) : 1 + (l->type & 1);
    xx_image_status st;
    /* Legacy normal uses encoded RGB. Modern normal is accepted only with
     * an explicit encoded-RGB composite space; AUTO may mean linear RGB. */
    if (l->floating || l->group || l->item_path || l->fractional_opacity ||
        (l->mode != 0 && l->mode != 28) || l->composite_mode > 1 ||
        (l->composite_space != 0 && l->composite_space != 2 && l->composite_space != 4) ||
        (l->blend_space != 0 && l->blend_space != 2 && l->blend_space != 4) ||
        (l->mode == 28 && l->composite_space == 0)) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xc_pixels(x, l, bpp, &data);
    if (st != XX_IMAGE_OK) goto done;
    if (l->mask && l->apply_mask) {
        xc_layer m;
        st = xc_read_layer(x, l->mask, false, &m);
        if (st != XX_IMAGE_OK) goto done;
        if (m.w != l->w || m.h != l->h || m.group || m.floating) { st = XX_IMAGE_ERR_UNSUPPORTED; goto done; }
        st = xc_pixels(x, &m, 1, &mask);
        if (st != XX_IMAGE_OK) goto done;
    }
    for (uint32_t sy = 0; sy < l->h; ++sy) {
        int64_t dy = (int64_t)l->y + sy;
        if (dy < 0 || dy >= f->height) continue;
        for (uint32_t sx = 0; sx < l->w; ++sx) {
            int64_t dx = (int64_t)l->x + sx;
            size_t index = (size_t)sy * l->w + sx;
            const uint8_t *s = data + index * bpp;
            uint8_t rgb[3], *dst;
            uint32_t a, da, denominator;
            if (dx < 0 || dx >= f->width) continue;
            if (l->type < 2) { rgb[0] = s[0]; rgb[1] = s[1]; rgb[2] = s[2]; }
            else if (l->type < 4) rgb[0] = rgb[1] = rgb[2] = s[0];
            else {
                if (s[0] >= x->colors) { st = XX_IMAGE_ERR_CORRUPT; goto done; }
                memcpy(rgb, x->palette + s[0] * 3, 3);
            }
            a = (l->type & 1) ? s[bpp - 1] : 255;
            a = (a * l->opacity + 127) / 255;
            if (mask) a = (a * mask[index] + 127) / 255;
            if (!a) continue;
            dst = f->rgba + ((size_t)dy * f->width + (size_t)dx) * 4;
            da = dst[3]; denominator = a * 255 + da * (255 - a);
            for (unsigned c = 0; c < 3; ++c)
                dst[c] = (uint8_t)(((uint32_t)rgb[c] * a * 255 + (uint32_t)dst[c] * da * (255 - a) + denominator / 2) / denominator);
            dst[3] = (uint8_t)((denominator + 127) / 255);
        }
    }
    st = XX_IMAGE_OK;
done:
    free(mask); free(data);
    return st;
}
static int xcf_version(const uint8_t *d, size_t n)
{
    if (n < 26 || memcmp(d, "gimp xcf ", 9) || d[13]) return -1;
    if (!memcmp(d + 9, "file", 4)) return 0;
    if (d[9] != 'v' || d[10] < '0' || d[10] > '9' || d[11] < '0' || d[11] > '9' || d[12] < '0' || d[12] > '9') return -1;
    return (d[10] - '0') * 100 + (d[11] - '0') * 10 + d[12] - '0';
}
static int xcf_probe(const uint8_t *d, size_t n)
{
    return xcf_version(d, n) >= 0 && xx_image_rd_u32be(d + 14) && xx_image_rd_u32be(d + 18) && xx_image_rd_u32be(d + 22) <= 2 ? 100 : 0;
}
static xx_image_status xcf_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    xc_context x;
    size_t at = 26, offsets[XC_LAYER_LIMIT], offset;
    uint32_t w, h, precision;
    unsigned layers = 0;
    int version = xcf_version(d, n);
    xx_image_status st;
    xx_image_frame *f;
    if (version < 0) return XX_IMAGE_ERR_FORMAT;
    if (version > 13) return XX_IMAGE_ERR_UNSUPPORTED;
    memset(&x, 0, sizeof(x)); x.d = d; x.n = n; x.options = o; x.version = (unsigned)version;
    x.pointer_bytes = version >= 11 ? 8 : 4; x.compression = 1;
    w = xx_image_rd_u32be(d + 14); h = xx_image_rd_u32be(d + 18); x.base = xx_image_rd_u32be(d + 22);
    if (x.base > 2) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > XC_PIXEL_LIMIT) return XX_IMAGE_ERR_LIMIT;
    if (version >= 4) {
        if (!xc_word(&x, &at, &precision)) return XX_IMAGE_ERR_CORRUPT;
        if ((version == 4 && precision != 0) || (version >= 5 && precision != 150)) return XX_IMAGE_ERR_UNSUPPORTED;
    }
    st = xc_properties(&x, &at, NULL);
    if (st != XX_IMAGE_OK) return st;
    if (x.base == 2 && !x.colors) return XX_IMAGE_ERR_CORRUPT;
    for (;;) {
        if (!xc_pointer(&x, &at, &offset)) return XX_IMAGE_ERR_CORRUPT;
        if (!offset) break;
        if (layers == XC_LAYER_LIMIT) return XX_IMAGE_ERR_LIMIT;
        offsets[layers++] = offset;
    }
    /* Channels are editing data; bound and validate the directory itself. */
    for (unsigned c = 0;; ++c) {
        if (c > XC_LAYER_LIMIT) return XX_IMAGE_ERR_LIMIT;
        if (!xc_pointer(&x, &at, &offset)) return XX_IMAGE_ERR_CORRUPT;
        if (!offset) break;
    }
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (unsigned i = layers; i > 0; --i) {
        xc_layer l;
        st = xc_read_layer(&x, offsets[i - 1], true, &l);
        if (st != XX_IMAGE_OK) return st;
        /* Reject groups even when hidden, since descendants may be visible. */
        if (l.group || l.item_path) return XX_IMAGE_ERR_UNSUPPORTED;
        if (!l.visible || !l.opacity) continue;
        st = xc_composite(&x, &l, f);
        if (st != XX_IMAGE_OK) return st;
    }
    img->info.color_model = XX_IMAGE_COLOR_RGBA;
    img->info.bits_per_sample = 8; img->info.bits_per_pixel = 32; img->info.channels = 4;
    img->info.has_alpha = true; img->info.layer_count = layers; img->info.is_compressed = x.compression != 0;
    XX_IMAGE_SET_STR(img->info.compression, x.compression == 0 ? "none" : x.compression == 1 ? "XCF RLE" : "zlib");
    if (x.colors) {
        img->palette_count = x.colors; img->info.palette_entries = x.colors;
        for (uint32_t i = 0; i < x.colors; ++i) img->palette[i] = ((uint32_t)x.palette[i * 3] << 24) |
            ((uint32_t)x.palette[i * 3 + 1] << 16) | ((uint32_t)x.palette[i * 3 + 2] << 8) | 255;
    }
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "XCF", "version", (unsigned)version);
        xx_image_add_prop_uint(img, "XCF", "layers", layers);
    }
    return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_gimp_xcf = {
    "gimp_xcf", "GIMP XCF", "xcf", "image/x-xcf",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_GIMP_XCF, xcf_probe, xcf_load, NULL
};
