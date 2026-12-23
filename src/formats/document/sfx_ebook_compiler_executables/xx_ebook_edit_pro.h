/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
/* EBook Edit Pro books (trailer version 3.21): a Delphi viewer with the book
 * appended. Layout recovered from the books themselves (err7 lane tail2d,
 * ebookedit/FORMAT.md); nothing in the viewer is executed.
 *
 *   trailer, last 16 bytes: u32 data_len (data starts at size - data_len),
 *                           double 3.21, u32 (0x1397 in every known book)
 *   str:  u32 length, bytes XOR-chained with the previous plain byte, the
 *         first one with the low byte of the length; there is no key
 *   data: u32 id, double build time, u32 height, u32 width, u8 1,
 *         7 str (title, colours, ids, author, url), u8 splash [str],
 *         u8 0, u8 buttons, u8 0, u32 w, u32 h, u8 1, u8 1,
 *         buttons x {u32 bmp size, u8 id, str caption, raw BMP},
 *         str logo url, u8, u8 logo [u32 size, zlib], u8 protected, u8 1,
 *         str password (viewer UI gate only), str message,
 *         protected: u8, u32, u32 trial days, 12 str,
 *         u32 links x {u8, str, str},
 *         u32 files x {str name, u32 csize, 6 flag bytes, csize bytes zlib},
 *         u32 pages x str, str start page, str about, 4 bytes, trailer.
 *
 * The grammar has no offsets; a book is accepted only when the walk lands
 * exactly on the trailer. Members are single zlib streams whose Adler-32 is
 * the only check; the unpacked size is not stored. */
#ifndef XX_EBOOK_EDIT_PRO_PRIVATE_H
#define XX_EBOOK_EDIT_PRO_PRIVATE_H
#define EBK_VARIANT_EDIT_PRO 4U
#define EEP_TRAILER 16
#define EEP_MAX_STRING (16U * 1024U * 1024U)
#define EEP_MAX_ITEMS 65535U

typedef struct eep_cursor_s {
    xx_io_device *device;
    int64_t base, at, end;
} eep_cursor;

static bool eep_take(eep_cursor *c, void *out, size_t n)
{
    if (c->at < 0 || c->at > c->end || (int64_t)n > c->end - c->at) return false;
    if (out && n && !ebk_read_at(c->device, c->base + c->at, out, n)) return false;
    c->at += (int64_t)n;
    return true;
}
static bool eep_u8(eep_cursor *c, uint8_t *v)
{
    return eep_take(c, v, 1U);
}
static bool eep_u32(eep_cursor *c, uint32_t *v)
{
    uint8_t b[4];
    if (!eep_take(c, b, 4U)) return false;
    *v = xx_data_get_u32(b, 4, 0, false);
    return true;
}
/* Skips one str; with @p plain (room for @p capacity bytes) it is also
 * decoded and its length returned in *length. */
static bool eep_str(eep_cursor *c, uint8_t *plain, size_t capacity, size_t *length)
{
    uint32_t n, i;
    if (!eep_u32(c, &n) || n > EEP_MAX_STRING || (int64_t)n > c->end - c->at) return false;
    if (!plain) return eep_take(c, NULL, n);
    if (n > capacity || !eep_take(c, plain, n)) return false;
    for (i = 0U; i < n; ++i) plain[i] ^= i ? plain[i - 1U] : (uint8_t)n;
    *length = n;
    return true;
}

