/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Standalone Photoshop PAT1 / VMA3 gray and RGB patterns, 8/16-bit planes.
 * Raw and row PackBits; patterns are independent frames. */
#include "../xx_layered_internal.h"

static int pa_probe(const uint8_t *d, size_t n)
{
    return n >= 10 && !memcmp(d, "8BPT", 4) && xx_image_rd_u16be(d + 4) == 1 &&
        xx_image_rd_u32be(d + 6) && xx_image_rd_u32be(d + 6) <= 1024 ? 100 : 0;
}

static xx_image_status pa_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t p = 10, budget = 0;
    uint32_t count, last_colors = 0;
    if (!pa_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    count = xx_image_rd_u32be(d + 6);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t mode, w, h, channels, colors;
        size_t z, end, pixels;
        xx_image_frame *f;
        xx_image_status st;
        if (!xx_image_in_range(n, p, 16)) return XX_IMAGE_ERR_CORRUPT;
        if (xx_image_rd_u32be(d + p) != 1) return XX_IMAGE_ERR_UNSUPPORTED;
        mode = xx_image_rd_u32be(d + p + 4); h = xx_image_rd_u16be(d + p + 8); w = xx_image_rd_u16be(d + p + 10);
        z = xx_image_rd_u32be(d + p + 12); p += 16;
        if (mode != 1 && mode != 3) return XX_IMAGE_ERR_UNSUPPORTED;
        st = xx_image_check_dimensions(w, h, o); if (st != XX_IMAGE_OK) return st;
        pixels = (size_t)w * h;
        if (pixels > ((size_t)1 << 26) - budget) return XX_IMAGE_ERR_LIMIT;
        budget += pixels;
        if (z > 4096 || !xx_image_in_range(n, p, z * 2 + 1)) return XX_IMAGE_ERR_CORRUPT;
        p += z * 2; z = d[p++];
        if (!xx_image_in_range(n, p, z + 8)) return XX_IMAGE_ERR_CORRUPT;
        p += z;
        if (xx_image_rd_u32be(d + p) != 3) return XX_IMAGE_ERR_UNSUPPORTED;
        z = xx_image_rd_u32be(d + p + 4); p += 8;
        if (z < 20 || !xx_image_in_range(n, p, z)) return XX_IMAGE_ERR_CORRUPT;
        end = p + z;
        if (xx_image_rd_u32be(d + p) || xx_image_rd_u32be(d + p + 4) ||
            xx_image_rd_u32be(d + p + 8) != h || xx_image_rd_u32be(d + p + 12) != w) return XX_IMAGE_ERR_UNSUPPORTED;
        channels = xx_image_rd_u32be(d + p + 16); p += 20;
        colors = mode == 3 ? 3 : 1; last_colors = colors;
        if (channels < colors || channels > 56) return XX_IMAGE_ERR_UNSUPPORTED;
        f = xx_image_add_frame(img, w, h);
        if (!f) return XX_IMAGE_ERR_MEMORY;
        for (size_t j = 0; j < pixels; ++j) f->rgba[j * 4 + 3] = 255;
        for (uint32_t c = 0; c < channels + 2; ++c) {
            unsigned bits, comp;
            uint32_t present;
            size_t finish, row, total, used;
            uint8_t *raw;
            if (!xx_image_in_range(end, p, 4)) return XX_IMAGE_ERR_CORRUPT;
            present = xx_image_rd_u32be(d + p); p += 4;
            if (!present) { if (c < colors) return XX_IMAGE_ERR_CORRUPT; continue; }
            if (present != 1 || !xx_image_in_range(end, p, 4)) return XX_IMAGE_ERR_CORRUPT;
            z = xx_image_rd_u32be(d + p); p += 4;
            if (z < 23 || !xx_image_in_range(end, p, z)) return XX_IMAGE_ERR_CORRUPT;
            finish = p + z;
            bits = xx_image_rd_u32be(d + p); comp = d[p + 22];
            if ((bits != 8 && bits != 16) || xx_image_rd_u16be(d + p + 20) != bits || comp > 1 || c >= colors)
                return XX_IMAGE_ERR_UNSUPPORTED;
            if (xx_image_rd_u32be(d + p + 4) || xx_image_rd_u32be(d + p + 8) ||
                xx_image_rd_u32be(d + p + 12) != h || xx_image_rd_u32be(d + p + 16) != w) return XX_IMAGE_ERR_UNSUPPORTED;
            p += 23; row = (size_t)w * (bits / 8); total = row * h;
            if (!comp && finish - p != total) return XX_IMAGE_ERR_CORRUPT;
            raw = (uint8_t *)malloc(total);
            if (!raw) return XX_IMAGE_ERR_MEMORY;
            if (!comp) memcpy(raw, d + p, total);
            else if (!xl_rows(d + p, finish - p, raw, row, h, false, &used) || used != finish - p) {
                free(raw); return XX_IMAGE_ERR_CORRUPT;
            }
            for (size_t j = 0; j < pixels; ++j) {
                uint8_t v = raw[j * (bits / 8)];
                if (colors == 1) f->rgba[j * 4] = f->rgba[j * 4 + 1] = f->rgba[j * 4 + 2] = v;
                else f->rgba[j * 4 + c] = v;
            }
            free(raw); p = finish;
            img->info.bits_per_sample = bits;
        }
        if (p != end) return XX_IMAGE_ERR_CORRUPT;
        if (o->first_frame_only) break;
    }
    /* A trailing Photoshop descriptor may contain hierarchy metadata only. */
    if (!o->first_frame_only && p != n && (n - p < 12 || memcmp(d + p, "8BIMphry", 8) || xx_image_rd_u32be(d + p + 8) != n - p - 12))
        return XX_IMAGE_ERR_CORRUPT;
    img->info.frame_count = count; img->info.color_model = last_colors == 1 ? XX_IMAGE_COLOR_GRAY : XX_IMAGE_COLOR_RGB;
    img->info.channels = last_colors; img->info.bits_per_pixel = last_colors * img->info.bits_per_sample;
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_photoshop_pat = {
    "photoshop_pat", "Adobe Photoshop patterns", "pat", "",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_PHOTOSHOP_PAT, pa_probe, pa_load, NULL
};
