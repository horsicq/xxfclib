/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Locate an appended Metakit database using bounded executable tables.
 * This helper reads headers and at most 4096 bytes after the executable;
 * the caller validates the declared database, commit, schema and columns.
 */
#ifndef XX_STARKIT_CARRIER_H
#define XX_STARKIT_CARRIER_H

static bool xx_starkit_carrier_read(Abstractformat *f, int64_t span, uint64_t at, void *p, size_t n)
{
    return at <= (uint64_t)span && n <= (uint64_t)span - at &&
           xx_starkit_read_at(f, f->base_address + (int64_t)at, p, n);
}

static int64_t xx_starkit_pe_end(Abstractformat *f, int64_t span, xx_pd_struct *pd)
{
    uint8_t h[64], row[40];
    uint64_t table, table_end, high, ends[96], starts[96];
    uint32_t pe, headers;
    uint16_t count, opt;
    unsigned i, j;
    if (!xx_starkit_carrier_read(f, span, 0, h, 64) || xx_rt_memcmp(h, "MZ", 2)) return -1;
    pe = xx_data_get_u32(h + 60, 4, 0, false);
    if (pe < 64 || pe > 1048576 || !xx_starkit_carrier_read(f, span, pe, h, 24) || xx_rt_memcmp(h, "PE\0\0", 4)) return -1;
    count = xx_data_get_u16(h + 6, 2, 0, false);
    opt = xx_data_get_u16(h + 20, 2, 0, false);
    if (!count || count > 96 || opt < 64 || opt > 4096 || !xx_starkit_carrier_read(f, span, (uint64_t)pe + 24, h, 64) ||
        (xx_data_get_u16(h, 2, 0, false) != 0x10b && xx_data_get_u16(h, 2, 0, false) != 0x20b)) return -1;
    table = (uint64_t)pe + 24 + opt;
    table_end = table + (uint64_t)count * 40;
    headers = xx_data_get_u32(h + 60, 4, 0, false);
    if (headers < table_end || headers > (uint64_t)span) return -1;
    high = headers;
    for (i = 0; i < count; ++i) {
        uint32_t size, pos, flags;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_starkit_carrier_read(f, span, table + (uint64_t)i * 40, row, sizeof(row))) return -1;
        size = xx_data_get_u32(row + 16, 4, 0, false);
        pos = xx_data_get_u32(row + 20, 4, 0, false);
        flags = xx_data_get_u32(row + 36, 4, 0, false);
        if (!pos && (flags & 0xe0U) == 0x80U) size = 0;
        /* Packed launchers may overstate SizeOfHeaders. A physical section
         * still must start after the actual section table. */
        if (size && (pos < table_end || pos > (uint64_t)span || size > (uint64_t)span - pos)) return -1;
        starts[i] = pos;
        ends[i] = size ? (uint64_t)pos + size : pos;
        for (j = 0; size && j < i; ++j)
            if (ends[j] > starts[j] && starts[i] < ends[j] && starts[j] < ends[i]) return -1;
        if (size && ends[i] > high) high = ends[i];
    }
    return (int64_t)high;
}

static int64_t xx_starkit_macho_end(Abstractformat *f, int64_t span, xx_pd_struct *pd)
{
    uint8_t h[56];
    bool be;
    uint32_t count, bytes, i;
    uint64_t at = 28, stop, high;
    if (!xx_starkit_carrier_read(f, span, 0, h, 28)) return -1;
    be = !xx_rt_memcmp(h, "\xfe\xed\xfa\xce", 4);
    if (!be && xx_rt_memcmp(h, "\xce\xfa\xed\xfe", 4)) return -1;
    if (xx_data_get_u32(h + 12, 4, 0, be) != 2) return -1;
    count = xx_data_get_u32(h + 16, 4, 0, be);
    bytes = xx_data_get_u32(h + 20, 4, 0, be);
    stop = at + bytes;
    if (!count || count > 4096 || bytes > 16777216 || stop > (uint64_t)span) return -1;
    high = stop;
    for (i = 0; i < count; ++i) {
        uint32_t cmd, size;
        if ((pd && xx_pd_is_stopped(pd)) || at > stop || stop - at < 8 || !xx_starkit_carrier_read(f, span, at, h, 8)) return -1;
        cmd = xx_data_get_u32(h, 4, 0, be);
        size = xx_data_get_u32(h + 4, 4, 0, be);
        if (size < 8 || (size & 3) || size > stop - at) return -1;
        if (cmd == 1) {
            uint32_t pos, n, sections;
            if (size < 56 || !xx_starkit_carrier_read(f, span, at, h, 56)) return -1;
            pos = xx_data_get_u32(h + 32, 4, 0, be);
            n = xx_data_get_u32(h + 36, 4, 0, be);
            sections = xx_data_get_u32(h + 48, 4, 0, be);
            if (sections > (size - 56) / 68 || pos > (uint64_t)span || n > (uint64_t)span - pos) return -1;
            if (n && (uint64_t)pos + n > high) high = (uint64_t)pos + n;
        }
        at += size;
    }
    return at == stop ? (int64_t)high : -1;
}

static int64_t xx_starkit_carrier_base(Abstractformat *f, int64_t total, const uint8_t *head, xx_pd_struct *pd)
{
    uint8_t prefix[4096], footer[16], h[8];
    int64_t span = total - f->base_address;
    bool mz = head[0] == 'M' && head[1] == 'Z';
    int64_t low = mz ? xx_starkit_pe_end(f, span, pd) : xx_starkit_macho_end(f, span, pd);
    size_t n, i;
    if (pd && xx_pd_is_stopped(pd)) return -1;
    if (low >= 0 && low < span) {
        n = span - low < (int64_t)sizeof(prefix) ? (size_t)(span - low) : sizeof(prefix);
        if (!xx_starkit_carrier_read(f, span, (uint64_t)low, prefix, n)) return -1;
        for (i = 0; i + 8 <= n; ++i)
            if (!xx_rt_memcmp(prefix + i, "JL\x1a\0", 4)) return f->base_address + low + (int64_t)i;
    }
    /* Preserve the historical final-commit locator for DOS/PE launchers
     * whose database is separated from the executable by a larger gap. */
    if (mz && xx_starkit_read_at(f, total - 16, footer, sizeof(footer)) && xx_data_get_u32(footer, 4, 0, true) == 0x80000000U) {
        int64_t size = (int64_t)xx_data_get_u32(footer + 4, 4, 0, true) + 16;
        if (size >= 24 && size < span && xx_starkit_read_at(f, total - size, h, sizeof(h)) &&
            !xx_rt_memcmp(h, "JL\x1a\0", 4) && xx_data_get_u32(h + 4, 4, 0, true) == size) return total - size;
    }
    return -1;
}
#endif
