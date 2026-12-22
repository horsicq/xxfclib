/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Sygic Drive resource packages (.pak: maps <cc>.pak, images.pak, voice
 * alphanumeric.pak / navigation.pak, vat.pak):
 *
 *   0x00  "1kap"
 *   0x04  u16 LE  entry count
 *   0x06  count entries:
 *         u16 LE  name length in UTF-16 units, the NUL included
 *         UTF-16LE name, NUL-terminated
 *         "sffo"  (the tag "offs" reversed)
 *         u32 LE  absolute data offset
 *         u32 LE  data size
 *   the member data follows the directory, stored (no compression).
 *
 * Members are read in place from the device, so packages larger than the
 * 64 MiB whole-file limit (map packages run past 100 MiB) are fine.
 */
#include "xxfclib/formats/archive/sygic_pak/xx_sygic_pak.h"
#include "../../xx_payload_members.h"
#include "../../xx_archive_output_name.h"

#define SYGIC_MAX_ENTRIES 65535U
#define SYGIC_MAX_NAME 512U

static uint16_t sygic_u16(const uint8_t *p)
{
    return (uint16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}
static uint32_t sygic_u32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
/* UTF-16LE (units, the last one NUL) -> UTF-8; false on a bad name. */
static bool sygic_name(const uint8_t *raw, uint32_t units, char *out, size_t cap)
{
    uint32_t i;
    size_t o = 0;
    if (units < 2U || sygic_u16(raw + (units - 1U) * 2U)) return false;
    for (i = 0; i + 1U < units; ++i) {
        uint32_t c = sygic_u16(raw + i * 2U);
        if (c >= 0xD800U && c <= 0xDBFFU && i + 2U < units) {
            uint32_t lo = sygic_u16(raw + (i + 1U) * 2U);
            if (lo < 0xDC00U || lo > 0xDFFFU) return false;
            c = 0x10000U + ((c - 0xD800U) << 10) + (lo - 0xDC00U);
            ++i;
        } else if (c >= 0xD800U && c <= 0xDFFFU) {
            return false;
        }
        if (c < 0x20U || c == 0x7FU) return false;
        if (c == '\\') c = '/';
        if (c < 0x80U) {
            if (o + 1U >= cap) return false;
            out[o++] = (char)c;
        } else if (c < 0x800U) {
            if (o + 2U >= cap) return false;
            out[o++] = (char)(0xC0U | (c >> 6));
            out[o++] = (char)(0x80U | (c & 0x3FU));
        } else if (c < 0x10000U) {
            if (o + 3U >= cap) return false;
            out[o++] = (char)(0xE0U | (c >> 12));
            out[o++] = (char)(0x80U | ((c >> 6) & 0x3FU));
            out[o++] = (char)(0x80U | (c & 0x3FU));
        } else {
            if (o + 4U >= cap) return false;
            out[o++] = (char)(0xF0U | (c >> 18));
            out[o++] = (char)(0x80U | ((c >> 12) & 0x3FU));
            out[o++] = (char)(0x80U | ((c >> 6) & 0x3FU));
            out[o++] = (char)(0x80U | (c & 0x3FU));
        }
    }
    out[o] = 0;
    return o && xx_archive_relative_name_ok(out);
}
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[6], raw[SYGIC_MAX_NAME * 2U], tag[12];
    int64_t size = pm_available(f), at = 6, end;
    uint32_t count, i;
    if (size < 6 || !pm_read(f, 0, h, 6) || xx_mem_compare(h, "1kap", 4)) return false;
    count = sygic_u16(h + 4);
    if (!count || count > SYGIC_MAX_ENTRIES) return false;
    end = at;
    for (i = 0; i < count; ++i) {
        char name[SYGIC_MAX_NAME * 3U + 1U];
        uint32_t units, offset, length;
        pm_member *m;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (size - at < 2 || !pm_read(f, at, h, 2)) return false;
        units = sygic_u16(h);
        at += 2;
        if (!units || units > SYGIC_MAX_NAME || size - at < (int64_t)units * 2 + 12) return false;
        if (!pm_read(f, at, raw, units * 2U) || !sygic_name(raw, units, name, sizeof(name))) return false;
        at += (int64_t)units * 2;
        if (!pm_read(f, at, tag, 12) || xx_mem_compare(tag, "sffo", 4)) return false;
        at += 12;
        offset = sygic_u32(tag + 4);
        length = sygic_u32(tag + 8);
        if ((int64_t)offset > size || (int64_t)length > size - (int64_t)offset) return false;
        if (!pm_add(f, s, name, offset, length)) return false;
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup(name);
        if (!m->display_name) return false;
        if ((int64_t)offset + (int64_t)length > end) end = (int64_t)offset + (int64_t)length;
    }
    /* Data never overlaps the directory. */
    for (i = 0; i < s->count; ++i)
        if (s->items[i].size && s->items[i].offset - f->base_address < at) return false;
    s->size = end > at ? end : at;
    return true;
}

Abstractformat *xx_sygic_pak_create(xx_io_device *d, int64_t base)
{
    Abstractformat *f = (Abstractformat *)xx_mem_alloc(sizeof(*f));
    if (f) pm_init(f, d, base, XX_FILE_TYPE_SYGIC_PAK, "pak");
    return f;
}
void xx_sygic_pak_free(Abstractformat *f)
{
    if (f) {
        xx_format_destroy(f);
        xx_mem_free(f);
    }
}
xx_file_type_t xx_sygic_pak_detect(xx_io_device *d, int64_t base)
{
    Abstractformat f;
    uint8_t h[24];
    int64_t cursor;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    uint32_t units;
    if (!d || base < 0 || xx_io_size(d) < base + 24) return type;
    cursor = xx_io_tell(d);
    if (cursor < 0) return type;
    xx_mem_zero(&f, sizeof(f));
    f.device = d;
    f.base_address = base;
    if (!pm_read(&f, 0, h, sizeof(h))) goto done;
    units = sygic_u16(h + 6);
    /* magic, a non-zero count, a sane first name length and an ASCII-range
     * first UTF-16 unit. */
    if (!xx_mem_compare(h, "1kap", 4) && (h[4] || h[5]) && units >= 2U && units <= SYGIC_MAX_NAME && h[8] >= 0x20U && !h[9]) type = XX_FILE_TYPE_SYGIC_PAK;
done:
    if (xx_io_seek64(d, cursor, SEEK_SET)) return XX_FILE_TYPE_UNKNOWN;
    return type;
}

#include "../../xx_format_abstract_extractor_adapter.h"
static Abstractformat *xx_sygic_pak_open(xx_io_device *d)
{
    return xx_sygic_pak_create(d, 0);
}
static const xx_file_type_t xx_sygic_pak_types[] = {XX_FILE_TYPE_SYGIC_PAK};
const xx_format_search_desc xx_sygic_pak_search_desc = {xx_sygic_pak_types, 1, NULL, 0, xx_sygic_pak_open, xx_sygic_pak_free, true};
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sygic_pak, xx_sygic_pak_search_desc)
