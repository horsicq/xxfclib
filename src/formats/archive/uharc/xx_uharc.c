/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * UHARC (.uha), Uwe Herklotz 1997-2005. Native reader for the 0.4 format.
 *
 *   0x00  "UHA", version byte (4)
 *   0x04  0x24 header bytes, XORed with (i*i + K), K = the byte at 0x2A
 *   0x28  low 16 bits of the CRC-32 of contents stream 4
 *   0x2A  low 16 bits of the CRC-32 of the plain header bytes
 *   0x2C  data stream: all files back to back, packed by one codec run
 *   then  contents table: file CRCs, names (LZP), dates and times (LZW),
 *         folder / size / attribute planes (LZW); each stream enciphered
 *
 * The archive is solid: a member is only reachable by decoding the stream
 * from its start. The stream is decoded once, into memory, on the first test
 * or extraction; every later member is served from that buffer, so a full
 * extraction is linear. A failed decode is remembered too (the members before
 * the damage stay available).
 *
 * Other versions (0.2, 0.6) are identified and advertise no records.
 *
 * Codecs: xx_uharc_codec.inc (range decoder, contexts, cipher, RLE, LZW,
 * LZP), xx_uharc_alz.inc (multimedia predictors, ALZ), xx_uharc_ppm.inc
 * (PPM), xx_uharc_filters.inc (x86, sample delta, bilevel picture).
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_option_limits.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "../../common/xx_format_options.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/uharc/xx_uharc.h"

#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#ifdef UHARC
#define XX_UHARC_FILE_TYPE XX_FILE_TYPE_UHARC
#else
#define XX_UHARC_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_UHARC_PROBE_SIZE 16U
#define XX_UHARC_MIN_SIZE 32
#define XX_UHARC_VERSION_MIN 0x01U
#define XX_UHARC_VERSION_MAX 0x06U
#define XX_UHARC_HEADER_SIZE 0x2CU
/* Decoded stream, packed stream and codec tables together, when the caller
 * gives no memory option. */
#define XX_UHARC_DEFAULT_MEMORY (UINT64_C(2048) * 1024 * 1024)
#define XX_UHARC_SLICE 0x40000U

#include "xx_uharc_tables.inc"
#include "xx_uharc_codec.inc"
#include "xx_uharc_alz.inc"
#include "xx_uharc_ppm.inc"
#include "xx_uharc_filters.inc"

enum { UHA_MEMBER_UNKNOWN = 0, UHA_MEMBER_OK, UHA_MEMBER_BAD_CRC, UHA_MEMBER_NOT_DECODED };

typedef struct uha_entry {
    char *name; /* relative path, '/' separators, safe to create */
    uint32_t size;
    uint32_t crc;
    uint32_t start; /* offset in the decoded stream */
    uint16_t date, time;
    uint8_t attr;
    bool folder;
} uha_entry;

struct xx_uharc_contents {
    /* header */
    bool header_ok;
    uint8_t flags1, flags2, method;
    uint32_t ndirs, usize, csize, nfiles;
    uint32_t names_size, names_csize, times_csize, attr_csize;
    uint32_t crc_a, crc_b, crc_c;
    /* contents table */
    bool table_ok;
    uha_entry *entries; /* the nfiles files in table order, then the folders without files */
    size_t count;
    uint32_t *bounds; /* cumulative end of every file */
    uint8_t key[256];
    uint64_t table_memory; /* what entries, their names and bounds hold while the object lives */
    /* decoded stream */
    bool decoded;
    uint8_t *data;
    size_t good; /* bytes of data that were decoded */
    uint8_t *status;
    const char *error;
};

typedef struct uha_cursor {
    size_t at;
} uha_cursor;

static void xx_uharc_vtable_destroy(Abstractformat *self);

static bool xx_uharc_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool uha_error(xx_pd_struct *pd, const char *text)
{
    if (pd && !xx_pd_is_stopped(pd)) xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, text);
    return false;
}

static bool xx_uharc_probe(Abstractformat *self, uint8_t *version_out)
{
    uint8_t header[XX_UHARC_PROBE_SIZE];
    int64_t total;
    size_t index;
    bool varied = false;

    if (!self || !self->device || self->base_address < 0) {
        return false;
    }
    total = xx_io_total_size(self->device);
    if (total < self->base_address || total - self->base_address < XX_UHARC_MIN_SIZE) {
        return false;
    }
    if (!xx_uharc_read_at(self, self->base_address, header, sizeof(header))) {
        return false;
    }
    if (header[0] != 'U' || header[1] != 'H' || header[2] != 'A' || header[3] < XX_UHARC_VERSION_MIN || header[3] > XX_UHARC_VERSION_MAX) {
        return false;
    }
    for (index = 5U; index < sizeof(header); ++index) {
        if (header[index] != header[4]) {
            varied = true;
            break;
        }
    }
    if (!varied) {
        return false;
    }
    if (version_out) {
        *version_out = header[3];
    }
    return true;
}

/* ------------------------------------------------------------ contents -- */

static void uha_contents_free(struct xx_uharc_contents *c)
{
    size_t i;
    if (!c) return;
    for (i = 0U; c->entries && i < c->count; ++i) xx_mem_free(c->entries[i].name);
    xx_mem_free(c->entries);
    xx_mem_free(c->bounds);
    xx_mem_free(c->data);
    xx_mem_free(c->status);
    xx_mem_zero(c, sizeof(*c));
    xx_mem_free(c);
}

