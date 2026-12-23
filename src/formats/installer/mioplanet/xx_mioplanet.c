/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Mioplanet installer / MioExe packages (Mioplanet Starter stub, Delphi).
 * Measured on 8 packages (miotoolbox, tagmachine, Liquid6, AxlTraffic,
 * ecalc, pixelruler, dtalpha, miofactory). After the PE sections:
 *
 *   "[(*|*)]" + the runtime reader (an MZ/PE "mioreader" executable)
 *   "[(*|*)]" + 'N' + package header, 0x12C bytes from the separator:
 *               "N???<serial>" or "NCMOBJECT", user/licence strings, zeros
 *   +0x12C      ASCII decimal member count, NUL
 *               count records of 57 bytes: 9 spaces, the size as ASCII
 *               decimal left-justified in 12 bytes, the name space-padded
 *               to 36 bytes
 *               9 spaces
 *   member data back to back in table order, ending exactly at EOF
 *
 * Members whose name ends in "__" are kept by the runtime in a packed form
 * (byte 0x1F, u32 big-endian plain size, then a codec that is not known);
 * they are published as stored, as the package holds them. The separator
 * string also occurs inside the stub's code, so the table is the last
 * separator and the reader the one followed by "MZ".
 */
#include "xxfclib/formats/installer/mioplanet/xx_mioplanet.h"
#include "../../xx_legacy_archive.h"
#include "../../xx_archive_output_name.h"

#define MIO_SEP_LEN 7U
#define MIO_HEADER 0x12CU
#define MIO_RECORD 57U
#define MIO_PAD 9U
#define MIO_MAX_COUNT 65535U
static const uint8_t mio_sep[MIO_SEP_LEN] = {'[', '(', '*', '|', '*', ')', ']'};

static bool mio_spaces(const uint8_t *p, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i)
        if (p[i] != ' ') return false;
    return true;
}
/* ASCII decimal in [p, p + n), optionally followed by spaces only. */
static bool mio_decimal(const uint8_t *p, uint32_t n, uint32_t *value)
{
    uint64_t v = 0;
    uint32_t i = 0;
    if (!n || p[0] < '0' || p[0] > '9') return false;
    while (i < n && p[i] >= '0' && p[i] <= '9') {
        v = v * 10U + (uint64_t)(p[i] - '0');
        if (v > 0x7FFFFFFFU) return false;
        ++i;
    }
    if (!mio_spaces(p + i, n - i)) return false;
    *value = (uint32_t)v;
    return true;
}
static bool mio_name(const uint8_t *p, char *out, size_t cap)
{
    uint32_t n = 36U, i;
    while (n && p[n - 1U] == ' ') --n;
    if (!n || n >= cap || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return false;
    for (i = 0; i < n; ++i) {
        uint8_t c = p[i];
        if (c < 0x20U || c == '/' || c == 0x5CU || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return false;
        out[i] = (char)c;
    }
    out[n] = 0;
    return true;
}
static bool mio_emit(Abstractformat *f, pm_stream *s, ac_blob *b, const char *name, uint32_t at, uint32_t size)
{
    pm_member *m;
    if (!ac_emit(f, s, b, "member", at, size)) return false;
    m = &s->items[s->count - 1U];
    m->display_name = xx_str_dup(name);
    if (!m->display_name) return false;
    xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
    return true;
}
static bool mio_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t i, table = 0, reader = 0, count, at, data, digits;
    bool found_table = false, found_reader = false;
    if (b->n < 0x400U || b->p[0] != 'M' || b->p[1] != 'Z') return false;
    /* The last separator: the package table. */
    for (i = b->n - MIO_SEP_LEN; i > 0; --i) {
        if ((i & 0xFFFFU) == 0 && !ac_poll(b)) return false;
        if (b->p[i] == '[' && !xx_rt_memcmp(b->p + i, mio_sep, MIO_SEP_LEN)) {
            table = i;
            found_table = true;
            break;
        }
    }
    if (!found_table || !ac_span(b, table, MIO_HEADER + 2U) || b->p[table + MIO_SEP_LEN] != 'N') return false;
    /* The first separator followed by "MZ": the runtime reader. */
    for (i = 0; i + MIO_SEP_LEN + 2U <= table; ++i) {
        if ((i & 0xFFFFU) == 0 && !ac_poll(b)) return false;
        if (b->p[i] == '[' && !xx_rt_memcmp(b->p + i, mio_sep, MIO_SEP_LEN) && b->p[i + MIO_SEP_LEN] == 'M' && b->p[i + MIO_SEP_LEN + 1U] == 'Z') {
            reader = i + MIO_SEP_LEN;
            found_reader = true;
            break;
        }
    }
    if (!found_reader) return false;
    at = table + MIO_HEADER;
    for (digits = 0; digits < 12U && ac_span(b, at + digits, 1) && b->p[at + digits]; ++digits)
        if (b->p[at + digits] < '0' || b->p[at + digits] > '9') return false;
    if (!digits || digits >= 12U || !ac_span(b, at + digits, 1) || !mio_decimal(b->p + at, digits, &count) || !count || count > MIO_MAX_COUNT) return false;
    at += digits + 1U;
    if ((uint64_t)count * MIO_RECORD + MIO_PAD > (uint64_t)(b->n - at)) return false;
    data = at + count * MIO_RECORD;
    if (!mio_spaces(b->p + data, MIO_PAD)) return false;
    data += MIO_PAD;
    /* First pass: the table must account for every byte up to EOF. */
    {
        uint64_t end = data;
        for (i = 0; i < count; ++i) {
            const uint8_t *r = b->p + at + i * MIO_RECORD;
            uint32_t size;
            char name[40];
            if (!mio_spaces(r, MIO_PAD) || !mio_decimal(r + MIO_PAD, 12U, &size) || !mio_name(r + 21U, name, sizeof(name))) return false;
            end += size;
            if (end > b->n) return false;
        }
        if (end != b->n) return false;
    }
    if (!mio_emit(f, s, b, "mioreader.exe", reader, table - reader)) return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *r = b->p + at + i * MIO_RECORD;
        uint32_t size;
        char name[40];
        if (!ac_poll(b) || !mio_decimal(r + MIO_PAD, 12U, &size) || !mio_name(r + 21U, name, sizeof(name)) || !mio_emit(f, s, b, name, data, size)) return false;
        data += size;
    }
    return true;
}
AC_PARSE(mio_parse)
AC_DEFINE(mioplanet, XX_FILE_TYPE_MIOPLANET, "exe")
