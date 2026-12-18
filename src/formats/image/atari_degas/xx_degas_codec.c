/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Degas and Degas Elite (Atari ST): .pi1/.pi2/.pi3 hold a u16 resolution
 * word (0 low, 1 medium, 2 high), 16 palette words and the 32000-byte
 * interleaved screen (32034 bytes; Degas Elite appends 32 bytes of colour
 * animation data: 32066).  .pc1/.pc2/.pc3 (Degas Elite compressed) set bit 15
 * of the resolution word and store every scan line PackBits-compressed one
 * bit plane after the other (plane 0 line, plane 1 line, ...), then the 32
 * animation bytes.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_degas_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static xx_image_status degas_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    bool compressed;
    unsigned res;
    const uint8_t *scr;
    uint8_t *tmp = NULL, *planar = NULL;
    xx_image_status st;
    size_t used = 0;
    if (!degas_header_ok(d, n, &compressed, &res)) return n <= DEGAS_HEADER ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    if (!compressed) {
        if (n < DEGAS_SIZE) return XX_IMAGE_ERR_CORRUPT;
        scr = d + DEGAS_HEADER;
    } else {
        uint32_t w, h, y, i;
        unsigned planes, p;
        size_t line, plane_line;
        planar = (uint8_t *)malloc(XX_ST_SCREEN_SIZE);
        tmp = (uint8_t *)malloc(XX_ST_SCREEN_SIZE);
        if (!planar || !tmp) {
            free(planar);
            free(tmp);
            return XX_IMAGE_ERR_MEMORY;
        }
        used = xx_st_unpackbits(d + DEGAS_HEADER, n - DEGAS_HEADER, planar, XX_ST_SCREEN_SIZE);
        if (!used) {
            free(planar);
            free(tmp);
            return XX_IMAGE_ERR_CORRUPT;
        }
        /* per line: plane 0 bytes, plane 1 bytes, ... -> interleaved words */
        xx_st_resolution_size(res, &w, &h, &planes);
        line = (size_t)w * planes / 8U;
        plane_line = line / planes;
        for (y = 0; y < h; ++y)
            for (p = 0; p < planes; ++p)
                for (i = 0; i < plane_line; ++i)
                    tmp[y * line + (i >> 1) * planes * 2U + p * 2U + (i & 1U)] = planar[y * line + p * plane_line + i];
        free(planar);
        scr = tmp;
    }
    st = xx_st_emit_screen(img, scr, res, d + 2, o);
    free(tmp);
    if (st != XX_IMAGE_OK) return st;
    xx_st_set_info(img, res, compressed ? "PackBits" : "none");
    img->info.is_compressed = compressed;
    XX_IMAGE_SET_STR(img->info.version, compressed ? "Degas Elite compressed" : (n >= DEGAS_ELITE_SIZE ? "Degas Elite" : "Degas"));
    if (!o->skip_metadata) {
        size_t anim = compressed ? DEGAS_HEADER + used : DEGAS_SIZE;
        xx_image_add_prop_uint(img, "Degas", "resolution", res);
        xx_image_add_prop_bool(img, "Degas", "compressed", compressed);
        if (xx_image_in_range(n, anim, 32)) {
            unsigned k;
            for (k = 0; k < 4; ++k) {
                char key[48];
                snprintf(key, sizeof(key), "animation %u left/right/direction/delay", k);
                {
                    char v[64];
                    snprintf(v, sizeof(v), "%u %u %u %u", xx_image_rd_u16be(d + anim + k * 2), xx_image_rd_u16be(d + anim + 8 + k * 2),
                             xx_image_rd_u16be(d + anim + 16 + k * 2), xx_image_rd_u16be(d + anim + 24 + k * 2));
                    xx_image_add_prop_text(img, "Degas", key, v);
                }
            }
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_degas = {
    "degas",
    "Degas / Degas Elite (Atari ST)",
    "pi1;pi2;pi3;pc1;pc2;pc3",
    "image/x-degas",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_ATARI_DEGAS,
    degas_probe,
    degas_load,
    NULL
};
