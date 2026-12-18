/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * DCX (Intel / ZSoft multi-page PCX, fax software): a directory of page
 * offsets; every page is a PCX image, decoded by the pcx codec and returned
 * as one frame.  A page whose decode fails ends the list (earlier pages are
 * kept).  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_pcx_dcx_format.h"

#include <string.h>

extern const xx_image_codec xx_image_codec_pcx;

static xx_image_status dcx_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    unsigned pages = dcx_pages(d, n, n), k;
    xx_image_load_options po;
    if (!pages) return n < 8 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    po = *o;
    po.first_frame_only = true;
    po.skip_metadata = true;
    po.keep_source = false;
    for (k = 0; k < pages; ++k) {
        uint32_t off = xx_image_rd_u32le(d + 4 + 4 * k), end = (uint32_t)n, j;
        xx_image page;
        xx_image_frame *f;
        xx_image_status st;
        /* the page ends at the next higher offset */
        for (j = 0; j < pages; ++j) {
            uint32_t other = xx_image_rd_u32le(d + 4 + 4 * j);
            if (other > off && other < end) end = other;
        }
        xx_image_init(&page);
        st = xx_image_codec_pcx.load(d + off, end - off, &po, &page);
        if (st != XX_IMAGE_OK || !page.frame_count) {
            xx_image_free(&page);
            if (k == 0) return st != XX_IMAGE_OK ? st : XX_IMAGE_ERR_CORRUPT;
            break;
        }
        f = xx_image_add_frame(img, page.frames[0].width, page.frames[0].height);
        if (!f) {
            xx_image_free(&page);
            return XX_IMAGE_ERR_MEMORY;
        }
        memcpy(f->rgba, page.frames[0].rgba, (size_t)f->width * f->height * 4);
        if (k == 0) {
            img->info = page.info;
            if (page.palette_count) {
                memcpy(img->palette, page.palette, sizeof(img->palette));
                img->palette_count = page.palette_count;
            }
        }
        xx_image_free(&page);
        if (o->first_frame_only) break;
        if ((uint64_t)(img->frame_count + 1) * img->frames[0].width * img->frames[0].height > xx_image_codec_max_pixels(o)) break;
    }
    img->info.codec[0] = 0;
    img->info.format_name[0] = 0;
    img->info.frame_count = pages;
    XX_IMAGE_SET_STR(img->info.codec, "dcx");
    XX_IMAGE_SET_STR(img->info.format_name, "DCX multi-page PCX");
    if (!o->skip_metadata) xx_image_add_prop_uint(img, "DCX", "pages", pages);
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_dcx = {
    "dcx",
    "DCX multi-page PCX",
    "dcx",
    "image/x-dcx",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_PCX_DCX,
    dcx_probe,
    dcx_load,
    NULL
};
