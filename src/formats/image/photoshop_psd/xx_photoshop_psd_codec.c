/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * PSD/PSB merged raster: bitmap, gray, indexed, RGB, CMYK; raw/PackBits.
 * ZIP without prediction is accepted through the common bounded inflater.
 * Samples are converted to RGBA8; 16-bit samples retain their high byte.
 */
#include "../xx_layered_internal.h"

static int ps_probe(const uint8_t *d, size_t n)
{
    unsigned v, c, b, m, i;
    uint32_t w, h;
    if (n < 26 || memcmp(d, "8BPS", 4)) return 0;
    v = xx_image_rd_u16be(d + 4);
    for (i = 6; i < 12; ++i) if (d[i]) return 0;
    c = xx_image_rd_u16be(d + 12); b = xx_image_rd_u16be(d + 22); m = xx_image_rd_u16be(d + 24);
    w = xx_image_rd_u32be(d + 18); h = xx_image_rd_u32be(d + 14);
    return (v == 1 || v == 2) && c && c <= 56 && w && h &&
        w <= (v == 1 ? 30000U : 300000U) && h <= (v == 1 ? 30000U : 300000U) &&
        (b == 1 || b == 8 || b == 16 || b == 32) && m <= 9 ? 100 : 0;
}

static bool ps_section(const uint8_t *d, size_t n, size_t *p, bool wide, size_t *start, size_t *len)
{
    uint64_t z;
    unsigned unit = wide ? 8 : 4;
    if (!xx_image_in_range(n, *p, unit)) return false;
    z = xx_image_rd_u32be(d + *p);
    if (wide) z = (z << 32) | xx_image_rd_u32be(d + *p + 4);
    *p += unit;
    if (z > n - *p) return false;
    *start = *p; *len = (size_t)z; *p += (size_t)z;
    return true;
}


/* Extra frames are isolated simple normal RGB/gray layers, in file order.
 * Complex layers keep the merged raster available without approximating them. */
typedef struct ps_layer {
    uint32_t w, h;
    int32_t x, y;
    unsigned channels, opacity;
    int ids[5];
    size_t sizes[5], offsets[5];
} ps_layer;