static uint32_t uha_le24(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

/* Header of a version 4 archive. False: not readable as 0.4 (other version,
 * damaged, or the sizes do not fit the file). */
static bool uha_read_header(Abstractformat *self, struct xx_uharc_contents *c, int64_t *size_out)
{
    uint8_t raw[XX_UHARC_HEADER_SIZE], plain[0x24];
    uint32_t i;
    uint64_t total, table;
    int64_t available = xx_io_total_size(self->device) - self->base_address;
    c->header_ok = false;
    if (available < (int64_t)XX_UHARC_HEADER_SIZE || !xx_uharc_read_at(self, self->base_address, raw, sizeof(raw))) return false;
    if (raw[0] != 'U' || raw[1] != 'H' || raw[2] != 'A' || raw[3] != 4U) return false;
    for (i = 0U; i < 0x24U; ++i) plain[i] = (uint8_t)(raw[4U + i] ^ (uint8_t)(i * i + raw[0x2A]));
    if ((xx_crc32_calc(0U, plain, sizeof(plain)) & 0xFFFFU) != uha_le16(raw + 0x2A)) return false;
    c->flags1 = plain[4];
    c->flags2 = plain[5];
    c->method = plain[6];
    c->ndirs = uha_le16(plain + 7);
    c->usize = uha_le32(plain + 9);
    c->csize = uha_le32(plain + 13);
    c->nfiles = uha_le24(plain + 17);
    c->names_size = uha_le24(plain + 20);
    c->names_csize = uha_le24(plain + 23);
    c->times_csize = uha_le24(plain + 26);
    c->attr_csize = uha_le24(plain + 29);
    c->crc_a = uha_le16(plain + 32);
    c->crc_b = uha_le16(plain + 34);
    c->crc_c = uha_le16(raw + 0x28);
    table = (uint64_t)4U * c->nfiles + c->names_csize + c->times_csize + c->attr_csize;
    total = (uint64_t)XX_UHARC_HEADER_SIZE + c->csize + table;
    if (c->method > 87U || total > (uint64_t)available) return false;
    /* every file and folder has at least its length byte in the names */
    if ((uint64_t)c->nfiles + c->ndirs > c->names_size) return false;
    if (c->nfiles != 0U && c->ndirs == 0U) return false;
    if (c->method == 0U && c->csize != c->usize) return false;
    if ((c->usize == 0U) != (c->csize == 0U)) return false;
    c->header_ok = true;
    if (size_out) *size_out = (int64_t)total;
    return true;
}

typedef struct uha_password {
    uint8_t bytes[256];
    size_t size;
} uha_password;

/* The password of the operation or of the format, as bytes. */
static bool uha_get_password(const Abstractformat *self, const xx_list_s *options, uha_password *out)
{
    const xx_var *value = xx_format_resolve_extra_parameter(self, options, XX_META_ID_OPT_PASSWORD);
    const uint8_t *bytes = NULL;
    char *owned = NULL;
    size_t size = 0U;
    bool ok;
    out->size = 0U;
    if (!value) return false;
    if (value->type == XX_VAR_TYPE_BYTES || value->type == XX_VAR_TYPE_BYTES_VIEW) {
        bytes = (const uint8_t *)xx_var_get_bytes(value, &size);
    } else if (value->type == XX_VAR_TYPE_STRING || value->type == XX_VAR_TYPE_STRING_VIEW) {
        bytes = (const uint8_t *)xx_var_get_str(value);
        size = value->val.str.len;
    } else if (value->type == XX_VAR_TYPE_WSTRING || value->type == XX_VAR_TYPE_WSTRING_VIEW) {
        const wchar_t *wide = xx_var_get_wstr(value);
        owned = wide ? xx_str_unicode_to_utf8(wide) : NULL;
        bytes = (const uint8_t *)owned;
        size = owned ? xx_rt_strlen(owned) : 0U;
    }
    ok = bytes && size >= 1U && size <= 255U;
    if (ok) {
        xx_mem_copy(out->bytes, bytes, size);
        out->size = size;
    }
    if (owned) {
        xx_mem_zero(owned, xx_rt_strlen(owned));
        xx_str_free(owned);
    }
    return ok;
}

static bool uha_utf8_valid(const uint8_t *s, size_t n)
{
    size_t i = 0U;
    while (i < n) {
        uint32_t c = s[i], need, k, v;
        if (c < 0x80U) {
            ++i;
            continue;
        }
        if (c >= 0xC2U && c <= 0xDFU) need = 1U;
        else if (c >= 0xE0U && c <= 0xEFU) need = 2U;
        else if (c >= 0xF0U && c <= 0xF4U) need = 3U;
        else return false;
        if (n - i <= need) return false;
        v = c & (0x3FU >> need);
        for (k = 1U; k <= need; ++k) {
            if ((s[i + k] & 0xC0U) != 0x80U) return false;
            v = (v << 6) | (s[i + k] & 0x3FU);
        }
        if ((need == 2U && (v < 0x800U || (v >= 0xD800U && v <= 0xDFFFU))) || (need == 3U && (v < 0x10000U || v > 0x10FFFFU))) return false;
        i += need + 1U;
    }
    return true;
}

static bool uha_reserved_stem(const char *part, size_t length)
{
    char stem[5] = {0, 0, 0, 0, 0};
    size_t i;
    for (i = 0U; i < length && i < 4U && part[i] != '.'; ++i) stem[i] = (part[i] >= 'a' && part[i] <= 'z') ? (char)(part[i] - 'a' + 'A') : part[i];
    return (i == 3U && (!xx_rt_strcmp(stem, "CON") || !xx_rt_strcmp(stem, "PRN") || !xx_rt_strcmp(stem, "AUX") || !xx_rt_strcmp(stem, "NUL"))) ||
           (i == 4U && (!xx_rt_strncmp(stem, "COM", 3U) || !xx_rt_strncmp(stem, "LPT", 3U)) && stem[3] >= '1' && stem[3] <= '9');
}

/* The stored folder and name as a relative path that is safe to create:
 * no drive, no root, no "." or ".." parts, no characters Windows refuses, no
 * device names. Bytes above 0x7F are kept when the whole name is UTF-8 and
 * are taken as Latin-1 otherwise (the archive does not record its code page).
 * NULL: nothing is left of the name, or out of memory. */
static char *uha_safe_name(const uint8_t *folder, size_t folder_size, const uint8_t *name, size_t name_size)
{
    uint8_t raw[512];
    char out[1536];
    size_t n = 0U, at = 0U, used = 0U;
    bool utf8;
    char *copy;
    xx_mem_copy(raw, folder, folder_size);
    n = folder_size;
    if (name) {
        if (n && raw[n - 1U] != '\\' && raw[n - 1U] != '/') raw[n++] = '/';
        xx_mem_copy(raw + n, name, name_size);
        n += name_size;
    }
    utf8 = uha_utf8_valid(raw, n);
    if (n >= 2U && raw[1] == ':' && ((raw[0] >= 'A' && raw[0] <= 'Z') || (raw[0] >= 'a' && raw[0] <= 'z'))) at = 2U;
    while (at < n) {
        size_t end = at, start, length, i;
        while (end < n && raw[end] != '\\' && raw[end] != '/') ++end;
        length = end - at;
        if (length == 0U || (length == 1U && raw[at] == '.') || (length == 2U && raw[at] == '.' && raw[at + 1U] == '.')) {
            at = end + 1U;
            continue;
        }
        if (used) out[used++] = '/';
        start = used;
        for (i = at; i < end; ++i) {
            uint8_t ch = raw[i];
            if (ch < 0x20U || ch == 0x7FU || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') out[used++] = '_';
            else if (ch < 0x80U || utf8) out[used++] = (char)ch;
            else {
                out[used++] = (char)(0xC0U | (ch >> 6));
                out[used++] = (char)(0x80U | (ch & 0x3FU));
            }
        }
        while (used > start && (out[used - 1U] == '.' || out[used - 1U] == ' ')) --used;
        if (used == start) out[used++] = '_';
        if (uha_reserved_stem(out + start, used - start)) {
            for (i = used; i > start; --i) out[i] = out[i - 1U];
            out[start] = '_';
            ++used;
        }
        at = end + 1U;
    }
    if (used == 0U) return NULL;
    out[used] = '\0';
    if (!xx_archive_name_policy_ok(out, XX_NAME_LEGACY_WINDOWS_STEM)) return NULL;
    copy = (char *)xx_mem_alloc(used + 1U);
    if (copy) xx_mem_copy(copy, out, used + 1U);
    return copy;
}

static char *uha_fallback_name(size_t index)
{
    char text[40] = "uharc_member_";
    char digits[24];
    size_t n = 13U, k = 0U;
    char *copy;
    do {
        digits[k++] = (char)('0' + index % 10U);
        index /= 10U;
    } while (index);
    while (k) text[n++] = digits[--k];
    text[n] = '\0';
    copy = (char *)xx_mem_alloc(n + 1U);
    if (copy) xx_mem_copy(copy, text, n + 1U);
    return copy;
}

/* One table stream packed with LZW. */
static bool uha_table_lzw(const uint8_t *in, size_t in_size, uint32_t maxbits, uint8_t *out, size_t out_size)
{
    uha_lzw *z;
    uha_sink sink;
    bool ok;
    if (out_size == 0U) return true;
    z = (uha_lzw *)xx_mem_alloc(sizeof(*z));
    if (!z) return false;
    uha_lzw_init(z, in, in_size, maxbits);
    sink.buf = out;
    sink.pos = 0U;
    sink.limit = out_size;
    sink.error = NULL;
    /* a call may return early for the cancel poll; silent passes are bounded by the input */
    do {
        ok = uha_lzw_run(z, &sink, out_size);
    } while (ok && sink.pos < out_size);
    xx_mem_free(z);
    return ok;
}

/* Reads and checks the contents table. report = false keeps pd free of
 * errors (used where a missing password is not yet a failure). */
static bool uha_load_contents(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd, bool report)
{
    xx_uharc *archive = (xx_uharc *)self;
    struct xx_uharc_contents *c;
    xx_pd_struct *epd = report ? pd : NULL;
    static const char default_key[] = "UHARC Default Password";
    uha_password password;
    uint8_t *table = NULL, *names = NULL, *times = NULL, *planes = NULL;
    const uint8_t **strings = NULL;
    bool *dir_used = NULL;
    uha_entry *entries = NULL;
    uint32_t *bounds = NULL;
    uha_lzp *lzp = NULL;
    uha_sink sink;
    size_t table_size, nfiles, ndirs, i, at, count = 0U, folders = 0U;
    uint64_t limit, used, sum = 0U;
    uint32_t size = 0U;
    uint8_t *s1, *s2, *s3, *s4;
    bool ok = false;

    if (!self || (pd && xx_pd_is_stopped(pd))) return false;
    if (!self->base_info_handled && !xx_format_handle_base_info(self, pd)) return false;
    c = (struct xx_uharc_contents *)self->priv;
    if (!c || !self->is_valid) return false;
    if (c->table_ok) return true;
    if (!c->header_ok) return uha_error(epd, archive->version == 4U ? "UHARC archive header is damaged" : "UHARC version is not supported (only 0.4 archives can be read)");
    xx_mem_zero(&password, sizeof(password));
    if (c->flags1 & 0x02U) {
        if (!uha_get_password(self, options, &password)) return uha_error(epd, "UHARC archive is enciphered: a password is needed");
    } else {
        password.size = sizeof(default_key) - 1U;
        xx_mem_copy(password.bytes, default_key, password.size);
    }
    nfiles = c->nfiles;
    ndirs = c->ndirs;
    table_size = (size_t)4U * nfiles + c->names_csize + c->times_csize + c->attr_csize;
    limit = xx_archive_option_limit(self, options, XX_META_ID_OPT_MEMORY_LIMIT, XX_UHARC_DEFAULT_MEMORY);
    /* streams, their unpacked forms, the lists; the names of the entries are counted as they are made */
    used = (uint64_t)table_size + c->names_size + (uint64_t)11U * nfiles + (uint64_t)(nfiles + ndirs) * (sizeof(uha_entry) + sizeof(void *) + sizeof(uint32_t) + 1U) +
           uha_lzp_memory(19U);
    if (used > limit) {
        xx_mem_zero(&password, sizeof(password));
        return uha_error(epd, "UHARC contents table exceeds the memory limit");
    }
    if (!uha_key_block(password.bytes, password.size, c->key)) goto done;
    table = (uint8_t *)xx_mem_alloc(table_size ? table_size : 1U);
    names = (uint8_t *)xx_mem_alloc(c->names_size ? c->names_size : 1U);
    times = (uint8_t *)xx_mem_alloc(nfiles ? 4U * nfiles : 1U);
    planes = (uint8_t *)xx_mem_alloc(nfiles ? 7U * nfiles : 1U);
    strings = (const uint8_t **)xx_mem_alloc((nfiles + ndirs + 1U) * sizeof(*strings));
    dir_used = (bool *)xx_mem_calloc(ndirs + 1U, sizeof(*dir_used));
    bounds = (uint32_t *)xx_mem_alloc((nfiles + 1U) * sizeof(*bounds));
    if (!table || !names || !times || !planes || !strings || !dir_used || !bounds) goto done;
    if (table_size && !xx_uharc_read_at(self, self->base_address + (int64_t)XX_UHARC_HEADER_SIZE + (int64_t)c->csize, table, table_size)) {
        uha_error(epd, "UHARC contents table cannot be read");
        goto done;
    }
    s1 = table;
    s2 = s1 + 4U * nfiles;
    s3 = s2 + c->names_csize;
    s4 = s3 + c->times_csize;
    uha_cipher(c->key, s1, 4U * nfiles);
    uha_cipher(c->key, s2, c->names_csize);
    uha_cipher(c->key, s3, c->times_csize);
    uha_cipher(c->key, s4, c->attr_csize);
    /* names: LZP with a 2^19 window, no file boundaries */
    if (c->names_size) {
        lzp = uha_lzp_create(s2, c->names_csize, 19U, NULL, 0U);
        if (!lzp) goto done;
        sink.buf = names;
        sink.pos = 0U;
        sink.limit = c->names_size;
        sink.error = NULL;
        while (sink.pos < sink.limit) {
            size_t until = sink.limit - sink.pos > XX_UHARC_SLICE ? sink.pos + XX_UHARC_SLICE : sink.limit;
            if (pd && xx_pd_is_stopped(pd)) goto done;
            if (!uha_lzp_run(lzp, &sink, until)) break;
        }
        if (sink.pos < sink.limit) {
            uha_error(epd, (c->flags1 & 0x02U) ? "UHARC contents table cannot be read: wrong password or damaged archive" : "UHARC contents table is damaged (names)");
            goto done;
        }
    }
    if ((xx_crc32_calc(xx_crc32_calc(0U, s1, 4U * nfiles), names, c->names_size) & 0xFFFFU) != c->crc_a) {
        uha_error(epd, (c->flags1 & 0x02U) ? "UHARC contents table check failed: wrong password or damaged archive" : "UHARC contents table is damaged (checksum A)");
        goto done;
    }
    if (!uha_table_lzw(s3, c->times_csize, 10U, times, 4U * nfiles) || (xx_crc32_calc(0U, times, 4U * nfiles) & 0xFFFFU) != c->crc_b) {
        uha_error(epd, "UHARC contents table is damaged (dates and times)");
        goto done;
    }
    if (!uha_table_lzw(s4, c->attr_csize, 15U, planes, 7U * nfiles) || (xx_crc32_calc(0U, planes, 7U * nfiles) & 0xFFFFU) != c->crc_c) {
        uha_error(epd, "UHARC contents table is damaged (sizes and attributes)");
        goto done;
    }
    /* names: ndirs folder strings, then nfiles file names, each with a length byte */
    at = 0U;
    for (i = 0U; i < ndirs + nfiles; ++i) {
        if (at >= c->names_size || (size_t)names[at] > c->names_size - at - 1U) {
            uha_error(epd, "UHARC contents table is damaged (name list)");
            goto done;
        }
        strings[i] = names + at;
        at += 1U + names[at];
    }
    for (i = 0U; i < nfiles; ++i) {
        uint32_t folder = (uint32_t)planes[i] | ((uint32_t)planes[nfiles + i] << 8);
        if (folder >= ndirs) {
            uha_error(epd, "UHARC contents table is damaged (folder index)");
            goto done;
        }
        dir_used[folder] = true;
    }
    for (i = 0U; i < ndirs; ++i)
        if (!dir_used[i] && strings[i][0] != 0U) ++folders;
    entries = (uha_entry *)xx_mem_calloc(nfiles + folders + 1U, sizeof(*entries));
    if (!entries) goto done;
    for (i = 0U; i < nfiles; ++i) {
        uha_entry *e = &entries[i];
        const uint32_t folder = (uint32_t)planes[i] | ((uint32_t)planes[nfiles + i] << 8);
        const uint32_t x = (uint32_t)planes[2U * nfiles + i] | ((uint32_t)planes[3U * nfiles + i] << 8) | ((uint32_t)planes[4U * nfiles + i] << 16) |
                           ((uint32_t)planes[5U * nfiles + i] << 24);
        size -= x;
        e->size = size;
        e->start = (uint32_t)sum;
        sum += size;
        if (sum > c->usize) break;
        bounds[i] = (uint32_t)sum;
        e->crc = uha_le32(s1 + 4U * i);
        e->date = (uint16_t)uha_le16(times + 2U * i);
        e->time = (uint16_t)uha_le16(times + 2U * nfiles + 2U * i);
        e->attr = planes[6U * nfiles + i];
        e->name = uha_safe_name(strings[folder] + 1, strings[folder][0], strings[ndirs + i] + 1, strings[ndirs + i][0]);
        if (!e->name) e->name = uha_fallback_name(i);
        ++count;
        if (!e->name) goto done;
        /* a long folder name is repeated in every file of it */
        used += xx_rt_strlen(e->name) + 1U + 2U * sizeof(void *);
        if (used > limit) {
            uha_error(epd, "UHARC contents table exceeds the memory limit");
            goto done;
        }
        if ((i & 0xFFFU) == 0xFFFU && pd && xx_pd_is_stopped(pd)) goto done;
    }
    if (count != nfiles || sum != c->usize) {
        uha_error(epd, "UHARC contents table is damaged (file sizes)");
        goto done;
    }
    /* folders that hold no file appear only in the folder list */
    for (i = 0U; i < ndirs; ++i) {
        if (dir_used[i] || strings[i][0] == 0U) continue;
        entries[count].name = uha_safe_name(strings[i] + 1, strings[i][0], NULL, 0U);
        if (!entries[count].name) continue; /* nothing left of the path (for example a bare drive) */
        entries[count].folder = true;
        entries[count].attr = 0x10U;
        ++count;
    }
    c->table_memory = used - (uint64_t)table_size - c->names_size - (uint64_t)11U * nfiles - uha_lzp_memory(19U);
    c->entries = entries;
    c->count = count;
    c->bounds = bounds;
    entries = NULL;
    bounds = NULL;
    c->table_ok = true;
    self->number_of_archive_records = count;
    ok = true;
done:
    if (!ok && report && pd && !xx_pd_is_stopped(pd) && pd->last_error == 0) uha_error(pd, "UHARC contents table cannot be read (out of memory)");
    for (i = 0U; entries && i < nfiles + folders; ++i) xx_mem_free(entries[i].name); /* a NULL after a break is harmless */
    xx_mem_free(entries);
    xx_mem_free(bounds);
    uha_lzp_free(lzp);
    xx_mem_free((void *)strings);
    xx_mem_free(dir_used);
    xx_mem_free(planes);
    xx_mem_free(times);
    xx_mem_free(names);
    xx_mem_free(table);
    xx_mem_zero(&password, sizeof(password));
    if (!ok) xx_mem_zero(c->key, sizeof(c->key));
    return ok;
}

/* -------------------------------------------------------------- decode -- */

typedef struct uha_codec {
    uha_rle rle;
    uha_lzw *lzw;
    uha_lzp *lzp;
    uha_alz *alz;
    uha_ppm *ppm;
} uha_codec;

static bool uha_codec_run(uha_codec *k, uint32_t method, uha_sink *sink, size_t until)
{
    if (method == 1U) return uha_rle_run(&k->rle, sink, until);
    if (method <= 7U) return uha_lzw_run(k->lzw, sink, until);
    if (method <= 23U) return uha_lzp_run(k->lzp, sink, until);
    if (method <= 39U) return uha_ppm_run(k->ppm, sink, until);
    return uha_alz_run(k->alz, sink, until);
}

static uint64_t uha_codec_memory(uint32_t method)
{
    if (method <= 1U) return 0U;
    if (method <= 7U) return sizeof(uha_lzw);
    if (method <= 23U) return uha_lzp_memory(method - 8U + 10U);
    if (method <= 39U) return uha_ppm_memory(method - 24U + 10U);
    return uha_alz_memory((method - 40U) % 16U + 10U);
}

/* Decodes the data stream once, applies the file filters and checks every
 * file's CRC-32. True: the result (complete or not) is held in the object;
 * what each member is worth is in status[]. False: stopped, or nothing could
 * be decoded at all (the error is set). */
static bool uha_decode_stream(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    struct xx_uharc_contents *c = (struct xx_uharc_contents *)self->priv;
    const uint32_t method = c->method;
    const size_t usize = c->usize, csize = c->csize, nfiles = c->nfiles;
    uha_codec codec;
    uha_sink sink;
    uint8_t *input = NULL, *status = NULL;
    size_t capacity = 0U, i;
    uint64_t limit, need;
    const char *error = NULL;
    bool stopped = false, ready = false, grow;
    int level;

    if (c->decoded) return true;
    if (pd && xx_pd_is_stopped(pd)) return false;
    limit = xx_archive_option_limit(self, options, XX_META_ID_OPT_MEMORY_LIMIT, XX_UHARC_DEFAULT_MEMORY);
    /* Everything held at the peak of the decode: the contents table kept in the object, the member states, the
     * packed stream, the codec, and the output buffer. */
    need = c->table_memory + nfiles + 1U + (uint64_t)usize + (method ? (uint64_t)csize + uha_codec_memory(method) : 0U);
    if (need > limit || need > (uint64_t)SIZE_MAX / 2U) return uha_error(pd, "UHARC archive exceeds the memory limit");
    /* The output buffer may grow with the output (a header alone then does not make it large), but growing
     * holds the old and the new block for a moment: that is allowed only when twice the output fits the limit
     * too. Otherwise the buffer is taken once, at its final size. */
    grow = need + usize <= limit;
    xx_mem_zero(&codec, sizeof(codec));
    xx_mem_zero(&sink, sizeof(sink));
    sink.limit = usize;
    status = (uint8_t *)xx_mem_calloc(nfiles + 1U, 1U);
    if (!status) goto memory;
    if (method == 0U) {
        sink.buf = (uint8_t *)xx_mem_alloc(usize ? usize : 1U);
        if (!sink.buf) goto memory;
        if (usize && !xx_uharc_read_at(self, self->base_address + (int64_t)XX_UHARC_HEADER_SIZE, sink.buf, usize)) {
            uha_error(pd, "UHARC data stream cannot be read");
            goto fail;
        }
        if (c->flags1 & 0x02U) uha_cipher(c->key, sink.buf, usize);
        sink.pos = usize;
    } else if (usize) {
        const uint32_t bits = method <= 23U ? method - 8U + 10U : method <= 39U ? method - 24U + 10U : (method - 40U) % 16U + 10U;
        input = (uint8_t *)xx_mem_alloc(csize);
        if (!input) goto memory;
        if (!xx_uharc_read_at(self, self->base_address + (int64_t)XX_UHARC_HEADER_SIZE, input, csize)) {
            uha_error(pd, "UHARC data stream cannot be read");
            goto fail;
        }
        if (c->flags1 & 0x02U) uha_cipher(c->key, input, csize);
        if (method == 1U) {
            uha_rle_init(&codec.rle, input, csize);
        } else if (method <= 7U) {
            codec.lzw = (uha_lzw *)xx_mem_alloc(sizeof(*codec.lzw));
            if (!codec.lzw) goto memory;
            uha_lzw_init(codec.lzw, input, csize, method + 8U);
        } else if (method <= 23U) {
            codec.lzp = uha_lzp_create(input, csize, bits, c->bounds, nfiles);
            if (!codec.lzp) goto memory;
        } else if (method <= 39U) {
            if (c->flags2 & 0x40U) {
                uint32_t previous = 0U;
                for (i = 0U; i < nfiles && c->bounds[i] - previous != UHA_PPM_SPECIAL_SIZE; ++i) previous = c->bounds[i];
                if (i == nfiles) {
                    uha_error(pd, "UHARC archive is damaged (PPM table option without its file)");
                    goto fail;
                }
            }
            codec.ppm = uha_ppm_create(input, csize, bits, c->bounds, nfiles, (c->flags2 & 0x40U) != 0U);
            if (!codec.ppm) goto memory;
        } else {
            codec.alz = uha_alz_create(input, csize, bits, c->bounds, nfiles);
            if (!codec.alz) goto memory;
        }
        level = xx_pd_enter_level(pd, usize, "Decoding UHARC stream");
        while (sink.pos < usize) {
            const size_t until = usize - sink.pos > XX_UHARC_SLICE ? sink.pos + XX_UHARC_SLICE : usize;
            const size_t wanted = usize - until > UHA_STEP_MAX ? until + UHA_STEP_MAX : usize;
            if (pd && xx_pd_is_stopped(pd)) {
                stopped = true;
                break;
            }
            if (wanted > capacity) {
                size_t grown = (!grow || capacity > usize / 2U) ? usize : capacity * 2U;
                uint8_t *moved;
                if (grown < wanted) grown = wanted;
                moved = (uint8_t *)xx_mem_realloc(sink.buf, grown);
                if (!moved) {
                    xx_pd_leave_level(pd, level);
                    goto memory;
                }
                sink.buf = moved;
                capacity = grown;
            }
            if (!uha_codec_run(&codec, method, &sink, until)) {
                error = sink.error ? sink.error : "UHARC data stream is damaged";
                break;
            }
            xx_pd_set_current(pd, level, sink.pos);
        }
        xx_pd_leave_level(pd, level);
        if (stopped) goto fail;
    }
    /* per file: inverse filter, then the CRC-32 of the result */
    for (i = 0U; i < nfiles; ++i) {
        const uha_entry *e = &c->entries[i];
        uint8_t *bytes = sink.buf ? sink.buf + e->start : NULL;
        if ((uint64_t)e->start + e->size > sink.pos) {
            status[i] = UHA_MEMBER_NOT_DECODED;
            continue;
        }
        if ((i & 63U) == 0U && pd && xx_pd_is_stopped(pd)) goto fail;
        if (e->size && c->flags2 && !uha_unfilter(bytes, e->size, c->flags2)) goto memory;
        status[i] = (e->size ? xx_crc32_calc(0U, bytes, e->size) : 0U) == e->crc ? UHA_MEMBER_OK : UHA_MEMBER_BAD_CRC;
    }
    c->data = sink.buf;
    c->good = sink.pos;
    c->status = status;
    c->error = error;
    c->decoded = true;
    sink.buf = NULL;
    status = NULL;
    ready = true;
    goto fail;
memory:
    uha_error(pd, "UHARC decoder is out of memory");
fail:
    xx_mem_free(codec.lzw);
    uha_lzp_free(codec.lzp);
    uha_ppm_free(codec.ppm);
    uha_alz_free(codec.alz);
    if (input) xx_mem_zero(input, (c->flags1 & 0x02U) ? csize : 0U);
    xx_mem_free(input);
    xx_mem_free(sink.buf);
    xx_mem_free(status);
    return ready;
}

/* ----------------------------------------------------------- lifecycle -- */

void xx_uharc_init(xx_uharc *archive, xx_io_device *device, int64_t base_address)
{
    if (!archive) return;
    xx_mem_zero(archive, sizeof(*archive));
    xx_format_init(&archive->format, device, base_address);
    archive->format.endian = XX_ENDIAN_LITTLE;
    archive->format.file_type = XX_UHARC_FILE_TYPE;
    archive->format.format_type = XX_TYPE_ARCHIVE;
    archive->format.is_archive = true;
    xx_format_set_mime_type(&archive->format, "application/x-uharc");
    xx_format_set_extension(&archive->format, "uha");
    archive->format.check_is_valid = xx_uharc_check_is_valid;
    archive->format.handle_base_info = xx_uharc_handle_base_info;
    archive->format.get_format_size = xx_uharc_get_format_size;
    archive->format.get_number_of_archive_records = xx_uharc_get_number_of_archive_records;
    archive->format.create_archive_records_reading = xx_uharc_create_archive_records_reading;
    archive->format.get_current_archive_record = xx_uharc_get_current_archive_record;
    archive->format.archive_record_move_to_next = xx_uharc_archive_record_move_to_next;
    archive->format.unpack_current_archive_record = xx_uharc_unpack_current_archive_record;
    archive->format.free_archive_records_reading = xx_uharc_free_archive_records_reading;
    archive->format.destroy = xx_uharc_vtable_destroy;
}

xx_uharc *xx_uharc_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_uharc, archive, xx_uharc_init, device, base_address)

void xx_uharc_destroy(xx_uharc *archive)
{
    if (!archive) return;
    /* Not xx_format_destroy: it dispatches back through format.destroy. */
    if (archive->format.close) archive->format.close(&archive->format);
    xx_format_cleanup_extra_parameters(&archive->format);
    uha_contents_free((struct xx_uharc_contents *)archive->format.priv);
    archive->format.priv = NULL;
    archive->version = 0U;
}

void xx_uharc_free(xx_uharc *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_uharc_destroy)

static void xx_uharc_vtable_destroy(Abstractformat *self)
{
    xx_uharc_destroy((xx_uharc *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_uharc_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (pd && xx_pd_is_stopped(pd))) return false;
    return xx_uharc_probe(self, NULL);
}

bool xx_uharc_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_uharc *archive = (xx_uharc *)self;
    uint8_t version = 0U;
    int64_t size = 0;

    if (!self || (pd && xx_pd_is_stopped(pd))) return false;

    self->base_info_handled = true;
    self->is_valid = xx_uharc_probe(self, &version);
    if (!self->is_valid) {
        self->format_size = 0;
        archive->version = 0U;
        return false;
    }
    archive->version = version;
    /* Without a readable 0.4 header the archive is taken to run to the end
     * of the device; it is still identified. */
    self->format_size = xx_io_total_size(self->device) - self->base_address;
    if (!self->priv) self->priv = xx_mem_calloc(1U, sizeof(struct xx_uharc_contents));
    if (self->priv && uha_read_header(self, (struct xx_uharc_contents *)self->priv, &size)) {
        self->format_size = size;
        self->is_crypted = (((const struct xx_uharc_contents *)self->priv)->flags1 & 0x02U) != 0U;
    }
    return true;
}

int64_t xx_uharc_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_uharc_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    /* Needs the contents table, and with it the password of an enciphered
     * archive; without one the count is not known and 0 is reported. */
    if (!uha_load_contents(self, NULL, pd, false)) return 0U;
    return ((const struct xx_uharc_contents *)self->priv)->count;
}

