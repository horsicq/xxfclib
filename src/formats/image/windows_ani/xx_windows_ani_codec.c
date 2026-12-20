/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Windows animated cursor (.ani, RIFF "ACON") codec, load only.
 *
 * The "icon" chunks of LIST "fram" are ICO/CUR files decoded by the ico codec
 * (its first image is the frame picture).  Frames come out in display order:
 * one per animation step, picture seq[step] when a "seq " chunk exists (else
 * step i shows picture i), delay rate[step] (else anih.iDispRate) jiffies of
 * 1/60 s converted to milliseconds.  Icons that are raw DIBs (anih flag
 * AF_ICON clear) are not supported.  Total decoded pixels are bounded by the
 * load limit.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

#define ANI_MAX_ICONS 4096
#define ANI_MAX_STEPS 65536

typedef struct ani_icon {
    size_t offset, size;
} ani_icon;

static int ani_probe(const uint8_t *d, size_t n)
{
    if (n < 12 || memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "ACON", 4) != 0) return 0;
    return 100;
}

static uint32_t ani_ms(uint32_t jiffies)
{
    uint64_t ms = ((uint64_t)jiffies * 1000 + 30) / 60;
    return ms > 0xFFFFFFFFU ? 0xFFFFFFFFU : (uint32_t)ms;
}

