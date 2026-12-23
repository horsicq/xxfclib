/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Sax Setup (Sax Software installer, "SaxSetup" stub). Measured on 7
 * packages (Instalar, magicwebsetup, absolute, snowland, ImageViewer660,
 * saxcomm, HK_Memory). The last 0x38 bytes of the file are a trailer:
 *
 *   u32 x 12   six (offset, size) pairs, absolute file offsets:
 *              [0] the setup engine (_setup.dll), compressed
 *              [2] the setup script (".lst"), stored
 *              [3] the dialog strings ("TXT1\0Setup\0..."), stored
 *              [5] the payload: compressed streams back to back up to the
 *                  trailer; pairs [1] and [4] are zero in every sample
 *   "SaxSetup"
 *
 * Every compressed stream is Mark Nelson's LZSS: MSB-first bits, flag 1 =
 * literal byte, flag 0 = 12-bit window index (0 ends the stream, the next
 * stream starts at the following byte) and a 4-bit length + 2; the 4096-byte
 * window starts zeroed with the write position at 1.
 *
 * Script file records: u16 4, u32 length + file name, u32 length + target
 * folder ("<Install>", "<System>", "<Install>\Help", ...), a 40-byte block
 * whose last two u32 are the plain size and the stream offset relative to the
 * payload start. Streams the script does not name (the uninstaller, banner
 * bitmaps) are published as "_stream_<offset>.bin". The streams have no
 * checksum: the reader requires the declared plain size of every named
 * stream, every named offset to be a stream start, and the last stream to end
 * exactly at the trailer.
 */
#include "xxfclib/formats/installer/sax_setup/xx_sax_setup.h"
#include "../../xx_legacy_archive.h"
#include "../../xx_archive_output_name.h"
#include "xxfclib/codepages/xx_codepage.h"

#define SAX_TRAILER 0x38U
#define SAX_WINDOW 4096U
#define SAX_BLOCK 40U
#define SAX_MAX_ENGINE (16U * 1024U * 1024U)

typedef struct sax_record {
    uint32_t offset; /**< Relative to the payload start. */
    uint32_t size;
    char name[300];
} sax_record;

/* Decodes one stream from in[0, n). out NULL counts only. Fails when the
 * output would pass cap or the input ends before the end marker. */
static bool sax_lzss(ac_blob *b, const uint8_t *in, uint32_t n, uint8_t *out, uint32_t cap, uint32_t *written, uint32_t *used)
{
    uint8_t win[SAX_WINDOW];
    uint32_t p = 0, w = 0, cur = 1, rack = 0;
    uint8_t mask = 0x80U;
    xx_mem_zero(win, sizeof(win));
#define SAX_BIT(v)                                \
    do {                                          \
        if (mask == 0x80U) {                      \
            if (p >= n) return false;             \
            rack = in[p++];                       \
        }                                         \
        (v) = (rack & mask) ? 1U : 0U;            \
        mask = (uint8_t)(mask >> 1);              \
        if (!mask) mask = 0x80U;                  \
    } while (0)
    for (;;) {
        uint32_t flag, v = 0, i, bit;
        if ((w & 0xFFFFU) == 0 && !ac_poll(b)) return false;
        SAX_BIT(flag);
        if (flag) {
            for (i = 0; i < 8U; ++i) {
                SAX_BIT(bit);
                v = (v << 1) | bit;
            }
            if (w >= cap) return false;
            if (out) out[w] = (uint8_t)v;
            ++w;
            win[cur] = (uint8_t)v;
            cur = (cur + 1U) & (SAX_WINDOW - 1U);
        } else {
            uint32_t index = 0, length = 0;
            for (i = 0; i < 12U; ++i) {
                SAX_BIT(bit);
                index = (index << 1) | bit;
            }
            if (!index) break;
            for (i = 0; i < 4U; ++i) {
                SAX_BIT(bit);
                length = (length << 1) | bit;
            }
            length += 2U;
            if (length > cap - w) return false;
            for (i = 0; i < length; ++i) {
                uint8_t c = win[(index + i) & (SAX_WINDOW - 1U)];
                if (out) out[w] = c;
                ++w;
                win[cur] = c;
                cur = (cur + 1U) & (SAX_WINDOW - 1U);
            }
        }
    }
#undef SAX_BIT
    *written = w;
    *used = p;
    return true;
}