uint8_t xx_uharc_get_version(const xx_uharc *archive)
{
    return archive ? archive->version : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool uha_set_record(Abstractformat *self, xx_archive_record_state *state)
{
    const struct xx_uharc_contents *c = ((struct xx_uharc_contents *)self->priv);
    const uha_cursor *cursor = (const uha_cursor *)state->internal_state;
    xx_archive_record *record = &state->current_record;
    const uha_entry *e;
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    state->has_record = false;
    if (!c || !cursor || cursor->at >= c->count) return false;
    e = &c->entries[cursor->at];
    /* solid: there is no packed extent of a single member; the whole stream is shown at the first one */
    record->header_offset = -1;
    record->header_size = 0;
    record->data_offset = self->base_address + (int64_t)XX_UHARC_HEADER_SIZE;
    record->compressed_size = cursor->at == 0U && !e->folder ? (int64_t)c->csize : 0;
    if (!xx_archive_record_set_original_name(record, e->name) || !xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)record->compressed_size) ||
        !xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, e->size) || !xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, c->method) ||
        !xx_archive_record_set_meta_u64(record, XX_META_ID_ATTRIBUTES, e->attr) || !xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, e->folder) ||
        !xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, (c->flags1 & 0x02U) != 0U))
        return false;
    if (!e->folder && (!xx_archive_record_set_meta_u64(record, XX_META_ID_CRC32, e->crc) || !xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_DATE, e->date) ||
                       !xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_TIME, e->time)))
        return false;
    state->has_record = true;
    return true;
}

