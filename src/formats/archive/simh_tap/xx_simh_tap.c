/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * SIMH magnetic tape images (.tap) of ANSI-labelled tapes (DEC VMS/RSX/RSTS
 * distribution and DECUS tapes, Prime and other ANSI X3.27 volumes).
 *
 * Framing: every record is u32 LE length, the record, one pad byte when the
 * length is odd (old SIMH writers omit it: the trailer decides), and the same
 * u32 length again.  u32 0 is a tape mark, 0xFFFFFFFF the end of medium.
 * Bit 31 marks a record the drive could not read (rejected).  After two tape
 * marks in a row, bytes that are not a valid record are padding after the
 * logical end of tape and end the image.
 *
 * Tape files are separated by tape marks.  A file of 80-byte labels (VOL1,
 * HDRn, EOFn, EOVn, UHLn, UTLn; one damaged record is tolerated) describes
 * the next data file: HDR1 gives its 17-character name, HDR2 the record
 * format (col 5), block length (6-10), record length (11-15), carriage
 * control (37) and buffer offset (51-52).  Every other file is one member:
 *   format D (variable)  each block holds records of 4 ASCII digits (the
 *                        record length, the digits included) and data; '^'
 *                        fills the block.  Records become lines ending in LF
 *                        unless the carriage control is 'M' (embedded), when
 *                        the record bytes are joined as they are.
 *   other formats        the record bytes joined (F fixed records, U, or a
 *                        file with no labels).
 * A data file that is an OpenVMS BACKUP save set is given as the save set
 * (a .BCK file); a tape whose data files are all save sets is read by the
 * vmssaveset reader instead, which unpacks the save sets.
 */
#include "xxfclib/formats/archive/simh_tap/xx_simh_tap.h"
#include "../../xx_payload_members.h"
#include "../../xx_archive_output_name.h"

#define TAP_MAX_FILES 100000U
#define TAP_MAX_RECORD 0x00FFFFFFU

typedef struct tap_context {
    int64_t first;      /* offset of the first record's length word */
    uint32_t records;   /* records in the file */
    uint32_t skip;      /* HDR2 buffer offset: bytes before the records of a D block */
    char format;        /* 'D' converts, everything else is joined */
    bool lf;            /* D: end every record with LF */
} tap_context;

static uint32_t tap_u32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
/* One framing step at *at: 1 record (*length, data at *at + 4, *next),
 * 0 tape mark, 2 end of the image, -1 damaged framing. */
