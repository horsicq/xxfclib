/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Utah Raster Toolkit RLE: setup and instruction grammar from xx_utah_rle.c.
 * Gray/RGB, optional alpha, background, byte/long opcodes and 16-bit maps.
 */
#include "xxfclib/formats/image/xx_image_codec.h"

static int urt_probe(const uint8_t *d, size_t n)
{
    return n >= 16 && d[0] == 0x52 && d[1] == 0xcc && d[12] == 8 &&
        xx_image_rd_u16le(d + 6) && xx_image_rd_u16le(d + 8) && d[10] <= 15 &&
        (d[10] & 3) != 3 && d[11] && d[11] <= 4 && d[13] <= 4 && d[14] <= 8 ? 100 : 0;
}

static xx_image_status urt_frame(const uint8_t *d, size_t n, size_t *end,
    const xx_image_load_options *o, xx_image *img, bool render)
{
    uint32_t w, h, flags, bands, maps, entries, x = 0, y = 0, channel = 0;
    uint8_t bg[3] = {0, 0, 0};
    size_t pos = 15, cmap = 0;
    bool wrote = false, done = false;
    uint64_t writes = 0;
    uint32_t instructions = 0;
    xx_image_frame *f = NULL;
    xx_image_status st;
    if (!urt_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    w = xx_image_rd_u16le(d + 6); h = xx_image_rd_u16le(d + 8);
    flags = d[10]; bands = d[11]; maps = d[13]; entries = 1U << d[14];
    if ((bands != 1 && bands != 3) || (maps != 0 && maps != 1 && maps != 3)) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > (1U << 28)) return XX_IMAGE_ERR_LIMIT;
    if ((flags & 2) == 0) {
        size_t bytes = 1U + (bands / 2U) * 2U;
        if (!xx_image_in_range(n, pos, bytes)) return XX_IMAGE_ERR_CORRUPT;
        if (flags & 1) for (unsigned c = 0; c < 3; ++c) bg[c] = d[pos + (bands == 1 ? 0 : c)];
        pos += bytes;
    } else ++pos; /* no background still has one alignment byte */
    if (maps) {
        cmap = pos;
        if (!xx_image_in_range(n, pos, (size_t)maps * entries * 2)) return XX_IMAGE_ERR_CORRUPT;
        pos += (size_t)maps * entries * 2;
    }
    if (flags & 8) {
        uint32_t len;
        if (!xx_image_in_range(n, pos, 2)) return XX_IMAGE_ERR_CORRUPT;
        len = xx_image_rd_u16le(d + pos); pos += 2;
        if (!len || !xx_image_in_range(n, pos, len + (len & 1U)) || d[pos + len - 1]) return XX_IMAGE_ERR_CORRUPT;
        if (render && !o->skip_metadata) xx_image_add_prop_textn(img, "RLE", "comments", (const char *)d + pos, len - 1);
        pos += len + (len & 1U);
    }
    if (render) {
        f = xx_image_add_frame(img, w, h);
        if (!f) return XX_IMAGE_ERR_MEMORY;
    }
    for (size_t i = 0; render && i < (size_t)w * h; ++i) {
        for (unsigned c = 0; c < 3; ++c) f->rgba[i * 4 + c] = bg[c];
        f->rgba[i * 4 + 3] = flags & 4 ? 0 : 255;
    }
    while (!done) {
        unsigned op, code, count;
        if (++instructions > 4000000) return XX_IMAGE_ERR_LIMIT;
        if (!xx_image_in_range(n, pos, 2)) return XX_IMAGE_ERR_CORRUPT;
        op = d[pos++]; count = d[pos++]; code = op & 63;
        if (op & 0xb8) return XX_IMAGE_ERR_CORRUPT;
        if (op & 64) {
            if (code == 2 || code == 7 || !xx_image_in_range(n, pos, 2)) return XX_IMAGE_ERR_CORRUPT;
            count = xx_image_rd_u16le(d + pos); pos += 2;
        }
        if (code == 1) {
            if (!count || count > h - y) return XX_IMAGE_ERR_CORRUPT;
            y += count; x = 0; channel = 0;
        } else if (code == 2) {
            if (count >= bands && !(count == 255 && (flags & 4))) return XX_IMAGE_ERR_CORRUPT;
            channel = count; x = 0;
        } else if (code == 3) {
            if (y >= h || count > w - x) return XX_IMAGE_ERR_CORRUPT;
            x += count;
        } else if (code == 5 || code == 6) {
            ++count;
            if (y >= h || count > w - x || !xx_image_in_range(n, pos, code == 5 ? count + (count & 1U) : 2)) return XX_IMAGE_ERR_CORRUPT;
            writes += count;
            if (writes > (uint64_t)w * h * (bands + !!(flags & 4)) * 4 + 1024) return XX_IMAGE_ERR_LIMIT;
            if (maps && channel != 255) {
                if (code == 6) { if (d[pos] >= entries) return XX_IMAGE_ERR_CORRUPT; }
                else for (unsigned j = 0; j < count; ++j) if (d[pos + j] >= entries) return XX_IMAGE_ERR_CORRUPT;
            }
            for (unsigned j = 0; render && j < count; ++j) {
                uint8_t v = d[pos + (code == 5 ? j : 0)];
                uint8_t *p = f->rgba + ((size_t)(h - 1 - y) * w + x + j) * 4;
                if (channel == 255) p[3] = v;
                else if (bands == 1) p[0] = p[1] = p[2] = v;
                else p[channel] = v;
            }
            pos += code == 5 ? count + (count & 1U) : 2;
            x += count; wrote = true;
        } else if (code == 7) {
            if (count || !wrote) return XX_IMAGE_ERR_CORRUPT;
            done = true;
        } else return XX_IMAGE_ERR_CORRUPT;
    }
    if (!render) { *end = pos; return XX_IMAGE_OK; }
    if (maps) for (size_t i = 0; i < (size_t)w * h; ++i) for (unsigned c = 0; c < 3; ++c) {
        unsigned index = f->rgba[i * 4 + c];
        if (index >= entries) return XX_IMAGE_ERR_CORRUPT;
        f->rgba[i * 4 + c] = d[cmap + ((maps == 1 ? 0 : c) * entries + index) * 2 + 1];
    }
    img->info.color_model = bands == 1 && maps != 3 ? XX_IMAGE_COLOR_GRAY : XX_IMAGE_COLOR_RGB;
    img->info.channels = bands + !!(flags & 4);
    img->info.bits_per_sample = 8; img->info.bits_per_pixel = 8 * img->info.channels;
    img->info.has_alpha = !!(flags & 4); img->info.is_compressed = true;
    XX_IMAGE_SET_STR(img->info.compression, "Utah RLE");
    if (!o->skip_metadata) {
        xx_image_add_prop_int(img, "RLE", "x-origin", (int16_t)xx_image_rd_u16le(d + 2));
        xx_image_add_prop_int(img, "RLE", "y-origin", (int16_t)xx_image_rd_u16le(d + 4));
    }
    *end = pos;
    return XX_IMAGE_OK;
}

static xx_image_status urt_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t pos = 0;
    uint64_t pixels = 0;
    do {
        size_t used;
        xx_image_status st;
        if (img->frame_count >= 1024) return XX_IMAGE_ERR_LIMIT;
        if (!urt_probe(d + pos, n - pos)) return XX_IMAGE_ERR_FORMAT;
        pixels += (uint64_t)xx_image_rd_u16le(d + pos + 6) * xx_image_rd_u16le(d + pos + 8);
        if (pixels > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;
        /* Validate the instruction stream before allocating its raster. */
        st = urt_frame(d + pos, n - pos, &used, o, img, false);
        if (st != XX_IMAGE_OK) return st;
        st = urt_frame(d + pos, n - pos, &used, o, img, true);
        if (st != XX_IMAGE_OK) return st;
        pos += used;
        if (o->first_frame_only) break;
    } while (pos < n);
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_utah_rle = {"utah_rle", "Utah RLE", "rle;urt", "image/x-utah-rle",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_UTAH_RLE, urt_probe, urt_load, NULL};