xx_archive_record_state *xx_uharc_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_archive_record_state *state;
    uha_cursor *cursor;
    if (!self || !self->device || !uha_load_contents(self, options, pd, true)) return NULL;
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    cursor = (uha_cursor *)xx_mem_calloc(1U, sizeof(*cursor));
    if (!state || !cursor) {
        xx_mem_free(state);
        xx_mem_free(cursor);
        return NULL;
    }
    xx_archive_record_state_init(state, self);
    state->internal_state = cursor;
    state->free_internal = xx_mem_free;
    state->total_records = (int64_t)((struct xx_uharc_contents *)self->priv)->count;
    state->current_index = 0;
    if (!xx_format_append_options(&state->options, options) || (state->total_records != 0 && !uha_set_record(self, state))) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    return state;
}

const xx_archive_record *xx_uharc_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_uharc_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    uha_cursor *cursor;
    if (!self || !state || state->format != self || !state->has_record || !state->internal_state || (pd && xx_pd_is_stopped(pd))) return false;
    cursor = (uha_cursor *)state->internal_state;
    ++cursor->at;
    if (!uha_set_record(self, state)) return false;
    ++state->current_index;
    return true;
}

static char *uha_target_path(const xx_archive_record_state *state, const char *name, bool *wanted)
{
    const xx_var *option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    const char *base = NULL;
    char *owned = NULL, *path;
    *wanted = option != NULL;
    if (!option) return NULL;
    if (option->type == XX_VAR_TYPE_STRING || option->type == XX_VAR_TYPE_STRING_VIEW) base = xx_var_get_str(option);
    else if (option->type == XX_VAR_TYPE_WSTRING || option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned = xx_str_unicode_to_utf8(xx_var_get_wstr(option));
        base = owned;
    }
    path = base ? xx_str_concat3(base, "/", name) : NULL;
    xx_str_free(owned);
    return path;
}