static int tap_step(Abstractformat *f, int64_t at, unsigned marks, uint32_t *length, int64_t *next)
{
    int64_t size = pm_available(f);
    uint8_t h[4];
    uint32_t n, len, trailer;
    int64_t pad;
    if (size - at < 4) return 2;
    if (!pm_read(f, at, h, 4)) return -1;
    n = tap_u32(h);
    if (!n) {
        *next = at + 4;
        return 0;
    }
    if (n == UINT32_C(0xFFFFFFFF)) return 2;
    len = n & TAP_MAX_RECORD;
    if ((n & UINT32_C(0x80000000)) || !len || (int64_t)len > size - at - 8) return marks >= 2U ? 2 : -1;
    pad = (int64_t)(len & 1U);
    if (pad && (int64_t)len + 9 > size - at) pad = 0;
    if (!pm_read(f, at + 4 + len + pad, h, 4)) return -1;
    trailer = tap_u32(h);
    if (trailer != n && pad) {
        if (!pm_read(f, at + 4 + len, h, 4)) return -1;
        trailer = tap_u32(h);
        pad = 0;
    }
    if (trailer != n) return marks >= 2U ? 2 : -1;
    *length = len;
    *next = at + 8 + (int64_t)len + pad;
    return 1;
}
static bool tap_is_label(const uint8_t *r, uint32_t n)
{
    static const char *const ids[] = {"VOL", "HDR", "EOF", "EOV", "UHL", "UTL"};
    size_t k;
    if (n != 80U) return false;
    for (k = 0; k < sizeof(ids) / sizeof(ids[0]); ++k)
        if (!xx_mem_compare(r, ids[k], 3) && r[3] >= '0' && r[3] <= '9') return true;
    return false;
}
static unsigned tap_digits(const uint8_t *p, unsigned n)
{
    unsigned v = 0, k;
    for (k = 0; k < n; ++k) {
        if (p[k] < '0' || p[k] > '9') return 0;
        v = v * 10U + (unsigned)(p[k] - '0');
    }
    return v;
}
static bool tap_write(xx_io_device *out, const uint8_t *p, size_t n, xx_pd_struct *pd)
{
    size_t at = 0;
    while (out && at < n) {
        ssize_t amount = xx_io_write(out, p + at, n - at);
        if ((pd && xx_pd_is_stopped(pd)) || amount <= 0 || (size_t)amount > n - at) return false;
        at += (size_t)amount;
    }
    return !(pd && xx_pd_is_stopped(pd));
}
/* Decode one D-format block; out NULL counts. *bad counts malformed blocks. */
static bool tap_d_block(const uint8_t *b, uint32_t n, uint32_t skip, bool lf, xx_io_device *out, uint64_t *produced, uint32_t *bad, xx_pd_struct *pd)
{
    uint32_t at = skip;
    while (at <= n && n - at >= 4U) {
        unsigned length;
        if (b[at] == '^') break;
        length = tap_digits(b + at, 4);
        if (length < 4U || length > n - at) {
            ++*bad;
            break;
        }
        if (out && !tap_write(out, b + at + 4U, length - 4U, pd)) return false;
        *produced += length - 4U;
        if (lf) {
            if (out && !tap_write(out, (const uint8_t *)"\n", 1, pd)) return false;
            ++*produced;
        }
        at += length;
    }
    return true;
}
/* Walk the records of one data file: count (out NULL) or write it. */
static bool tap_emit(Abstractformat *f, const tap_context *c, xx_io_device *out, uint64_t *produced, uint32_t *bad, xx_pd_struct *pd)
{
    int64_t at = c->first;
    uint32_t i;
    uint8_t *buffer = NULL;
    size_t capacity = 0;
    bool ok = true;
    *produced = 0;
    *bad = 0;
    for (i = 0; i < c->records && ok; ++i) {
        uint32_t length = 0;
        int64_t next = 0;
        if ((pd && xx_pd_is_stopped(pd)) || tap_step(f, at, 0, &length, &next) != 1) {
            ok = false;
            break;
        }
        if (c->format == 'D' || out) {
            if (length > capacity) {
                uint8_t *grown = (uint8_t *)xx_mem_realloc(buffer, length);
                if (!grown) {
                    ok = false;
                    break;
                }
                buffer = grown;
                capacity = length;
            }
            if (!pm_read(f, at + 4, buffer, length)) {
                ok = false;
                break;
            }
        }
        if (c->format == 'D') ok = tap_d_block(buffer, length, c->skip, c->lf, out, produced, bad, pd);
        else {
            if (out) ok = tap_write(out, buffer, length, pd);
            *produced += length;
        }
        at = next;
    }
    xx_mem_free(buffer);
    return ok;
}
static bool tap_read_all(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    uint64_t produced = 0;
    uint32_t bad = 0;
    const tap_context *c = (const tap_context *)m->context;
    return c && tap_emit(f, c, out, &produced, &bad, pd) && produced == (uint64_t)m->size;
}
/* The HDR1 file identifier as a member name (trailing dots and blanks off). */
static void tap_label_name(const uint8_t *r, char *out, size_t cap)
{
    size_t k, end = 0;
    for (k = 0; k < 17U && k + 1U < cap; ++k) {
        uint8_t c = r[4 + k];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '$' || c == ';';
        out[k] = ok ? (char)c : '_';
        if (c != ' ' && c != '.') end = k + 1U;
    }
    out[end] = 0;
}
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t at = 0, file_start = 0;
    unsigned marks = 0;
    uint32_t file_records = 0, label_records = 0, damaged = 0, files = 0;
    bool in_file = false, labels_seen = false;
    char name[64], format = 0;
    bool lf = true;
    uint32_t skip = 0;
    uint8_t r[80];
    name[0] = 0;
    for (;;) {
        uint32_t length = 0;
        int64_t next = 0;
        int step;
        if (pd && xx_pd_is_stopped(pd)) return false;
        step = tap_step(f, at, marks, &length, &next);
        if (step < 0) return false;
        if (step != 1 && in_file) {
            /* End of a file: a label group, or a data file to emit. */
            if (label_records && label_records + damaged == file_records && damaged <= 1U && file_records <= 12U) {
                labels_seen = true;
            } else {
                tap_context *c = (tap_context *)xx_mem_alloc(sizeof(*c));
                uint64_t produced = 0;
                uint32_t bad = 0;
                char leaf[64];
                pm_member *m;
                if (!c) return false;
                c->first = file_start;
                c->records = file_records;
                c->format = format;
                c->lf = lf;
                c->skip = skip;
                if (!tap_emit(f, c, NULL, &produced, &bad, pd) || produced > (uint64_t)INT64_MAX || ++files > TAP_MAX_FILES) {
                    xx_mem_free(c);
                    return false;
                }
                if (name[0]) xx_rt_snprintf(leaf, sizeof(leaf), "%s", name);
                else xx_rt_snprintf(leaf, sizeof(leaf), "file%04u.bin", (unsigned)files);
                /* A gather member: the size is the decoded size, the data
                 * come through read_all. */
                if (!pm_add(f, s, leaf, 0, 0)) {
                    xx_mem_free(c);
                    return false;
                }
                m = &s->items[s->count - 1U];
                m->offset = f->base_address + file_start;
                m->size = (int64_t)produced;
                m->packed_size = at - file_start;
                m->context = c;
                m->free_context = xx_mem_free;
                m->read_all = tap_read_all;
                m->display_name = xx_str_dup(leaf);
                if (!m->display_name) return false;
                name[0] = 0;
                format = 0;
                lf = true;
                skip = 0;
            }
            in_file = false;
        }
        if (step == 2) break;
        if (step == 0) {
            ++marks;
            at = next;
            continue;
        }
        marks = 0;
        if (!in_file) {
            in_file = true;
            file_start = at;
            file_records = label_records = damaged = 0;
        }
        ++file_records;
        if (length == 80U) {
            if (!pm_read(f, at + 4, r, 80)) return false;
            if (tap_is_label(r, 80)) {
                ++label_records;
                if (!xx_mem_compare(r, "HDR1", 4)) tap_label_name(r, name, sizeof(name));
                if (!xx_mem_compare(r, "HDR2", 4)) {
                    format = (char)r[4];
                    lf = r[36] != 'M';
                    skip = tap_digits(r + 50, 2);
                }
            } else {
                ++damaged;
            }
        } else {
            ++damaged;
        }
        at = next;
    }
    /* A tape: labels, and at least one data file. */
    if (!labels_seen || !s->count) return false;
    s->size = at;
    return true;
}

