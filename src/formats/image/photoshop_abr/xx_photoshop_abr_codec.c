/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * ABR 1/2 sampled brushes as black RGBA masks, raw or row PackBits. */
#include "../xx_layered_internal.h"

static xx_image_status ab_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t p = 4, budget = 0;
    unsigned version, count;
    if (n < 4) return XX_IMAGE_ERR_CORRUPT;
    version = xx_image_rd_u16be(d); count = xx_image_rd_u16be(d + 2);
    if (version != 1 && version != 2) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!count || count > 1024) return XX_IMAGE_ERR_LIMIT;
    for (unsigned i = 0; i < count; ++i) {
        size_t end, z, pixels, used;
        int64_t top, left, bottom, right;
        uint32_t w, h;
        unsigned kind, bits, comp;
        uint8_t *mask;
        xx_image_frame *f;
        xx_image_status st;
        if (!xx_image_in_range(n, p, 6)) return XX_IMAGE_ERR_CORRUPT;
        kind = xx_image_rd_u16be(d + p); z = xx_image_rd_u32be(d + p + 2); p += 6;
        if (!xx_image_in_range(n, p, z)) return XX_IMAGE_ERR_CORRUPT;
        end = p + z;
        if (kind != 2) return XX_IMAGE_ERR_UNSUPPORTED;
        if (!xx_image_in_range(end, p, 6)) return XX_IMAGE_ERR_CORRUPT;
        p += 6; /* miscellaneous and spacing */
        if (version == 2) {
            if (!xx_image_in_range(end, p, 4)) return XX_IMAGE_ERR_CORRUPT;
            z = xx_image_rd_u32be(d + p); p += 4;
            if (z > 4096 || !xx_image_in_range(end, p, z * 2)) return XX_IMAGE_ERR_CORRUPT;
            p += z * 2;
        }
        if (!xx_image_in_range(end, p, 28)) return XX_IMAGE_ERR_CORRUPT;
        p += 9; /* antialias and short bounds */
        top = (int32_t)xx_image_rd_u32be(d + p); left = (int32_t)xx_image_rd_u32be(d + p + 4);
        bottom = (int32_t)xx_image_rd_u32be(d + p + 8); right = (int32_t)xx_image_rd_u32be(d + p + 12); p += 16;
        bits = xx_image_rd_u16be(d + p); comp = d[p + 2]; p += 3;
        if (bottom <= top || right <= left || bottom - top > 16384 || right - left > 16384) return XX_IMAGE_ERR_CORRUPT;
        w = (uint32_t)(right - left); h = (uint32_t)(bottom - top);
        st = xx_image_check_dimensions(w, h, o); if (st != XX_IMAGE_OK) return st;
        if (bits != 8 || comp > 1) return XX_IMAGE_ERR_UNSUPPORTED;
        pixels = (size_t)w * h;
        if (pixels > ((size_t)1 << 26) - budget) return XX_IMAGE_ERR_LIMIT;
        budget += pixels;
        mask = (uint8_t *)malloc(pixels);
        if (!mask) return XX_IMAGE_ERR_MEMORY;
        if (!comp) {
            if (end - p != pixels) { free(mask); return XX_IMAGE_ERR_CORRUPT; }
            memcpy(mask, d + p, pixels);
        } else if (!xl_rows(d + p, end - p, mask, w, h, false, &used) || used != end - p) {
            free(mask); return XX_IMAGE_ERR_CORRUPT;
        }
        f = xx_image_add_frame(img, w, h);
        if (!f) { free(mask); return XX_IMAGE_ERR_MEMORY; }
        for (size_t j = 0; j < pixels; ++j) f->rgba[j * 4 + 3] = mask[j];
        free(mask);
        p = end;
        if (o->first_frame_only) break;
    }
    if (!o->first_frame_only && p != n) return XX_IMAGE_ERR_CORRUPT;
    img->info.frame_count = count; img->info.channels = 1; img->info.bits_per_sample = 8;
    img->info.bits_per_pixel = 8; img->info.has_alpha = true; img->info.color_model = XX_IMAGE_COLOR_GRAY;
    XX_IMAGE_SET_STR(img->info.pixel_format, "black brush / alpha mask");
    return XX_IMAGE_OK;
}

/* No unique signature: detection is restricted to the .abr extension. */
const xx_image_codec xx_image_codec_photoshop_abr = {
    "photoshop_abr", "Adobe sampled brushes", "abr", "",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_PHOTOSHOP_ABR, NULL, ab_load, NULL
};