static xx_image_status ani_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t end, pos = 12;
    const uint8_t *anih = NULL, *rate = NULL, *seq = NULL;
    size_t rate_n = 0, seq_n = 0, icon_n = 0;
    ani_icon *icons;
    xx_image *pics = NULL;
    xx_image_status *pic_st = NULL;
    uint32_t steps, disp_rate = 0, flags = 1, nframes = 0;
    uint64_t budget = xx_image_codec_max_pixels(o), used = 0;
    xx_image_status st = XX_IMAGE_OK;
    const xx_image_codec *ico = xx_image_codec_find("ico");

    if (!ani_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (!ico) return XX_IMAGE_ERR_UNSUPPORTED;
    end = (size_t)xx_image_rd_u32le(d + 4);
    end = end > n - 8 ? n : end + 8;
    icons = (ani_icon *)calloc(ANI_MAX_ICONS, sizeof(ani_icon));
    if (!icons) return XX_IMAGE_ERR_MEMORY;

    /* Walk the chunks; LIST "fram" is entered, other LISTs skipped. */
    while (pos + 8 <= end) {
        uint32_t len = xx_image_rd_u32le(d + pos + 4);
        const uint8_t *id = d + pos;
        size_t body = pos + 8, avail = end - body;
        if (len > avail) len = (uint32_t)avail; /* truncated: keep what is there */
        if (memcmp(id, "LIST", 4) == 0 && len >= 4 && memcmp(d + body, "fram", 4) == 0) {
            size_t p = body + 4, lend = body + len;
            while (p + 8 <= lend) {
                uint32_t l = xx_image_rd_u32le(d + p + 4);
                if (l > lend - p - 8) l = (uint32_t)(lend - p - 8);
                if (memcmp(d + p, "icon", 4) == 0 && icon_n < ANI_MAX_ICONS) {
                    icons[icon_n].offset = p + 8;
                    icons[icon_n].size = l;
                    ++icon_n;
                }
                p += 8 + (size_t)l + (l & 1);
            }
        } else if (memcmp(id, "anih", 4) == 0 && len >= 36) {
            anih = d + body;
        } else if (memcmp(id, "rate", 4) == 0) {
            rate = d + body;
            rate_n = len / 4;
        } else if (memcmp(id, "seq ", 4) == 0) {
            seq = d + body;
            seq_n = len / 4;
        }
        pos = body + (size_t)len + (len & 1);
    }
    if (icon_n == 0) {
        free(icons);
        return XX_IMAGE_ERR_CORRUPT;
    }
    if (anih) {
        nframes = xx_image_rd_u32le(anih + 4);
        steps = xx_image_rd_u32le(anih + 8);
        disp_rate = xx_image_rd_u32le(anih + 28);
        flags = xx_image_rd_u32le(anih + 32);
    } else {
        steps = (uint32_t)icon_n;
    }
    if (steps == 0) steps = seq ? (uint32_t)seq_n : (uint32_t)icon_n;
    if (steps > ANI_MAX_STEPS) steps = ANI_MAX_STEPS;
    if (!(flags & 1)) {
        free(icons);
        return XX_IMAGE_ERR_UNSUPPORTED; /* raw DIB frames */
    }

    pics = (xx_image *)calloc(icon_n, sizeof(xx_image));
    pic_st = (xx_image_status *)calloc(icon_n, sizeof(xx_image_status));
    if (!pics || !pic_st) {
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    for (size_t i = 0; i < icon_n; ++i) pic_st[i] = XX_IMAGE_ERR_NO_DECODER; /* not decoded yet */

    for (uint32_t s = 0; s < steps; ++s) {
        uint32_t idx, jiffies;
        const xx_image_frame *src;
        xx_image_frame *f;
        if (seq) {
            if (s >= seq_n) break;
            idx = xx_image_rd_u32le(seq + (size_t)s * 4);
        } else {
            idx = s;
        }
        if (idx >= icon_n) continue;
        if (pic_st[idx] == XX_IMAGE_ERR_NO_DECODER) {
            xx_image_load_options io = *o;
            io.first_frame_only = true;
            io.skip_metadata = true;
            io.keep_source = false;
            pic_st[idx] = xx_image_load_memory(d + icons[idx].offset, icons[idx].size, ico, &io, &pics[idx]);
        }
        if (pic_st[idx] != XX_IMAGE_OK || pics[idx].frame_count == 0) {
            st = pic_st[idx] != XX_IMAGE_OK ? pic_st[idx] : XX_IMAGE_ERR_CORRUPT;
            continue;
        }
        src = &pics[idx].frames[0];
        if (used + (uint64_t)src->width * src->height > budget) {
            st = XX_IMAGE_ERR_LIMIT;
            break;
        }
        used += (uint64_t)src->width * src->height;
        f = xx_image_add_frame(img, src->width, src->height);
        if (!f) {
            st = XX_IMAGE_ERR_MEMORY;
            goto done;
        }
        memcpy(f->rgba, src->rgba, (size_t)src->width * src->height * 4);
        jiffies = (rate && s < rate_n) ? xx_image_rd_u32le(rate + (size_t)s * 4) : disp_rate;
        f->delay_ms = ani_ms(jiffies);
        f->blend = 1; /* each step is a whole cursor image: it replaces the previous one */
        if (o->first_frame_only) break;
    }

    if (img->frame_count) {
        uint32_t w = 0, h = 0;
        for (size_t i = 0; i < img->frame_count; ++i) {
            if (img->frames[i].width > w) w = img->frames[i].width;
            if (img->frames[i].height > h) h = img->frames[i].height;
        }
        img->width = w;
        img->height = h;
        img->info.color_model = XX_IMAGE_COLOR_RGBA;
        img->info.channels = 4;
        img->info.bits_per_pixel = 32;
        img->info.bits_per_sample = 8;
        img->info.has_alpha = true;
        img->info.is_animated = img->frame_count > 1;
        img->info.frame_count = (uint32_t)img->frame_count;
        XX_IMAGE_SET_STR(img->info.compression, "none");
        if (!o->skip_metadata) {
            xx_image_add_prop_uint(img, "ANI", "pictures", icon_n);
            xx_image_add_prop_uint(img, "ANI", "steps", steps);
            if (anih) {
                xx_image_add_prop_uint(img, "ANI", "frames (anih)", nframes);
                xx_image_add_prop_uint(img, "ANI", "display rate (jiffies)", disp_rate);
                xx_image_add_prop_uint(img, "ANI", "flags", flags);
            }
            xx_image_add_prop_bool(img, "ANI", "has rate", rate != NULL);
            xx_image_add_prop_bool(img, "ANI", "has seq", seq != NULL);
        }
        st = XX_IMAGE_OK;
    } else if (st == XX_IMAGE_OK) {
        st = XX_IMAGE_ERR_CORRUPT;
    }
done:
    if (pics)
        for (size_t i = 0; i < icon_n; ++i) xx_image_free(&pics[i]);
    free(pics);
    free(pic_st);
    free(icons);
    return st;
}

const xx_image_codec xx_image_codec_ani = {"ani", "Windows Animated Cursor", "ani", "application/x-navi-animation",
                                           XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                           XX_FILE_TYPE_WINDOWS_ANI, ani_probe, ani_load, NULL};
