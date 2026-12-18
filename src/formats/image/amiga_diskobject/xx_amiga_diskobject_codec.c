/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Classic Amiga DiskObject v1. The format has screen pens rather than an
 * embedded palette: render pens 0..3 with the Workbench 1.x palette and pen
 * zero transparent. Higher screen pens and NewIcons/ColorIcons are declined.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>

typedef struct amiga_image {
    const uint8_t *header, *planes;
    uint32_t width, height, depth;
    size_t row, plane_size;
} amiga_image;

static int amiga_probe(const uint8_t *d, size_t n)
{
    if (n < 78 || xx_image_rd_u16be(d) != 0xe310 || xx_image_rd_u16be(d + 2) != 1) return 0;
    return xx_image_rd_u16be(d + 12) && xx_image_rd_u16be(d + 14) &&
           (xx_image_rd_u16be(d + 16) & 4) && xx_image_rd_u32be(d + 22) && d[48] >= 1 && d[48] <= 8 ? 100 : 0;
}

static xx_image_status amiga_descriptor(const uint8_t *d, size_t n, size_t *at, const xx_image_load_options *o, amiga_image *a)
{
    uint64_t bytes;
    unsigned picked = 0;
    xx_image_status st;
    if (!xx_image_in_range(n, *at, 20)) return XX_IMAGE_ERR_CORRUPT;
    a->header = d + *at;
    a->width = xx_image_rd_u16be(a->header + 4);
    a->height = xx_image_rd_u16be(a->header + 6);
    a->depth = xx_image_rd_u16be(a->header + 8);
    if (xx_image_rd_u32be(a->header + 16)) return XX_IMAGE_ERR_UNSUPPORTED; /* NextImage */
    if (a->depth < 1 || a->depth > 8) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!xx_image_rd_u32be(a->header + 10)) return XX_IMAGE_ERR_CORRUPT;
    for (unsigned p = 0; p < 8; ++p) picked += (a->header[14] >> p) & 1;
    if (picked > a->depth) return XX_IMAGE_ERR_CORRUPT;
    st = xx_image_check_dimensions(a->width, a->height, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)a->width * a->height > (UINT64_C(1) << 28)) return XX_IMAGE_ERR_LIMIT;
    a->row = ((size_t)a->width + 15) / 16 * 2;
    a->plane_size = a->row * a->height;
    bytes = (uint64_t)a->plane_size * a->depth;
    *at += 20;
    if (bytes > SIZE_MAX || !xx_image_in_range(n, *at, (size_t)bytes)) return XX_IMAGE_ERR_CORRUPT;
    a->planes = d + *at;
    *at += (size_t)bytes;
    return XX_IMAGE_OK;
}

static xx_image_status amiga_string(const uint8_t *d, size_t n, size_t *at, bool tooltype, const xx_image_load_options *o, xx_image *img, const char *name)
{
    uint32_t length;
    if (!xx_image_in_range(n, *at, 4)) return XX_IMAGE_ERR_CORRUPT;
    length = xx_image_rd_u32be(d + *at);
    *at += 4;
    if (!length || length > 8192 || !xx_image_in_range(n, *at, length) || d[*at + length - 1]) return XX_IMAGE_ERR_CORRUPT;
    if (tooltype && length >= 4 && (!memcmp(d + *at, "IM1=", 4) || !memcmp(d + *at, "IM2=", 4))) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!o || !o->skip_metadata) xx_image_add_prop_textn(img, "DiskObject", name, (const char *)d + *at, length - 1);
    *at += length;
    return XX_IMAGE_OK;
}