static xx_image_status ps_simple_layers(const uint8_t *d, size_t n, size_t start, size_t len,
                                        unsigned version, unsigned bits, unsigned mode,
                                        const xx_image_load_options *o, xx_image *img)
{
    size_t p = start, at, size, end, budget = 0;
    unsigned count, colors = mode == 3 ? 3 : 1;
    ps_layer *layers;
    xx_image_status status = XX_IMAGE_OK;
    if (!len || (mode != 1 && mode != 3) || bits == 1) return XX_IMAGE_OK;
    if (!ps_section(d, start + len, &p, version == 2, &at, &size)) return XX_IMAGE_ERR_CORRUPT;
    if (!size) return XX_IMAGE_OK;
    if (size < 2) return XX_IMAGE_ERR_CORRUPT;
    end = at + size;
    { int c = (int16_t)xx_image_rd_u16be(d + at); count = (unsigned)(c < 0 ? -c : c); }
    if (!count || count > 256) return XX_IMAGE_OK;
    layers = (ps_layer *)calloc(count, sizeof(*layers));
    if (!layers) return XX_IMAGE_ERR_MEMORY;
    p = at + 2;
    for (unsigned i = 0; i < count; ++i) {
        ps_layer *l = layers + i;
        int64_t top, left, bottom, right;
        unsigned seen = 0;
        size_t extra;
        if (!xx_image_in_range(end, p, 18)) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
        top = (int32_t)xx_image_rd_u32be(d + p); left = (int32_t)xx_image_rd_u32be(d + p + 4);
        bottom = (int32_t)xx_image_rd_u32be(d + p + 8); right = (int32_t)xx_image_rd_u32be(d + p + 12);
        l->channels = xx_image_rd_u16be(d + p + 16); p += 18;
        if (bottom <= top || right <= left || bottom - top > 300000 || right - left > 300000 ||
            !l->channels || l->channels > 5) goto done;
        l->w = (uint32_t)(right - left); l->h = (uint32_t)(bottom - top); l->x = (int32_t)left; l->y = (int32_t)top;
        if (xx_image_check_dimensions(l->w, l->h, o) != XX_IMAGE_OK ||
            (uint64_t)l->w * l->h > ((uint64_t)1 << 26) - budget) goto done;
        budget += (size_t)l->w * l->h;
        for (unsigned c = 0; c < l->channels; ++c) {
            size_t unit = version == 2 ? 10 : 6;
            uint64_t z;
            int id;
            if (!xx_image_in_range(end, p, unit)) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
            id = (int16_t)xx_image_rd_u16be(d + p);
            z = xx_image_rd_u32be(d + p + 2);
            if (version == 2) z = (z << 32) | xx_image_rd_u32be(d + p + 6);
            if (id < -1 || id >= (int)colors || (seen & (1U << (id + 1)))) goto done;
            seen |= 1U << (id + 1);
            if (z < 2 || z > n) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
            l->ids[c] = id; l->sizes[c] = (size_t)z; p += unit;
        }
        if ((seen >> 1) != (1U << colors) - 1) goto done;
        if (!xx_image_in_range(end, p, 16)) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
        if (memcmp(d + p, "8BIMnorm", 8) || d[p + 9]) goto done;
        l->opacity = d[p + 8]; extra = xx_image_rd_u32be(d + p + 12); p += 16;
        if (extra < 12 || !xx_image_in_range(end, p, extra)) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
        if (xx_image_rd_u32be(d + p)) goto done; /* layer mask */
        p += extra;
    }
    for (unsigned i = 0; i < count; ++i) for (unsigned c = 0; c < layers[i].channels; ++c) {
        size_t z = layers[i].sizes[c];
        if (!xx_image_in_range(end, p, z)) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
        layers[i].offsets[c] = p;
        if (xx_image_rd_u16be(d + p) > 2) goto done;
        p += z;
    }
    /* Photoshop writers also align the layer-info payload to four bytes. */
    if (end - p > 3) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
    while (p < end) if (d[p++]) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
    img->info.frame_count = count + 1;
    for (unsigned i = 0; i < count; ++i) {
        if (layers[i].opacity != 255) img->info.has_alpha = true;
        for (unsigned c = 0; c < layers[i].channels; ++c)
            if (layers[i].ids[c] == -1) img->info.has_alpha = true;
    }
    if (o->first_frame_only) goto done;
    for (unsigned i = 0; i < count; ++i) {
        ps_layer *l = layers + i;
        size_t pixels = (size_t)l->w * l->h, row = (size_t)l->w * (bits / 8), total = row * l->h;
        xx_image_frame *f = xx_image_add_frame(img, l->w, l->h);
        if (!f) { status = XX_IMAGE_ERR_MEMORY; goto done; }
        f->x = l->x; f->y = l->y;
        for (size_t j = 0; j < pixels; ++j) f->rgba[j * 4 + 3] = 255;
        for (unsigned c = 0; c < l->channels; ++c) {
            size_t pos = l->offsets[c], z = l->sizes[c] - 2, got = 0;
            unsigned comp = xx_image_rd_u16be(d + pos);
            uint8_t *raw = NULL;
            pos += 2;
            if (comp == 2) {
                status = xx_image_zlib_inflate(d + pos, z, total, total, &raw, &got);
                if (status != XX_IMAGE_OK) goto done;
                if (got != total) { free(raw); status = XX_IMAGE_ERR_CORRUPT; goto done; }
            } else {
                if (!comp && z != total) { status = XX_IMAGE_ERR_CORRUPT; goto done; }
                raw = (uint8_t *)malloc(total);
                if (!raw) { status = XX_IMAGE_ERR_MEMORY; goto done; }
                if (!comp) memcpy(raw, d + pos, total);
                else if (!xl_rows(d + pos, z, raw, row, l->h, version == 2, &got) || got != z) {
                    free(raw); status = XX_IMAGE_ERR_CORRUPT; goto done;
                }
            }
            for (size_t j = 0; j < pixels; ++j) {
                unsigned v = raw[j * (bits / 8)];
                int id = l->ids[c];
                if (id == -1) f->rgba[j * 4 + 3] = (uint8_t)v;
                else if (colors == 1) f->rgba[j * 4] = f->rgba[j * 4 + 1] = f->rgba[j * 4 + 2] = (uint8_t)v;
                else f->rgba[j * 4 + id] = (uint8_t)v;
            }
            free(raw);
        }
        for (size_t j = 0; j < pixels; ++j) f->rgba[j * 4 + 3] = (uint8_t)((f->rgba[j * 4 + 3] * l->opacity + 127) / 255);
    }
done:
    free(layers);
    return status;
}


