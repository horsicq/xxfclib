/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Instyler SFX 1.x (Delphi stub, zlib members). Layout measured on the 15
 * samples of F:\ARC_error7\err1\instyler(1.6)[zlib]_err (three stub builds):
 *
 *   PE overlay (the end of the furthest section's raw data)
 *     +0x0000  "IS" 01 1A
 *     +0x0004  16 option bytes
 *     +0x0014  Pascal strings (string[255] each: length byte + 255), the
 *              licence text, button captions ...
 *     +0x1A98  u16 number of files
 *     +0x1A9A  u16 (1 in every sample)
 *     +0x1AA0  the file records; one stub build has one more string[255]
 *              first, so its records start at +0x1BA0
 *   file record, 287 bytes:
 *     u8, u8         (1, 1)
 *     u32            data offset, relative to the data area
 *     string[255]    target name, e.g. "%appfolder%\book\bk1"
 *     u8[8]          time
 *     u8[8]          version (all FF when there is none)
 *     u32            size
 *     u32            packed size
 *     u8
 *   161 bytes of exit-helper strings, then the data area: per file
 *   "zlb" 1A and a zlib stream of `packed size` bytes.
 *
 * The record table position is chosen by the data: the start where every
 * record's data offset lands on a "zlb" 1A tag. The last member's data must
 * end inside the file. Nothing is executed.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/installer/instyler_sfx/xx_instyler_sfx.h"
#include "../../common/xx_carrier_helpers.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/io/xx_io.h"

#ifdef INSTYLER_SFX
#define XX_INSTYLER_SFX_FILE_TYPE XX_FILE_TYPE_INSTYLER_SFX
#else
#define XX_INSTYLER_SFX_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define ISTY_COUNT_AT 0x1A98
#define ISTY_RECORD 287U
#define ISTY_TAIL 161
#define ISTY_MAX_FILES 16384U
#define ISTY_TAG_SIZE 4U

static const uint8_t isty_magic[4] = {'I', 'S', 0x01, 0x1A};
static const uint8_t isty_tag[ISTY_TAG_SIZE] = {'z', 'l', 'b', 0x1A};
static const int64_t isty_tables[2] = {0x1AA0, 0x1BA0};

/* Counts what the inflater produces and forwards it to `destination`. */
typedef struct isty_sink_s {
    xx_io_device *destination;
    uint64_t total;
} isty_sink;

static ssize_t isty_sink_write(xx_io_device *self, const void *buffer, size_t n)
{
    isty_sink *sink = self ? (isty_sink *)self->priv : NULL;
    size_t done = 0;
    if (!sink || (!buffer && n)) return -1;
    while (sink->destination && done < n) {
        ssize_t w = xx_io_write(sink->destination, (const uint8_t *)buffer + done, n - done);
        if (w <= 0 || (size_t)w > n - done) return -1;
        done += (size_t)w;
    }
    sink->total += (uint64_t)n;
    return (ssize_t)n;
}
static ssize_t isty_sink_read(xx_io_device *self, void *buffer, size_t n)
{
    (void)self;
    (void)buffer;
    (void)n;
    return -1;
}
static int isty_sink_seek(xx_io_device *self, long offset, int whence)
{
    (void)self;
    (void)offset;
    (void)whence;
    return -1;
}
static int isty_sink_close(xx_io_device *self)
{
    (void)self;
    return 0;
}
static int64_t isty_sink_size(xx_io_device *self)
{
    isty_sink *sink = self ? (isty_sink *)self->priv : NULL;
    return sink ? (int64_t)sink->total : -1;
}

/* Inflate one member (the zlib stream behind its tag) into `out` (NULL
 * verifies); the Adler-32 and the recorded size must both hold. */
static bool isty_read_all(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    isty_sink sink;
    xx_io_device device;
    int64_t consumed = 0;
    if (!f || !m || m->packed_size < 6 || m->size < 0) return false;
    xx_mem_zero(&sink, sizeof(sink));
    sink.destination = out;
    xx_mem_zero(&device, sizeof(device));
    device.read = isty_sink_read;
    device.write = isty_sink_write;
    device.seek = isty_sink_seek;
    device.close = isty_sink_close;
    device.total_size = isty_sink_size;
    device.get_total_size = isty_sink_size;
    device.size = isty_sink_size;
    device.priv = &sink;
    if (!xx_zlib_stream_unpack_device_checked(f->device, m->offset, m->packed_size, &device, &consumed, 0U, pd)) return false;
    return consumed == m->packed_size && sink.total == (uint64_t)m->size && !(pd && xx_pd_is_stopped(pd));
}

/* "%appfolder%\book\bk1" -> "appfolder/book/bk1". */
static char *isty_name(const uint8_t *text, size_t n)
{
    char *name = (char *)xx_mem_alloc(n + 1U);
    size_t i, at = 0;
    if (!name) return NULL;
    for (i = 0; i < n; ++i) {
        char c = (char)text[i];
        if (c == '%') continue;
        name[at++] = c == '\\' ? '/' : c;
    }
    name[at] = 0;
    return name;
}

/* Is the table at `table` (count records) consistent: every name a
 * non-empty printable string and every data offset on a tag inside the file? */
static bool isty_table_ok(Abstractformat *f, int64_t overlay, int64_t table, uint32_t count, int64_t total, xx_pd_struct *pd)
{
    uint8_t record[ISTY_RECORD], tag[ISTY_TAG_SIZE];
    int64_t data = table + (int64_t)count * ISTY_RECORD + ISTY_TAIL;
    uint32_t i;
    if (overlay + data > total) return false;
    for (i = 0; i < count; ++i) {
        uint32_t offset, packed, length, k;
        if (carrier_stop(pd) || !pm_read(f, overlay + table + (int64_t)i * ISTY_RECORD, record, ISTY_RECORD)) return false;
        offset = xx_data_get_u32(record + 2, 4, 0, false);
        length = record[6];
        packed = xx_data_get_u32(record + 282, 4, 0, false);
        if (!length) return false;
        for (k = 0; k < length; ++k)
            if (record[7 + k] < 0x20U || record[7 + k] == 0x7FU) return false;
        if (!carrier_range(total, (uint64_t)(overlay + data) + offset, (uint64_t)ISTY_TAG_SIZE + packed) ||
            !pm_read(f, overlay + data + (int64_t)offset, tag, ISTY_TAG_SIZE) || xx_rt_memcmp(tag, isty_tag, ISTY_TAG_SIZE) != 0)
            return false;
    }
    return true;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t overlay, cabinet, cabinet_end, total = pm_available(f), table = -1, data, end = 0;
    uint8_t head[4], field[2], record[ISTY_RECORD];
    uint32_t count, i;
    size_t k;
    if (!carrier_pe(f, &overlay, &cabinet, &cabinet_end, pd) || overlay <= 0 || total - overlay < ISTY_COUNT_AT + 2) return false;
    if (!pm_read(f, overlay, head, 4) || xx_rt_memcmp(head, isty_magic, 4) != 0 || !pm_read(f, overlay + ISTY_COUNT_AT, field, 2)) return false;
    count = xx_data_get_u16(field, 2, 0, false);
    if (!count || count > ISTY_MAX_FILES) return false;
    for (k = 0; k < sizeof(isty_tables) / sizeof(isty_tables[0]); ++k)
        if (isty_table_ok(f, overlay, isty_tables[k], count, total, pd)) {
            table = isty_tables[k];
            break;
        }
    if (table < 0) return false;
    data = overlay + table + (int64_t)count * ISTY_RECORD + ISTY_TAIL;
    for (i = 0; i < count; ++i) {
        uint32_t offset, size, packed;
        int64_t at;
        pm_member *m;
        char *name;
        if (carrier_stop(pd) || !pm_read(f, overlay + table + (int64_t)i * ISTY_RECORD, record, ISTY_RECORD)) return false;
        offset = xx_data_get_u32(record + 2, 4, 0, false);
        size = xx_data_get_u32(record + 278, 4, 0, false);
        packed = xx_data_get_u32(record + 282, 4, 0, false);
        at = data + (int64_t)offset + ISTY_TAG_SIZE;
        name = isty_name(record + 7, record[6]);
        if (!name || !pm_add(f, s, name, at, packed)) {
            xx_mem_free(name);
            return false;
        }
        m = &s->items[s->count - 1U];
        m->display_name = name;
        m->size = size;
        m->compression_method = 8U;
        m->read_all = isty_read_all;
        if (at + (int64_t)packed > end) end = at + (int64_t)packed;
    }
    s->size = end;
    return s->count > 0 && !(pd && xx_pd_is_stopped(pd));
}

void xx_instyler_sfx_init(xx_instyler_sfx *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_INSTYLER_SFX_FILE_TYPE, "exe")
xx_instyler_sfx *xx_instyler_sfx_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_instyler_sfx, r, xx_instyler_sfx_init, d, b)
void xx_instyler_sfx_destroy(xx_instyler_sfx *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_instyler_sfx_free(xx_instyler_sfx *r)
{
    if (r) {
        xx_instyler_sfx_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_instyler_sfx_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_instyler_sfx_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
