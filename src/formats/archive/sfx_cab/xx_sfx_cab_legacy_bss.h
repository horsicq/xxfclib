/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT */
static bool sfx_cab_legacy_carrier(Abstractformat *f, int64_t *low, xx_pd_struct *pd)
{
    uint8_t dos[64], coff[24], opt[64], row[40];
    carrier_extent spans[96];
    unsigned physical_count = 0;
    int64_t limit = pm_available(f);
    bool bss = false, truncated = false, aligned = true;

    if (carrier_stop(pd) || !pm_read(f, 0, dos, sizeof(dos)) || xx_rt_memcmp(dos, "MZ", 2)) return false;
    uint32_t pe = xx_data_get_u32(dos + 60, 4, 0, false);
    if (pe < 64 || pe > 1048576 || !pm_read(f, pe, coff, sizeof(coff)) || xx_rt_memcmp(coff, "PE\0\0", 4)) return false;
    uint16_t count = xx_data_get_u16(coff + 6, 2, 0, false);
    uint16_t optional = xx_data_get_u16(coff + 20, 2, 0, false);
    if (!count || count > 96 || optional < sizeof(opt) || optional > 4096 || !pm_read(f, (int64_t)pe + 24, opt, sizeof(opt))) return false;
    uint16_t magic = xx_data_get_u16(opt, 2, 0, false);
    uint32_t headers = xx_data_get_u32(opt + 60, 4, 0, false);
    int64_t table = (int64_t)pe + 24 + optional;
    if ((magic != 0x10b && magic != 0x20b) || headers < table + (int64_t)count * 40 || table > limit) return false;

    for (unsigned i = 0; i < count; ++i) {
        int64_t entry = table + (int64_t)i * 40;
        if (carrier_stop(pd)) return false;
        if (entry > limit - 40) {
            truncated = true;
            break;
        }
        if (!pm_read(f, entry, row, sizeof(row))) return false;
        uint32_t n = xx_data_get_u32(row + 16, 4, 0, false);
        uint32_t at = xx_data_get_u32(row + 20, 4, 0, false);
        if (!n) continue;
        if (!at) {
            /* A legacy linker describes virtual .bss with a rounded raw size. */
            uint32_t virtual_size = xx_data_get_u32(row + 8, 4, 0, false);
            if (bss || magic != 0x10b || xx_data_get_u32(opt + 36, 4, 0, false) != 512 || (headers & 511U) ||
                xx_rt_memcmp(row, ".bss\0\0\0\0", 8) || xx_data_get_u32(row + 36, 4, 0, false) != 0xc0000080U ||
                !virtual_size || (((uint64_t)virtual_size + 511U) & ~UINT64_C(511)) != n || xx_data_get_u32(opt + 12, 4, 0, false) != n) return false;
            bss = true;
            continue;
        }
        if (at < headers) return false;
        if ((at & 511U) || (n & 511U)) aligned = false;
        spans[physical_count].lo = at;
        spans[physical_count++].hi = (int64_t)at + n;
        if (!carrier_range(limit, at, n)) truncated = true;
    }
    /* Some stubs are physically clipped after a complete cabinet. Only that
     * layout may use the truncation fallback. Legacy .bss needs a full image. */
    if (bss ? (!physical_count || truncated || !aligned) : !truncated) return false;
    if (!carrier_extents(spans, physical_count, pd)) return false;
    *low = 64;
    return true;
}
