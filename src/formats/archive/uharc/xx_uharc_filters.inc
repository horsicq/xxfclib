/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * UHARC 0.4: the inverse file filters, applied in place to one decoded file
 * before its CRC-32 is checked. Included by xx_uharc.c.
 */

#define UHA_PICTURE_SIZE 513216U

static uint32_t uha_le16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t uha_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void uha_put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void uha_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* -1: the file is not an executable the filter claims; 1: claimed (changed or
 * not); 0: out of memory. */
static int uha_x86_filter(uint8_t *d, size_t size)
{
    const uint32_t n = (uint32_t)size;
    uint32_t lim, p, word;
    uint16_t list[128];
    uint32_t i;
    bool elf, mz;
    if (size < 0x400U || size > 0xFFFFFFFFU) return -1;
    word = uha_le16(d);
    elf = d[0] == 0x7FU && d[1] == 'E' && d[2] == 'L' && d[3] == 'F';
    mz = word == 0x5A4DU || word == 0x4D5AU || word == 0x514DU;
    if (!elf && !mz && !(d[0] == 'F' && d[1] == 'B' && d[2] == 'O' && d[3] == 'V')) return -1;
    lim = n - 0x0FU;
    if (elf) {
        if (uha_le16(d + 0x12) != 3U) return 1;
        p = 0x14U;
    } else if (mz) {
        uint32_t count = uha_le16(d + 6);
        if (count < 0x10U || count > 0x2000U) {
            p = 8U;
        } else {
            uint32_t tab = uha_le16(d + 0x18), end = tab + 4U * count;
            p = 0x1AU;
            if (tab >= 0x1CU && end < n) {
                uint8_t *plane;
                uint32_t k, values = 2U * count;
                if (end > lim) return 1;
                /* the table is stored as four byte planes; its words are running sums at distance 2 */
                plane = (uint8_t *)xx_mem_alloc((size_t)4U * count);
                if (!plane) return 0;
                xx_mem_copy(plane, d + tab, (size_t)4U * count);
                for (k = 0U; k < count; ++k) {
                    d[tab + 4U * k] = plane[k];
                    d[tab + 4U * k + 1U] = plane[count + k];
                    d[tab + 4U * k + 2U] = plane[2U * count + k];
                    d[tab + 4U * k + 3U] = plane[3U * count + k];
                }
                xx_mem_free(plane);
                for (k = 2U; k < values; ++k) uha_put16(d + tab + 2U * k, uha_le16(d + tab + 2U * k) + uha_le16(d + tab + 2U * k - 4U));
                p = end;
            }
        }
    } else {
        p = 0U;
    }
    for (i = 0U; i < 128U; ++i) list[i] = (uint16_t)i;
    while (p < lim) {
        uint32_t raw;
        int64_t v;
        if (d[p] != 0xE8U && d[p] != 0xE9U) {
            ++p;
            continue;
        }
        raw = uha_le32(d + p + 1U);
        v = (int64_t)(int32_t)raw;
        if (v == 0) {
            p += 4U;
        } else if (v > 0 && v <= (int64_t)n - 1) {
            /* absolute target back to relative */
            uha_put32(d + p + 1U, raw == p ? 0U - p : raw - p);
            p += 5U;
        } else if (v < 0 && v >= -(int64_t)p) {
            uha_put32(d + p + 1U, raw + n);
            p += 5U;
        } else {
            uint32_t hi = raw >> 16;
            if (hi == 0U || hi == ((n - 1U) >> 16) || hi == ((0U - p) >> 16)) {
                p += 4U;
            } else {
                /* a 16-bit operand: move-to-front code of recent targets */
                uint32_t lo = raw & 0xFFFFU;
                if (lo >= 0x8000U && lo < 0x8080U) {
                    uint32_t at = lo - 0x8000U;
                    uint16_t target = list[at];
                    uha_put16(d + p + 1U, (uint32_t)target - p);
                    for (; at > 0U; --at) list[at] = list[at - 1U];
                    list[0] = target;
                } else {
                    uint32_t pass;
                    /* each pass maps a list index to another value; 256 passes cover every cycle */
                    for (pass = 0U; pass < 256U; ++pass) {
                        lo = (lo + p) & 0xFFFFU;
                        for (i = 0U; i < 128U; ++i)
                            if (list[i] == lo) break;
                        if (i == 128U) break;
                        lo = 0x8000U + i;
                        uha_put16(d + p + 1U, lo);
                    }
                    if (lo < 0x8000U || lo > 0x807FU) {
                        for (i = 127U; i > 0U; --i) list[i] = list[i - 1U];
                        list[0] = (uint16_t)lo;
                    }
                }
                p += 4U;
            }
        }
    }
    return 1;
}