Abstractformat *xx_simh_tap_create(xx_io_device *d, int64_t base)
{
    Abstractformat *f = (Abstractformat *)xx_mem_alloc(sizeof(*f));
    if (f) pm_init(f, d, base, XX_FILE_TYPE_SIMH_TAP, "tap");
    return f;
}
void xx_simh_tap_free(Abstractformat *f)
{
    if (f) {
        xx_format_destroy(f);
        xx_mem_free(f);
    }
}
/* An 80-byte VOL1 label as the first record, framed both sides. */
xx_file_type_t xx_simh_tap_detect(xx_io_device *d, int64_t base)
{
    Abstractformat f;
    uint8_t h[88];
    int64_t cursor;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    if (!d || base < 0 || xx_io_size(d) < base + 88) return type;
    cursor = xx_io_tell(d);
    if (cursor < 0) return type;
    xx_mem_zero(&f, sizeof(f));
    f.device = d;
    f.base_address = base;
    if (pm_read(&f, 0, h, sizeof(h)) && tap_u32(h) == 80U && !xx_mem_compare(h + 4, "VOL1", 4) && tap_u32(h + 84) == 80U) type = XX_FILE_TYPE_SIMH_TAP;
    if (xx_io_seek64(d, cursor, SEEK_SET)) return XX_FILE_TYPE_UNKNOWN;
    return type;
}

#include "../../xx_format_abstract_extractor_adapter.h"
static Abstractformat *xx_simh_tap_open(xx_io_device *d)
{
    return xx_simh_tap_create(d, 0);
}
static const xx_file_type_t xx_simh_tap_types[] = {XX_FILE_TYPE_SIMH_TAP};
const xx_format_search_desc xx_simh_tap_search_desc = {xx_simh_tap_types, 1, NULL, 0, xx_simh_tap_open, xx_simh_tap_free, true};
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(simh_tap, xx_simh_tap_search_desc)
