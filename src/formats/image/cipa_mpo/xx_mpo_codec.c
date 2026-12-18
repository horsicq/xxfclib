/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Multi-Picture Object (.mpo; stereo / panorama cameras): every image listed
 * in the MP index (xx_cipa_mpo_format.h) is a JPEG decoded by the jpeg codec
 * and returned as one frame.  An image that fails to decode ends the list
 * (the first image must decode).  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_cipa_mpo_format.h"

#include <string.h>

extern const xx_image_codec xx_image_codec_jpeg;

static xx_image_status mpo_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    mpo_info mi;
    unsigned k;
    xx_image_load_options po;
    if (!mpo_parse(d, n, n, &mi)) return XX_IMAGE_ERR_FORMAT;
    po = *o;
    po.first_frame_only = true;
    po.keep_source = false;
    for (k = 0; k < mi.count; ++k) {
        xx_image sub;
        xx_image_frame *f;
        xx_image_status st;
        po.skip_metadata = k != 0 || o->skip_metadata;
        xx_image_init(&sub);
        st = xx_image_codec_jpeg.load(d + mi.offset[k], mi.size[k], &po, &sub);
        if (st != XX_IMAGE_OK || !sub.frame_count) {
            xx_image_free(&sub);
            if (k == 0) {
                return st != XX_IMAGE_OK ? st : XX_IMAGE_ERR_CORRUPT;
            }
            break;
        }
        if (k == 0) {
            /* adopt the first image whole: info, palette, properties */
            xx_image_free(img);
            *img = sub;
            if (o->first_frame_only) break;
            continue;
        }
        f = xx_image_add_frame(img, sub.frames[0].width, sub.frames[0].height);
        if (!f) {
            xx_image_free(&sub);
            return XX_IMAGE_ERR_MEMORY;
        }
        memcpy(f->rgba, sub.frames[0].rgba, (size_t)f->width * f->height * 4);
        xx_image_free(&sub);
        if ((uint64_t)(img->frame_count + 1) * img->frames[0].width * img->frames[0].height > xx_image_codec_max_pixels(o)) break;
    }
    img->info.frame_count = mi.count;
    XX_IMAGE_SET_STR(img->info.codec, "mpo");
    XX_IMAGE_SET_STR(img->info.format_name, "Multi-Picture Object");
    if (!o->skip_metadata) xx_image_add_prop_uint(img, "MPO", "images", mi.count);
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_mpo = {
    "mpo",
    "Multi-Picture Object",
    "mpo",
    "image/mpo",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_CIPA_MPO,
    mpo_probe,
    mpo_load,
    NULL
};