/* 0 = no template matches. 0x3F in a template matches any byte. */
static uint32_t uha_delta_step(const uint8_t *d, size_t size)
{
    static const uint8_t bmp[0x24] = {0x42, 0x4D, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F,
                                      0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x01, 0x00, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x3F};
    static const uint8_t wav[0x24] = {0x52, 0x49, 0x46, 0x46, 0x3F, 0x3F, 0x3F, 0x3F, 0x57, 0x41, 0x56, 0x45, 0x66, 0x6D, 0x74, 0x20, 0x3F, 0x3F,
                                      0x3F, 0x3F, 0x01, 0x00, 0x3F, 0x00, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x00};
    static const uint8_t voc[0x24] = {0x43, 0x72, 0x65, 0x61, 0x74, 0x69, 0x76, 0x65, 0x20, 0x56, 0x6F, 0x69, 0x63, 0x65, 0x20, 0x46, 0x69, 0x6C,
                                      0x65, 0x1A, 0x1A, 0x00, 0x0A, 0x01, 0x29, 0x11, 0x01, 0x3F, 0x3F, 0x3F, 0x3F, 0x00, 0x3F, 0x3F, 0x3F, 0x3F};
    const uint8_t *templates[3];
    uint32_t t, i;
    if (size < 0x400U) return 0U;
    templates[0] = bmp;
    templates[1] = voc;
    templates[2] = wav;
    for (t = 0U; t < 3U; ++t) {
        for (i = 0U; i < 0x24U; ++i)
            if (templates[t][i] != 0x3FU && templates[t][i] != d[i]) break;
        if (i < 0x24U) continue;
        if (t == 0U) return 3U;
        if (t == 1U) return 1U;
        if (d[0x16] != 1U && d[0x16] != 2U) return 0U;
        if (d[0x22] == 8U) return d[0x16];
        if (d[0x22] == 16U) return 2U * (uint32_t)d[0x16];
        return 0U;
    }
    return 0U;
}

static void uha_delta_filter(uint8_t *d, size_t size, uint32_t step)
{
    bool flip[4] = {false, false, false, false};
    size_t p;
    for (p = 0x24U; p < size; ++p) {
        const uint32_t x = d[p], k = (uint32_t)(p % step);
        const uint32_t r = flip[k] ? (0U - x) & 255U : x;
        if (x >= 0x80U) flip[k] = !flip[k];
        d[p] = (uint8_t)(r + (p - step >= 0x24U ? d[p - step] : 0U));
    }
}

/* 297 bands of 1728 column bytes back to 2376 rows of 216 bytes. */
static bool uha_picture_filter(uint8_t *d)
{
    uint8_t *band = (uint8_t *)xx_mem_alloc(1728U);
    uint32_t b, r, c, k;
    if (!band) return false;
    for (b = 0U; b < 297U; ++b) {
        uint8_t *rows = d + (size_t)1728U * b;
        xx_mem_copy(band, rows, 1728U);
        for (r = 0U; r < 8U; ++r)
            for (c = 0U; c < 216U; ++c) {
                uint32_t v = 0U;
                for (k = 0U; k < 8U; ++k) v = (v << 1) | ((band[8U * c + k] >> (7U - r)) & 1U);
                rows[216U * r + c] = (uint8_t)v;
            }
    }
    xx_mem_free(band);
    return true;
}

/* false: out of memory. */
static bool uha_unfilter(uint8_t *d, size_t size, uint32_t flags2)
{
    if ((flags2 & 0x80U) && size == UHA_PICTURE_SIZE) return uha_picture_filter(d);
    if (flags2 & 0x01U) {
        int claimed = uha_x86_filter(d, size);
        if (claimed >= 0) return claimed != 0;
    }
    if (flags2 & 0x02U) {
        uint32_t step = uha_delta_step(d, size);
        if (step) uha_delta_filter(d, size, step);
    }
    return true;
}