static bool ps_transparency(const uint8_t *d, size_t start, size_t len, int *index)
{
    size_t p = start, end = start + len;
    while (p < end) {
        unsigned id;
        size_t name, z;
        if (!xx_image_in_range(end, p, 7) || memcmp(d + p, "8BIM", 4)) return false;
        id = xx_image_rd_u16be(d + p + 4);
        name = ((size_t)d[p + 6] + 2) & ~(size_t)1;
        p += 6;
        if (!xx_image_in_range(end, p, name + 4)) return false;
        p += name; z = xx_image_rd_u32be(d + p); p += 4;
        if (!xx_image_in_range(end, p, z + (z & 1))) return false;
        if (id == 1047) {
            if (z != 2 || xx_image_rd_u16be(d + p) > 255) return false;
            *index = xx_image_rd_u16be(d + p);
        }
        p += z + (z & 1);
    }
    return true;
}

static xx_image_status ps_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    unsigned version, channels, bits, mode, colors, comp;
    uint32_t w, h;
    size_t p = 26, pal, paln, res, reslen, start, len, row, plane, total, used;
    int transparent = -1;
    uint8_t *raw = NULL;
    xx_image_frame *f;
    xx_image_status st;
    bool alpha = false;
    if (!ps_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    version = xx_image_rd_u16be(d + 4); channels = xx_image_rd_u16be(d + 12);
    h = xx_image_rd_u32be(d + 14); w = xx_image_rd_u32be(d + 18);
    bits = xx_image_rd_u16be(d + 22); mode = xx_image_rd_u16be(d + 24);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (bits == 32 || mode > 4 || (bits == 1 && mode != 0) || (mode == 0 && bits != 1) || (mode == 2 && bits != 8))
        return XX_IMAGE_ERR_UNSUPPORTED;
    colors = mode == 3 ? 3 : mode == 4 ? 4 : 1;
    if (channels < colors || (bits == 1 && channels != 1)) return XX_IMAGE_ERR_CORRUPT;
    if (!ps_section(d, n, &p, false, &pal, &paln) || (mode == 2 && paln != 768) ||
        !ps_section(d, n, &p, false, &res, &reslen) ||
        !ps_section(d, n, &p, version == 2, &start, &len)) return XX_IMAGE_ERR_CORRUPT;
    if (!ps_transparency(d, res, reslen, &transparent)) return XX_IMAGE_ERR_CORRUPT;
    /* A negative layer count marks the first extra merged channel as transparency.
     * Other extra channels are auxiliary masks, not merged transparency. */
    /* Auxiliary alpha channels are not merged transparency without the negative count marker. */
    if (len) {
        size_t q = start, ls, ln;
        if (!ps_section(d, start + len, &q, version == 2, &ls, &ln)) return XX_IMAGE_ERR_CORRUPT;
        if (ln) {
            int count;
            if (ln < 2) return XX_IMAGE_ERR_CORRUPT;
            count = (int16_t)xx_image_rd_u16be(d + ls);
            img->info.layer_count = (uint32_t)(count < 0 ? -count : count);
            alpha = count < 0 && channels > colors;
        }
    }
    if (!xx_image_in_range(n, p, 2)) return XX_IMAGE_ERR_CORRUPT;
    comp = xx_image_rd_u16be(d + p); p += 2;
    if (comp > 2) return XX_IMAGE_ERR_UNSUPPORTED;
    row = ((size_t)w * bits + 7) / 8;
    plane = row * h;
    if (plane > ((size_t)1 << 29) / channels) return XX_IMAGE_ERR_LIMIT;
    total = plane * channels;
    if (comp == 2) {
        size_t got;
        st = xx_image_zlib_inflate(d + p, n - p, total, total, &raw, &got);
        if (st != XX_IMAGE_OK) return st;
        if (got != total) { free(raw); return XX_IMAGE_ERR_CORRUPT; }
    } else {
        if (!comp && !xx_image_in_range(n, p, total)) return XX_IMAGE_ERR_CORRUPT;
        raw = (uint8_t *)malloc(total);
        if (!raw) return XX_IMAGE_ERR_MEMORY;
        if (!comp) memcpy(raw, d + p, total);
        else if (!xl_rows(d + p, n - p, raw, row, (size_t)h * channels, version == 2, &used)) {
            free(raw); return XX_IMAGE_ERR_CORRUPT;
        }
    }
    f = xx_image_add_frame(img, w, h);
    if (!f) { free(raw); return XX_IMAGE_ERR_MEMORY; }
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
        size_t i = (size_t)y * w + x, at = (size_t)y * row + (bits == 1 ? x / 8 : (size_t)x * (bits / 8));
        uint8_t *out = f->rgba + i * 4;
        if (mode == 0) out[0] = out[1] = out[2] = (raw[at] & (128U >> (x & 7))) ? 0 : 255;
        else if (mode == 1) out[0] = out[1] = out[2] = raw[at];
        else if (mode == 2) {
            unsigned index = raw[at];
            out[0] = d[pal + index]; out[1] = d[pal + 256 + index]; out[2] = d[pal + 512 + index];
        } else if (mode == 3) {
            out[0] = raw[at]; out[1] = raw[plane + at]; out[2] = raw[plane * 2 + at];
        } else {
            unsigned k = raw[plane * 3 + at];
            if (bits == 16) {
                uint32_t k16 = xx_image_rd_u16be(raw + plane * 3 + at);
                for (unsigned c = 0; c < 3; ++c) {
                    uint32_t sample = xx_image_rd_u16be(raw + plane * c + at);
                    out[c] = (uint8_t)(((sample * k16) / 65535U) >> 8);
                }
            } else {
                out[0] = (uint8_t)((raw[at] * k + 127) / 255);
                out[1] = (uint8_t)((raw[plane + at] * k + 127) / 255);
                out[2] = (uint8_t)((raw[plane * 2 + at] * k + 127) / 255);
            }
        }
        out[3] = alpha ? raw[colors * plane + at] : (mode == 2 && raw[at] == transparent ? 0 : 255);
    }
    free(raw);
    img->info.bits_per_sample = bits; img->info.bits_per_pixel = bits * channels;
    img->info.channels = channels; img->info.has_alpha = alpha || (mode == 2 && transparent >= 0);
    img->info.color_model = mode == 4 ? XX_IMAGE_COLOR_CMYK : mode < 2 ? XX_IMAGE_COLOR_GRAY : mode == 2 ? XX_IMAGE_COLOR_INDEXED : XX_IMAGE_COLOR_RGB;
    img->info.is_compressed = comp != 0;
    XX_IMAGE_SET_STR(img->info.compression, comp == 0 ? "none" : comp == 1 ? "PackBits" : "zlib");
    return ps_simple_layers(d, n, start, len, version, bits, mode, o, img);
}

const xx_image_codec xx_image_codec_photoshop_psd = {
    "photoshop_psd", "Adobe Photoshop", "psd;psb", "image/vnd.adobe.photoshop",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_PHOTOSHOP_PSD, ps_probe, ps_load, NULL
};
