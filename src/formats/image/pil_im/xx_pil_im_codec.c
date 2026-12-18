/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IM (LabEye / IFUNC, PIL) images.  Supported image types (pixel layouts as
 * PIL reads them):
 *   "0 1", "L 1", "B1"     1 bit per pixel rows, MSB first, set = white
 *   "Greyscale"/"Grayscale" 8-bit; with a "Lut" whose three planes differ:
 *                          palette indices
 *   "RGB", "RGBA", "RGBX", "LA", "CMYK"   line interleaved: every row stores
 *                          one row of each channel in turn
 *   "X 24"                 pixel interleaved RGB
 *   "RGB3"                 planar: the whole G plane, R plane, B plane
 * Rows are stored bottom-up (PIL reads every layout with stride -1).
 * "File size (no of images)" frames follow each other.  Other types (16/32
 * bit, float, YCC) return XX_IMAGE_ERR_UNSUPPORTED.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_pil_im_format.h"

#include <string.h>

typedef enum im_layout { IM_BITS1, IM_GRAY, IM_LINE, IM_PIXEL, IM_PLANAR_GRB } im_layout;

static uint8_t im_clip(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static xx_image_status im_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    im_header h;
    im_layout lay;
    unsigned ch = 1, k;
    size_t frame_bytes, stride;
    xx_image_status st;
    uint32_t pal[256];
    bool palette = false, cmyk = false, alpha = false, la = false;
    if (!im_parse(d, n, &h)) return n < 16 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    if (!strcmp(h.type, "0 1") || !strcmp(h.type, "L 1") || !strcmp(h.type, "B1")) lay = IM_BITS1;
    else if (!strcmp(h.type, "Greyscale") || !strcmp(h.type, "Grayscale")) lay = IM_GRAY;
    else if (!strcmp(h.type, "RGB")) lay = IM_LINE, ch = 3;
    else if (!strcmp(h.type, "RGBA")) lay = IM_LINE, ch = 4, alpha = true;
    else if (!strcmp(h.type, "RGBX")) lay = IM_LINE, ch = 4;
    else if (!strcmp(h.type, "LA")) lay = IM_LINE, ch = 2, la = true;
    else if (!strcmp(h.type, "CMYK")) lay = IM_LINE, ch = 4, cmyk = true;
    else if (!strcmp(h.type, "X 24")) lay = IM_PIXEL, ch = 3;
    else if (!strcmp(h.type, "RGB3")) lay = IM_PLANAR_GRB, ch = 3;
    else return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(h.w, h.h, o);
    if (st != XX_IMAGE_OK) return st;
    if (h.lut) {
        bool gray = true;
        if (!xx_image_in_range(n, h.lut_at, 768)) return XX_IMAGE_ERR_CORRUPT;
        for (k = 0; k < 256; ++k) {
            uint8_t r = d[h.lut_at + k], g = d[h.lut_at + 256 + k], b = d[h.lut_at + 512 + k];
            if (r != g || g != b) gray = false;
            pal[k] = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | 0xFFU;
        }
        /* PIL: only a non-grey LUT makes L / LA a palette image */
        palette = !gray && (lay == IM_GRAY || la);
    }
    stride = lay == IM_BITS1 ? (h.w + 7U) / 8U : (size_t)h.w * ch;
    frame_bytes = stride * h.h;
    for (k = 0; k < h.frames; ++k) {
        size_t base = h.data_at + frame_bytes * k;
        xx_image_frame *f;
        uint32_t x, y;
        if (!xx_image_in_range(n, base, frame_bytes)) {
            if (k == 0) return XX_IMAGE_ERR_CORRUPT;
            break;
        }
        f = xx_image_add_frame(img, h.w, h.h);
        if (!f) return XX_IMAGE_ERR_MEMORY;
        for (y = 0; y < h.h; ++y) {
            const uint8_t *row = d + base + stride * y;
            uint8_t *dst = f->rgba + (size_t)(h.h - 1U - y) * h.w * 4; /* rows are stored bottom-up */
            for (x = 0; x < h.w; ++x) {
                uint8_t c[4] = {0, 0, 0, 255};
                unsigned j;
                switch (lay) {
                case IM_BITS1: c[0] = c[1] = c[2] = ((row[x >> 3] >> (7U - (x & 7U))) & 1U) ? 255 : 0; break;
                case IM_GRAY: c[0] = c[1] = c[2] = row[x]; break;
                case IM_LINE:
                    for (j = 0; j < ch; ++j) c[j] = row[(size_t)j * h.w + x];
                    break;
                case IM_PIXEL:
                    for (j = 0; j < 3; ++j) c[j] = row[(size_t)x * 3 + j];
                    break;
                case IM_PLANAR_GRB: {
                    size_t plane = (size_t)h.w * h.h, at = base + (size_t)y * h.w + x;
                    c[1] = d[at];
                    c[0] = d[at + plane];
                    c[2] = d[at + 2 * plane];
                    break;
                }
                }
                if (la) {
                    c[3] = c[1];
                    c[1] = c[2] = c[0];
                } else if (cmyk) {
                    uint8_t cc = c[0], m = c[1], yy = c[2], kk = c[3];
                    c[0] = im_clip(255 - (cc + kk));
                    c[1] = im_clip(255 - (m + kk));
                    c[2] = im_clip(255 - (yy + kk));
                    c[3] = 255;
                } else if (!alpha && ch == 4) {
                    c[3] = 255;
                }
                if (palette) {
                    uint8_t a = c[3];
                    xx_image_put_rgba(c, pal[c[0]]);
                    c[3] = a;
                }
                memcpy(dst + (size_t)x * 4, c, 4);
            }
        }
        if (o->first_frame_only) break;
        if ((uint64_t)(img->frame_count + 1) * h.w * h.h > xx_image_codec_max_pixels(o)) break;
    }
    if (palette) {
        memcpy(img->palette, pal, sizeof(pal));
        img->palette_count = 256;
    }
    img->info.color_model = palette ? XX_IMAGE_COLOR_INDEXED
                            : lay == IM_BITS1 ? XX_IMAGE_COLOR_BILEVEL
                            : lay == IM_GRAY  ? XX_IMAGE_COLOR_GRAY
                            : la              ? XX_IMAGE_COLOR_GRAY_ALPHA
                            : cmyk            ? XX_IMAGE_COLOR_CMYK
                            : alpha           ? XX_IMAGE_COLOR_RGBA
                                              : XX_IMAGE_COLOR_RGB;
    img->info.channels = ch;
    img->info.bits_per_sample = lay == IM_BITS1 ? 1 : 8;
    img->info.bits_per_pixel = lay == IM_BITS1 ? 1 : 8 * ch;
    img->info.has_alpha = alpha || la;
    img->info.frame_count = h.frames;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    XX_IMAGE_SET_STR(img->info.pixel_format, h.type);
    if (!o->skip_metadata) {
        xx_image_add_prop_text(img, "IM", "image type", h.type);
        xx_image_add_prop_uint(img, "IM", "images", h.frames);
        xx_image_add_prop_bool(img, "IM", "lut", h.lut);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_pil_im = {
    "pil_im",
    "IM (LabEye / PIL)",
    "im",
    "image/x-im",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_PIL_IM,
    im_probe,
    im_load,
    NULL
};
