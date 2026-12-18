/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Header validation shared by the image codec and the xxfclib reader.
 */
#ifndef XX_TINY_FORMAT_H
#define XX_TINY_FORMAT_H

#include "../xx_atari_st.h"

#include <string.h>

typedef struct tny_header {
    unsigned res;
    size_t pal_at, ctrl_at, data_at;
    unsigned ctrl_count, data_count;
} tny_header;

static bool tny_parse_header(const uint8_t *d, size_t n, tny_header *h)
{
    size_t at;
    if (n < 1 || d[0] > 5) return false;
    h->res = d[0] > 2 ? d[0] - 3U : d[0];
    at = d[0] > 2 ? 5U : 1U;
    if (n < at + 32U + 4U) return false;
    h->pal_at = at;
    if (h->res != 2 && !xx_st_palette_valid(d + at, 16)) return false; /* mono: palette unused */
    at += 32;
    h->ctrl_count = xx_image_rd_u16be(d + at);
    h->data_count = xx_image_rd_u16be(d + at + 2);
    h->ctrl_at = at + 4;
    h->data_at = h->ctrl_at + h->ctrl_count;
    if (h->ctrl_count < 1 || h->data_count < 1 || h->data_count > 16000U) return false;
    /* the stream must fit in the file; at most a few bytes of padding after */
    if (h->data_at + (size_t)h->data_count * 2U > n) return false;
    return true;
}

static bool tny_unpack(const uint8_t *d, const tny_header *h, uint8_t *scr)
{
    const uint8_t *ctrl = d + h->ctrl_at, *data = d + h->data_at;
    size_t ci = 0, di = 0, written = 0, pos = 0;
    while (written < 16000U) {
        int x;
        size_t count;
        bool repeat;
        if (ci >= h->ctrl_count) return false;
        x = (int8_t)ctrl[ci++];
        if (x < 0) {
            count = (size_t)(-x);
            repeat = false;
        } else if (x == 0 || x == 1) {
            if (h->ctrl_count - ci < 2) return false;
            count = (size_t)xx_image_rd_u16be(ctrl + ci);
            ci += 2;
            repeat = x == 0;
        } else {
            count = (size_t)x;
            repeat = true;
        }
        if (repeat && di >= h->data_count) return false;
        if (!repeat && count > h->data_count - di) return false;
        if (count > 16000U - written) count = 16000U - written;
        while (count--) {
            const uint8_t *w = data + di * 2U;
            if (scr) {
                scr[pos] = w[0];
                scr[pos + 1] = w[1];
            }
            if (!repeat) ++di;
            ++written;
            pos += 160;
            if (pos >= XX_ST_SCREEN_SIZE) {
                pos -= XX_ST_SCREEN_SIZE - 8U;
                if (pos >= 160) pos -= 158;
            }
        }
        if (repeat) ++di;
    }
    return true;
}

static int tny_probe(const uint8_t *d, size_t n)
{
    tny_header h;
    if (!tny_parse_header(d, n, &h)) return 0;
    if (n - (h.data_at + (size_t)h.data_count * 2U) > 128U) return 0;
    return tny_unpack(d, &h, NULL) ? 60 : 0;
}

/* xxfclib reader: the whole file is in d (n == total). */
static XXFC_MAYBE_UNUSED bool tny_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if ((int64_t)n != total || tny_probe(d, n) <= 0) return false;
    *size = total;
    return true;
}

#endif