/* A stored ANSI name as UTF-8 (Windows-1252; ASCII unchanged). */
static char *sax_utf8_name(const char *raw, size_t n)
{
    const xx_codepage *cp = xx_codepage_by_number(1252U);
    char *out = (char *)xx_mem_alloc(n * 3U + 1U);
    size_t used = 0, written = 0, i;
    if (!out) return NULL;
    if (cp && xx_codepage_to_utf8(cp, (const unsigned char *)raw, n, (unsigned char *)out, n * 3U, &used, &written) == XX_CODEPAGE_OK && used == n) {
        out[written] = 0;
        return out;
    }
    for (i = 0; i < n; ++i) out[i] = (unsigned char)raw[i] < 0x80U ? raw[i] : '_';
    out[n] = 0;
    return out;
}
static bool sax_member(Abstractformat *f, pm_stream *s, ac_blob *b, const char *name, uint8_t *data, uint32_t size, uint32_t packed)
{
    pm_member *m;
    if (!ac_memory(f, s, b, "member", data, size, packed, 1U)) return false;
    m = &s->items[s->count - 1U];
    m->display_name = sax_utf8_name(name, xx_rt_strlen(name));
    if (!m->display_name) return false;
    xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
    return true;
}
static bool sax_stored(Abstractformat *f, pm_stream *s, ac_blob *b, const char *name, uint32_t at, uint32_t size)
{
    pm_member *m;
    if (!ac_emit(f, s, b, "member", at, size)) return false;
    m = &s->items[s->count - 1U];
    m->display_name = sax_utf8_name(name, xx_rt_strlen(name));
    if (!m->display_name) return false;
    xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
    return true;
}
/* Decodes the stream at `at` (sized by a counting pass) and publishes it. */
static bool sax_stream(Abstractformat *f, pm_stream *s, ac_blob *b, const char *name, uint32_t at, uint32_t end, uint32_t expect, bool sized, uint32_t *next)
{
    uint32_t size, used, check, cap = sized ? expect : SAX_MAX_ENGINE;
    uint8_t *out;
    if (!sax_lzss(b, b->p + at, end - at, NULL, cap, &size, &used) || (sized && size != expect)) return false;
    out = ac_alloc(b, size);
    if (!out) return false;
    if (!sax_lzss(b, b->p + at, end - at, out, size, &check, &used) || check != size) {
        ac_release(b, out, size);
        return false;
    }
    *next = at + used;
    return sax_member(f, s, b, name, out, size, used);
}
/* "<Install>\Help" -> "Install/Help": placeholders lose their brackets. */
static bool sax_folder(const uint8_t *p, uint32_t n, char *out, size_t cap, size_t *len)
{
    uint32_t i;
    size_t o = 0;
    for (i = 0; i < n; ++i) {
        uint8_t c = p[i];
        if (c < 0x20U || c == 0x7FU) return false;
        if (c == '<' || c == '>') continue;
        if (c == 0x5CU) c = '/';
        if (c == '/' && (!o || out[o - 1U] == '/')) continue;
        if (o + 1U >= cap) return false;
        out[o++] = (char)c;
    }
    while (o && (out[o - 1U] == ' ' || out[o - 1U] == '/')) --o;
    out[o] = 0;
    *len = o;
    return true;
}
/* Record capacity for a script of n bytes: a record needs at least
 * 2+4+1+4+1+40 bytes. */