static bool uha_force(const xx_archive_record_state *state)
{
    const xx_var *option = xx_format_find_option(&state->options, XX_META_ID_OPT_FORCE);
    return option && option->type == XX_VAR_TYPE_BOOL && xx_var_get_bool(option);
}

/* Test (no unpack path) or extraction of the current member. */
bool xx_uharc_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    struct xx_uharc_contents *c;
    const uha_cursor *cursor;
    const uha_entry *e;
    xx_io_device *memory;
    char *path;
    size_t available;
    bool wanted = false, good, result = false;

    if (!self || !state || state->format != self || !state->has_record || !state->internal_state || (pd && xx_pd_is_stopped(pd))) return false;
    c = ((struct xx_uharc_contents *)self->priv);
    cursor = (const uha_cursor *)state->internal_state;
    if (!c || !c->table_ok || cursor->at >= c->count) return false;
    e = &c->entries[cursor->at];
    if (e->folder) {
        path = uha_target_path(state, e->name, &wanted);
        result = !wanted || (path && xx_store_create_dirs_a(path, true));
        xx_str_free(path);
        return result;
    }
    if (!uha_decode_stream(self, &state->options, pd)) return false;
    good = c->status[cursor->at] == UHA_MEMBER_OK;
    if (!good) {
        if (c->status[cursor->at] == UHA_MEMBER_BAD_CRC) uha_error(pd, c->error ? c->error : "UHARC member CRC-32 mismatch (damaged archive)");
        else uha_error(pd, c->error ? c->error : "UHARC data stream is damaged");
        if (!uha_force(state)) return false;
    }
    path = uha_target_path(state, e->name, &wanted);
    if (!wanted) return good;
    /* with the force option the decoded part of a damaged member is written, and the member still fails */
    available = e->start >= c->good ? 0U : (c->good - e->start < e->size ? c->good - e->start : e->size);
    if (!good && available == 0U) {
        xx_str_free(path);
        return false;
    }
    memory = xx_io_mem_open_ro(c->data ? c->data : (const uint8_t *)"", c->good);
    if (path && memory && xx_store_create_dirs_a(path, false) && xx_store_unpack_device_to_file(memory, (int64_t)e->start, (int64_t)available, path, pd)) {
        /* read-only, hidden, system, archive. A file without any of them is stored as 0x80; the store layer has
         * no way to clear the archive bit a new file gets, so such a file keeps it. */
        (void)xx_store_apply_dos_time_and_attrs_a(path, e->date, e->time, (uint32_t)(e->attr & 0x27U));
        result = good;
    }
    if (memory) xx_io_close(memory);
    xx_str_free(path);
    return result;
}

void xx_uharc_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
