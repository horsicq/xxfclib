/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IM (LabEye / IFUNC image format, also written by PIL / Pillow): a text
 * header of "Key: value" lines (CR LF or LF), ended by a NUL or 0x1A byte;
 * the pixel data starts after the first 0x1A (Pillow pads the header to 511
 * bytes + 0x1A).  With "Lut:" a 768-byte planar palette (R[256] G[256]
 * B[256]) precedes the pixels.  Shared by the codec and the reader.
 */
#ifndef XX_PIL_IM_FORMAT_H
#define XX_PIL_IM_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

#define IM_HEADER_MAX 4096U

typedef struct im_header {
    char type[48];       /* "RGB", "Greyscale", "0 1", ... (without " image") */
    uint32_t w, h;
    uint32_t frames;
    bool lut;
    size_t data_at;      /* after the 0x1A (and after the LUT when present) */
    size_t lut_at;
} im_header;

static XXFC_MAYBE_UNUSED bool im_key(const uint8_t *line, size_t len, const char *key, const uint8_t **value, size_t *vlen)
{
    size_t k = strlen(key);
    if (len < k + 1 || memcmp(line, key, k) != 0 || line[k] != ':') return false;
    k += 1;
    while (k < len && line[k] == ' ') ++k;
    *value = line + k;
    *vlen = len - k;
    return true;
}

static XXFC_MAYBE_UNUSED bool im_number(const uint8_t *v, size_t n, size_t *i, uint32_t *out)
{
    uint64_t x = 0;
    size_t s = *i;
    while (*i < n && v[*i] == ' ') ++*i;
    s = *i;
    while (*i < n && v[*i] >= '0' && v[*i] <= '9') {
        x = x * 10U + (uint64_t)(v[*i] - '0');
        if (x > 0xFFFFFFFFU) return false;
        ++*i;
    }
    if (*i == s) return false;
    *out = (uint32_t)x;
    return true;
}

/* Parses the header in d[0..n); false when it is not an IM header. */
static XXFC_MAYBE_UNUSED bool im_parse(const uint8_t *d, size_t n, im_header *h)
{
    size_t at = 0, lim = n < IM_HEADER_MAX ? n : IM_HEADER_MAX;
    unsigned tags = 0;
    memset(h, 0, sizeof(*h));
    h->w = h->h = 512;
    h->frames = 1;
    xx_image_set_str(h->type, sizeof(h->type), "Greyscale");
    for (;;) {
        size_t e, len;
        const uint8_t *v;
        size_t vl;
        if (at >= lim) return false;
        if (d[at] == '\r') {
            ++at;
            continue;
        }
        if (d[at] == 0 || d[at] == 0x1A) break;
        e = at;
        while (e < lim && d[e] != '\n') ++e;
        if (e >= lim || e - at > 100) return false;
        len = e - at;
        if (len && d[at + len - 1] == '\r') --len;
        if (im_key(d + at, len, "Image type", &v, &vl)) {
            size_t k = vl;
            if (k >= 6 && memcmp(v + k - 6, " image", 6) == 0) k -= 6;
            if (k >= sizeof(h->type)) return false;
            memcpy(h->type, v, k);
            h->type[k] = 0;
            ++tags;
        } else if (im_key(d + at, len, "Image size (x*y)", &v, &vl)) {
            size_t i = 0;
            if (!im_number(v, vl, &i, &h->w) || i >= vl || (v[i] != '*' && v[i] != ',')) return false;
            ++i;
            if (!im_number(v, vl, &i, &h->h)) return false;
            ++tags;
        } else if (im_key(d + at, len, "File size (no of images)", &v, &vl)) {
            size_t i = 0;
            if (!im_number(v, vl, &i, &h->frames)) return false;
            ++tags;
        } else if (im_key(d + at, len, "Lut", &v, &vl)) {
            h->lut = true;
        } else if (im_key(d + at, len, "Name", &v, &vl) || im_key(d + at, len, "Comment", &v, &vl) ||
                   im_key(d + at, len, "Scale (x*y)", &v, &vl) || im_key(d + at, len, "Image name", &v, &vl)) {
            ++tags;
        } else {
            size_t i;
            /* any other "Key: value" line; a line without ':' is not IM */
            for (i = 0; i < len && d[at + i] != ':'; ++i) {
                if (d[at + i] < 0x20 || d[at + i] > 0x7E) return false;
            }
            if (i == len || i == 0) return false;
        }
        at = e + 1;
    }
    if (!tags) return false;
    while (at < n && d[at] != 0x1A) ++at;
    if (at >= n) return false;
    ++at;
    h->lut_at = at;
    if (h->lut) at += 768;
    h->data_at = at;
    return h->w && h->h && h->frames;
}

static XXFC_MAYBE_UNUSED int im_probe(const uint8_t *d, size_t n)
{
    im_header h;
    if (n < 16 || (memcmp(d, "Image type:", 11) != 0 && memcmp(d, "Name:", 5) != 0)) return 0;
    return im_parse(d, n, &h) ? 90 : 0;
}

static XXFC_MAYBE_UNUSED bool im_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    im_header h;
    if (im_probe(d, n) <= 0 || !im_parse(d, n, &h) || (int64_t)h.data_at > total) return false;
    *size = total;
    return true;
}

#endif
