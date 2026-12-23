/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Explicit header profiles observed in this lane. All offsets here are
 * relative to the decompressed header, not to the PE or compressed stream. */
#ifndef NSIS_LAYOUT_H
#define NSIS_LAYOUT_H
typedef struct ns_layout {
    uint32_t entries, count, strings, lang;
    unsigned width, opcode;
    bool modern, unicode, sync;
} ns_layout;
static uint32_t ns_u32(const uint8_t *p)
{
    return xx_data_get_u32(p, 4, 0, false);
}
static uint32_t ns_adler(const uint8_t *p, uint32_t n, unsigned seed)
{
    uint32_t a = seed, c = 0, i;
    for (i = 0; i < n; ++i) {
        a = (a + p[i]) % 65521U;
        c = (c + a) % 65521U;
    }
    return (c << 16U) | a;
}
static bool ns_layout_commands(const uint8_t *h, uint32_t n, const ns_layout *l)
{
    uint32_t i;
    if (l->entries > n || l->count > (n - l->entries) / l->width ||
        l->entries + l->count * l->width != l->strings || l->strings >= l->lang || l->lang > n || h[l->lang - 1U]) return false;
    for (i = 0; i < l->count; ++i) {
        const uint8_t *c = h + l->entries + i * l->width;
        char name[96];
        if (ns_u32(c) > 100U ||
            (ns_u32(c) == l->opcode && (ns_u32(c + 4U) > 4U || !ns_name(name, h, l->strings, l->lang, ns_u32(c + 8U), false)))) return false;
    }
    return true;
}
static bool ns_header_layout(const uint8_t *h, uint32_t n, ns_layout *out)
{
    /* fixed bytes, section-count offset, section width, command-count offset,
     * extract-file opcode, command width. UINT32_MAX denotes no sections. */
    static const uint32_t profiles[][6] = {
        {240,224,20,52,21,24}, {236,224,20,52,20,24},
        {276,260,20,56,21,24}, {248,176,20,180,15,24},
        {200,116,20,120,14,24}, {152,132,24,12,21,24},
        {248,236,20,52,17,24}, {120,UINT32_MAX,0,52,21,24},
        {3840,3828,48,416,21,36}
    };
    /* Forks tried only when none of the profiles above fits: NSIS 1.x with
     * the header at the end ("NullSoftInst", extract-file 5) and a 1.x build
     * with zlib-wrapped blocks and extract-file 15 (244 fixed bytes). */
    static const uint32_t forks[][6] = {
        {160,76,20,80,5,24}, {244,160,20,164,15,24}
    };
    ns_layout l, match;
    unsigned stride, j, matches = 0, width;
    uint32_t i, sections;
    xx_mem_zero(&l, sizeof(l));
    for (stride = 8U; stride <= 12U; stride += 4U) {
        bool wide = true;
        if (n < 4U + stride * 8U) continue;
        if (stride == 12U) {
            for (i = 0; i < 8U; ++i)
                if (ns_u32(h + 8U + i * 12U)) wide = false;
            if (!wide) continue;
        }
        l.entries = ns_u32(h + 4U + stride * 2U);
        l.count = ns_u32(h + stride * 3U);
        l.strings = ns_u32(h + 4U + stride * 3U);
        l.lang = ns_u32(h + 4U + stride * 4U);
        /* 28-byte commands; one observed 2.x fork (an AOL installer) has a
         * seventh parameter, 32 bytes, with the same opcodes and fields. */
        width = 28U;
        if (stride == 8U && l.count && l.entries <= n && l.strings > l.entries && (l.strings - l.entries) / l.count == 32U) width = 32U;
        if (l.entries < 4U + stride * 8U || l.entries > n || l.count > (n - l.entries) / width ||
            l.entries + l.count * width != l.strings || l.strings >= l.lang || l.lang > n || l.lang - l.strings < 2U || h[l.lang - 1U]) continue;
        l.width = width;
        l.opcode = 20U;
        l.modern = true;
        l.unicode = xx_data_get_u16(h + l.strings, 2, 0, false) == 0U;
        if (l.unicode && (((l.lang - l.strings) & 1U) || h[l.lang - 2U])) continue;
        *out = l;
        return true;
    }
    xx_mem_zero(&l, sizeof(l));
    if (n >= 148U) {
        uint32_t langs = ns_u32(h), lang_size = ns_u32(h + 4U), string_size = ns_u32(h + 12U);
        l.count = ns_u32(h + 8U);
        if (langs >= 1U && langs <= 256U && lang_size >= 6U && lang_size <= 4096U && (lang_size & 3U) == 2U &&
            langs * lang_size <= n && string_size < n - langs * lang_size) {
            l.lang = n - langs * lang_size;
            l.strings = l.lang - string_size;
            if (l.count <= l.strings / 28U) {
                l.entries = l.strings - l.count * 28U;
                l.width = 28U;
                l.opcode = 20U;
                for (i = 0; i < l.count; ++i) {
                    const uint8_t *c = h + l.entries + i * 28U;
                    if (ns_u32(c) == 21U && ns_u32(c + 4U) <= 3U && ns_u32(c + 8U) && ns_u32(c + 20U)) l.opcode = 21U;
                }
                if (l.entries >= 148U && ns_layout_commands(h, n, &l)) {
                    *out = l;
                    return true;
                }
            }
        }
    }
    for (j = 0; j < sizeof(profiles) / sizeof(profiles[0]); ++j) {
        const uint32_t *p = profiles[j];
        if (n < p[0]) continue;
        sections = p[1] == UINT32_MAX ? 0U : ns_u32(h + p[1]);
        if (sections > 256U) continue;
        xx_mem_zero(&l, sizeof(l));
        l.entries = p[0] + sections * p[2];
        l.count = ns_u32(h + p[3]);
        l.width = p[5];
        if (!l.count || l.count > 65535U || l.entries > n || l.count > (n - l.entries) / l.width) continue;
        l.strings = l.entries + l.count * l.width;
        l.lang = n;
        l.opcode = p[4];
        l.sync = j == 6U;
        if (ns_layout_commands(h, n, &l)) {
            match = l;
            ++matches;
        }
    }
    if (!matches) {
        for (j = 0; j < sizeof(forks) / sizeof(forks[0]); ++j) {
            const uint32_t *p = forks[j];
            if (n < p[0]) continue;
            sections = ns_u32(h + p[1]);
            if (sections > 256U) continue;
            xx_mem_zero(&l, sizeof(l));
            l.entries = p[0] + sections * p[2];
            l.count = ns_u32(h + p[3]);
            l.width = p[5];
            if (!l.count || l.count > 65535U || l.entries > n || l.count > (n - l.entries) / l.width) continue;
            l.strings = l.entries + l.count * l.width;
            l.lang = n;
            l.opcode = p[4];
            if (ns_layout_commands(h, n, &l)) {
                match = l;
                ++matches;
            }
        }
    }
    if (matches != 1U) return false;
    *out = match;
    return true;
}
#endif