/* Walks the book; with @p items (room for @p capacity) the files are kept. */
static bool ebk_edit_pro_scan(Abstractformat *f, ebk_info *info, ebk_member *items, uint32_t capacity, xx_pd_struct *pd)
{
    static const uint8_t magic[8] = {0xae, 0x47, 0xe1, 0x7a, 0x14, 0xae, 0x09, 0x40};
    uint8_t tail[EEP_TRAILER], b8, buttons, protect, logo;
    uint32_t data_len, n, i, files;
    int64_t total, size, start;
    eep_cursor c;
    if (ebk_stopped(pd) || !f->device) return false;
    total = xx_io_total_size(f->device);
    if (total < f->base_address) return false;
    size = total - f->base_address;
    if (size < 0x200 || !ebk_read_at(f->device, f->base_address + size - EEP_TRAILER, tail, sizeof(tail)) || xx_rt_memcmp(tail + 4, magic, sizeof(magic)) != 0)
        return false;
    data_len = xx_data_get_u32(tail, 4, 0, false);
    if ((int64_t)data_len > size - 0x40 || data_len < 64U + EEP_TRAILER) return false;
    start = size - (int64_t)data_len;
    c.device = f->device;
    c.base = f->base_address;
    c.at = start;
    c.end = size - EEP_TRAILER;
    /* id, build time, height, width, 1 */
    if (!eep_take(&c, NULL, 4U + 8U + 4U + 4U) || !eep_u8(&c, &b8) || b8 != 1U) return false;
    for (i = 0U; i < 7U; ++i)
        if (!eep_str(&c, NULL, 0U, NULL)) return false;
    if (!eep_u8(&c, &b8) || b8 > 1U || (b8 && !eep_str(&c, NULL, 0U, NULL))) return false;
    if (!eep_u8(&c, &b8) || !eep_u8(&c, &buttons) || !eep_u8(&c, &b8) || !eep_take(&c, NULL, 8U) || !eep_u8(&c, &b8) || !eep_u8(&c, &b8)) return false;
    for (i = 0U; i < buttons; ++i) {
        uint32_t bmp;
        if (ebk_stopped(pd) || !eep_u32(&c, &bmp) || !eep_u8(&c, &b8) || !eep_str(&c, NULL, 0U, NULL) || !eep_take(&c, NULL, bmp)) return false;
    }
    if (!eep_str(&c, NULL, 0U, NULL) || !eep_u8(&c, &b8) || !eep_u8(&c, &logo) || logo > 1U) return false;
    if (logo) {
        if (!eep_u32(&c, &n) || !eep_take(&c, NULL, n)) return false;
    }
    if (!eep_u8(&c, &protect) || protect > 1U || !eep_u8(&c, &b8) || !eep_str(&c, NULL, 0U, NULL) || !eep_str(&c, NULL, 0U, NULL)) return false;
    if (protect) {
        if (!eep_u8(&c, &b8) || !eep_take(&c, NULL, 8U)) return false;
        for (i = 0U; i < 12U; ++i)
            if (!eep_str(&c, NULL, 0U, NULL)) return false;
    }
    if (!eep_u32(&c, &n) || n > EEP_MAX_ITEMS) return false;
    for (i = 0U; i < n; ++i)
        if (ebk_stopped(pd) || !eep_u8(&c, &b8) || !eep_str(&c, NULL, 0U, NULL) || !eep_str(&c, NULL, 0U, NULL)) return false;
    if (!eep_u32(&c, &files) || files == 0U || files > EEP_MAX_ITEMS || (items && files > capacity)) return false;
    for (i = 0U; i < files; ++i) {
        uint8_t name[EBK_MAX_NAME], head[2];
        size_t length = 0U;
        uint32_t packed;
        int64_t header = c.at;
        if (ebk_stopped(pd) || !eep_str(&c, name, sizeof(name), &length) || length == 0U || !eep_u32(&c, &packed) || !eep_take(&c, NULL, 6U) ||
            packed < EBK_MIN_PACKED || packed > (uint32_t)INT32_MAX || (int64_t)packed > c.end - c.at || !ebk_read_at(c.device, c.base + c.at, head, 2U) ||
            !ebk_zlib_header_ok(head))
            return false;
        if (items) {
            ebk_member *m = &items[i];
            m->header_offset = header;
            m->data_offset = c.at;
            m->header_size = (uint32_t)(c.at - header);
            m->packed_size = packed;
            m->packed_span = packed;
            m->name = ebk_name(name, length);
            if (!m->name) return false;
        }
        c.at += packed;
    }
    if (!eep_u32(&c, &n) || n > EEP_MAX_ITEMS) return false;
    for (i = 0U; i < n; ++i)
        if (ebk_stopped(pd) || !eep_str(&c, NULL, 0U, NULL)) return false;
    if (!eep_str(&c, NULL, 0U, NULL) || !eep_str(&c, NULL, 0U, NULL) || !eep_take(&c, NULL, 4U) || c.at != c.end) return false;
    xx_rt_memset(info, 0, sizeof(*info));
    info->variant = EBK_VARIANT_EDIT_PRO;
    info->count = files;
    info->payload = start;
    info->first = start;
    info->members_end = c.at;
    info->names = -1;
    info->end = size;
    info->has_trailer = true;
    xx_rt_memcpy(info->tag, "EEPro", 6);
    return true;
}
#endif