static xx_image_status amiga_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    static const uint32_t palette[4] = {0x0055aa00U, 0xffffffffU, 0x000000ffU, 0xff8800ffU};
    amiga_image images[2];
    size_t at = 78;
    unsigned count, drawer;
    uint32_t types;
    xx_image_status st;
    if (!amiga_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (n > 33554432U) return XX_IMAGE_ERR_LIMIT;
    if (xx_image_rd_u32be(d + 4) || xx_image_rd_u32be(d + 30) || xx_image_rd_u32be(d + 38)) return XX_IMAGE_ERR_UNSUPPORTED;
    count = xx_image_rd_u32be(d + 26) ? 2 : 1;
    if (count == 2 && !(xx_image_rd_u16be(d + 16) & 2)) return XX_IMAGE_ERR_UNSUPPORTED;
    drawer = xx_image_rd_u32be(d + 66) != 0;
    if (drawer) {
        if (!xx_image_in_range(n, at, 56)) return XX_IMAGE_ERR_CORRUPT;
        at += 56;
    }
    for (unsigned i = 0; i < count; ++i) {
        st = amiga_descriptor(d, n, &at, o, &images[i]);
        if (st != XX_IMAGE_OK) return st;
    }
    if (xx_image_rd_u32be(d + 50)) {
        st = amiga_string(d, n, &at, false, o, img, "default tool");
        if (st != XX_IMAGE_OK) return st;
    }
    if (xx_image_rd_u32be(d + 54)) {
        if (!xx_image_in_range(n, at, 4)) return XX_IMAGE_ERR_CORRUPT;
        types = xx_image_rd_u32be(d + at);
        at += 4;
        if (types < 4 || (types & 3)) return XX_IMAGE_ERR_CORRUPT;
        if (types > 4U * 2049U) return XX_IMAGE_ERR_LIMIT;
        types = types / 4 - 1;
        for (uint32_t i = 0; i < types; ++i) {
            st = amiga_string(d, n, &at, true, o, img, "tooltype");
            if (st != XX_IMAGE_OK) return st;
        }
    }
    if (xx_image_rd_u32be(d + 70)) {
        st = amiga_string(d, n, &at, false, o, img, "tool window");
        if (st != XX_IMAGE_OK) return st;
    }
    if (drawer && (xx_image_rd_u32be(d + 44) & 255U)) {
        if ((xx_image_rd_u32be(d + 44) & 255U) != 1) return XX_IMAGE_ERR_UNSUPPORTED;
        if (!xx_image_in_range(n, at, 6)) return XX_IMAGE_ERR_CORRUPT;
        at += 6;
    }
    if (at != n) return XX_IMAGE_ERR_UNSUPPORTED; /* Includes FORM ICON/ColorIcon trailers. */
    for (unsigned i = 0; i < count; ++i) {
        const amiga_image *a = &images[i];
        xx_image_frame *f;
        if (i && o && o->first_frame_only) break;
        f = xx_image_add_frame(img, a->width, a->height);
        if (!f) return XX_IMAGE_ERR_MEMORY;
        f->x = (int16_t)xx_image_rd_u16be(a->header);
        f->y = (int16_t)xx_image_rd_u16be(a->header + 2);
        for (uint32_t y = 0; y < a->height; ++y) {
            for (uint32_t x = 0; x < a->width; ++x) {
                unsigned pen = a->header[15] & (unsigned)~a->header[14], source = 0;
                for (unsigned p = 0; p < 8; ++p) {
                    if (a->header[14] & (1U << p)) {
                        pen |= ((a->planes[(size_t)source * a->plane_size + (size_t)y * a->row + x / 8] >> (7 - (x & 7))) & 1U) << p;
                        ++source;
                    }
                }
                if (pen > 3) return XX_IMAGE_ERR_UNSUPPORTED; /* An external screen palette is required. */
                xx_image_put_rgba(f->rgba + ((size_t)y * a->width + x) * 4, palette[pen]);
            }
        }
    }
    memcpy(img->palette, palette, sizeof(palette));
    img->palette_count = 4;
    img->info.palette_entries = 4;
    img->info.frame_count = count;
    img->info.color_model = XX_IMAGE_COLOR_INDEXED;
    img->info.bits_per_pixel = images[0].depth;
    img->info.bits_per_sample = images[0].depth;
    img->info.channels = 1;
    img->info.has_alpha = true;
    XX_IMAGE_SET_STR(img->info.version, "1");
    XX_IMAGE_SET_STR(img->info.compression, "none");
    XX_IMAGE_SET_STR(img->info.pixel_format, "planar screen pens");
    if (!o || !o->skip_metadata) {
        xx_image_add_prop_text(img, "DiskObject", "palette", "Workbench 1.x; pen 0 transparent");
        xx_image_add_prop_uint(img, "DiskObject", "type", d[48]);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_amiga_diskobject = {
    "amiga_diskobject", "Amiga DiskObject", "info", "image/x-amiga-icon",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_AMIGA_DISKOBJECT, amiga_probe, amiga_load, NULL};
