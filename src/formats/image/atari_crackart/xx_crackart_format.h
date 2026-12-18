/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Header validation shared by the image codec and the xxfclib reader.
 */
#ifndef XX_CRACKART_FORMAT_H
#define XX_CRACKART_FORMAT_H

#include "../xx_atari_st.h"

#include <string.h>

static unsigned ca_palette_words(unsigned res)
{
    return res == 0 ? 16U : (res == 1 ? 4U : 0U);
}

static bool ca_header_ok(const uint8_t *d, size_t n, size_t *data_at)
{
    unsigned res, words;
    if (n < 4 || d[0] != 'C' || d[1] != 'A' || d[2] > 1 || d[3] > 2) return false;
    res = d[3];
    words = ca_palette_words(res);
    if (n < 4U + words * 2U) return false;
    if (!xx_st_palette_valid(d + 4, words)) return false;
    *data_at = 4U + words * 2U;
    return true;
}

static bool ca_decompress(const uint8_t *src, size_t n, uint8_t *scr)
{
    uint8_t esc, delta;
    unsigned offset;
    size_t i = 4, written = 0, pos = 0, start = 0;
    if (n < 4) return false;
    esc = src[0];
    delta = src[1];
    offset = xx_image_rd_u16be(src + 2);
    if (offset == 0 || offset > XX_ST_SCREEN_SIZE) return false;
    if (scr) memset(scr, delta, XX_ST_SCREEN_SIZE);
    while (written < XX_ST_SCREEN_SIZE) {
        size_t count = 1;
        uint8_t value;
        bool skip = false;
        if (i >= n) return false;
        value = src[i++];
        if (value == esc) {
            uint8_t c;
            if (i >= n) return false;
            c = src[i++];
            if (c == esc) {
                value = esc;
            } else if (c == 0) {
                if (n - i < 2) return false;
                count = (size_t)src[i] + 1U;
                value = src[i + 1];
                i += 2;
            } else if (c == 1) {
                if (n - i < 3) return false;
                count = (size_t)src[i] * 256U + src[i + 1] + 1U;
                value = src[i + 2];
                i += 3;
            } else if (c == 2) {
                if (i >= n) return false;
                if (src[i] == 0) return true; /* end of data */
                if (n - i < 2) return false;
                count = (size_t)src[i] * 256U + src[i + 1] + 1U;
                i += 2;
                skip = true;
            } else {
                if (i >= n) return false;
                count = (size_t)c + 1U;
                value = src[i++];
            }
        }
        if (count > XX_ST_SCREEN_SIZE - written) count = XX_ST_SCREEN_SIZE - written;
        while (count--) {
            if (scr && !skip) scr[pos] = value;
            ++written;
            pos += offset;
            if (pos >= XX_ST_SCREEN_SIZE) {
                ++start;
                if (start >= offset) start = 0;
                pos = start;
            }
        }
    }
    return true;
}

static int ca_probe(const uint8_t *d, size_t n)
{
    size_t at;
    if (!ca_header_ok(d, n, &at)) return 0;
    if (d[2] == 0) return n == at + XX_ST_SCREEN_SIZE ? 70 : 0;
    return ca_decompress(d + at, n - at, NULL) ? 70 : 0;
}

/* xxfclib reader: the whole file is in d (n == total). */
static XXFC_MAYBE_UNUSED bool ca_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if ((int64_t)n != total || ca_probe(d, n) <= 0) return false;
    *size = total;
    return true;
}

#endif