static uint32_t sax_capacity(uint32_t n)
{
    uint32_t cap = n / 52U + 1U;
    return cap > AC_MAX_MEMBERS ? AC_MAX_MEMBERS : cap;
}
static bool sax_records(ac_blob *b, uint32_t at, uint32_t n, sax_record **list, uint32_t *count)
{
    uint32_t i = 0, cap = sax_capacity(n), k = 0;
    sax_record *r = NULL;
    r = (sax_record *)ac_alloc(b, cap * (uint32_t)sizeof(sax_record));
    if (!r) return false;
    while (i + 6U <= n) {
        const uint8_t *p = b->p + at + i;
        uint32_t len, dl, j, t;
        if (p[0] != 4U || p[1] != 0U) {
            ++i;
            continue;
        }
        len = xx_data_get_u32(p + 2, 4, 0, false);
        if (len < 1U || len > 260U || len + 10U > n - i) {
            ++i;
            continue;
        }
        dl = xx_data_get_u32(p + 6U + len, 4, 0, false);
        j = 10U + len;
        if (dl < 1U || dl > 260U || dl + SAX_BLOCK > n - i - j || p[j] != '<') {
            ++i;
            continue;
        }
        for (t = 0; t < len; ++t)
            if (p[6U + t] < 0x20U || p[6U + t] >= 0x7FU) break;
        if (t != len) {
            ++i;
            continue;
        }
        if (k >= cap) {
            ac_release(b, (uint8_t *)r, cap * (uint32_t)sizeof(sax_record));
            return false;
        }
        {
            char folder[280];
            size_t fl, nl = len;
            const uint8_t *nm = p + 6U, *blk = p + j + dl;
            while (nl && nm[nl - 1U] == ' ') --nl;
            if (!nl || !sax_folder(p + j, dl, folder, sizeof(folder), &fl)) {
                ac_release(b, (uint8_t *)r, cap * (uint32_t)sizeof(sax_record));
                return false;
            }
            if (fl)
                xx_rt_snprintf(r[k].name, sizeof(r[k].name), "%s/%.*s", folder, (int)nl, (const char *)nm);
            else
                xx_rt_snprintf(r[k].name, sizeof(r[k].name), "%.*s", (int)nl, (const char *)nm);
            r[k].size = xx_data_get_u32(blk + 32, 4, 0, false);
            r[k].offset = xx_data_get_u32(blk + 36, 4, 0, false);
            ++k;
        }
        i += j + dl + SAX_BLOCK;
    }
    *list = r;
    *count = k;
    return true;
}
static bool sax_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t t[12], i, end, p, k = 0, count = 0;
    sax_record *list = NULL;
    bool ok = false;
    if (b->n < 0x400U + SAX_TRAILER || b->p[0] != 'M' || b->p[1] != 'Z' || xx_rt_memcmp(b->p + b->n - 8U, "SaxSetup", 8)) return false;
    end = b->n - SAX_TRAILER;
    for (i = 0; i < 12U; ++i) t[i] = xx_data_get_u32(b->p + end + i * 4U, 4, 0, false);
    for (i = 0; i < 12U; i += 2U)
        if (t[i + 1U] && (t[i] > end || t[i + 1U] > end - t[i])) return false;
    if (!t[1] || !t[5] || !t[11] || t[10] + t[11] != end) return false;
    if (!sax_stream(f, s, b, "_setup.dll", t[0], t[0] + t[1], 0, false, &p) || p != t[0] + t[1]) return false;
    if (!sax_stored(f, s, b, "_setup.lst", t[4], t[5])) return false;
    if (t[7] && !sax_stored(f, s, b, "_setup.txt", t[6], t[7])) return false;
    if (!sax_records(b, t[4], t[5], &list, &count)) return false;
    p = t[10];
    while (p < end) {
        uint32_t rel = p - t[10], next;
        if (k < count && list[k].offset == rel) {
            if (!sax_stream(f, s, b, list[k].name, p, end, list[k].size, true, &next)) goto done;
            ++k;
        } else {
            char name[32];
            if (k < count && list[k].offset < rel) goto done;
            xx_rt_snprintf(name, sizeof(name), "_stream_%x.bin", rel);
            if (!sax_stream(f, s, b, name, p, end, 0, false, &next)) goto done;
        }
        p = next;
    }
    ok = p == end && k == count;
done:
    ac_release(b, (uint8_t *)list, sax_capacity(t[5]) * (uint32_t)sizeof(sax_record));
    return ok;
}
AC_PARSE(sax_parse)
AC_DEFINE(sax_setup, XX_FILE_TYPE_SAX_SETUP, "exe")
