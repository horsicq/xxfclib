/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Self-extractors containing ZIP records or a bounded SoftPaq stored table.
 * INFTool, WinImage, ZeroG and SoftPaq program code is never executed.
 */
#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_names.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/sfx_localzip/xx_sfx_localzip.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef SFX_LOCALZIP
#define XX_SFX_LOCALZIP_FILE_TYPE XX_FILE_TYPE_SFX_LOCALZIP
#else
#define XX_SFX_LOCALZIP_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

/* The table-fits-in-the-file check is what actually bounds the allocation. */
#define XX_SFX_LOCALZIP_MAX_SLOTS 1000000U

typedef struct xx_sfx_localzip_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t packed_size;
    uint64_t unpacked_size;
    uint32_t crc32;
    uint32_t method;
    bool has_crc;
    bool is_folder;
} xx_sfx_localzip_member;

typedef struct xx_sfx_localzip_stream_s {
    xx_sfx_localzip_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_sfx_localzip_stream;

static void xx_sfx_localzip_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_sfx_localzip_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_sfx_localzip_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_sfx_localzip_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_sfx_localzip_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_sfx_localzip_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_sfx_localzip_add(xx_sfx_localzip_stream *stream, const xx_sfx_localzip_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_sfx_localzip_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_sfx_localzip_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* Slots carry no names; they are filed under a zero-padded index, the width
 * taken from the slot count the way the reference reader's listing does it. */
static XXFC_MAYBE_UNUSED char *xx_sfx_localzip_slot_name(uint32_t index, uint32_t width)
{
    char text[32];
    size_t length = 0U;
    uint32_t scale = 1U;
    uint32_t digits = 1U;

    while (digits < width && scale <= 100000000U) {
        scale *= 10U;
        ++digits;
    }
    while (index / scale >= 10U && scale <= 100000000U) scale *= 10U;
    for (; scale != 0U; scale /= 10U) {
        text[length++] = (char)('0' + ((index / scale) % 10U));
    }
    text[length++] = '.';
    text[length++] = 'b';
    text[length++] = 'i';
    text[length++] = 'n';
    text[length] = 0;
    return xx_str_dup(text);
}

static XXFC_MAYBE_UNUSED uint32_t xx_sfx_localzip_digits(uint32_t value)
{
    uint32_t digits = 1U;

    while (value >= 10U) {
        value /= 10U;
        ++digits;
    }
    return digits;
}

static bool xx_sfx_localzip_has(const uint8_t *p, size_t size, const char *word, size_t len)
{
    size_t i;
    if (len > size) return false;
    for (i = 0U; i <= size - len; ++i)
        if (!xx_rt_memcmp(p + i, word, len)) return true;
    return false;
}

static bool xx_sfx_localzip_decode(Abstractformat *self, const xx_sfx_localzip_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *compressed = NULL, *plain = NULL;
    size_t psize, usize, written = 0U;
    bool ok;
    if (!self || !member || !out || !out_size || member->packed_size < 0 || member->unpacked_size > 256U * 1024U * 1024U || member->packed_size > 256 * 1024 * 1024 ||
        (pd && xx_pd_is_stopped(pd)))
        return false;
    psize = (size_t)member->packed_size;
    usize = (size_t)member->unpacked_size;
    compressed = (uint8_t *)xx_mem_alloc(psize ? psize : 1U);
    plain = (uint8_t *)xx_mem_alloc(usize ? usize : 1U);
    if (!compressed || !plain || (psize && !xx_sfx_localzip_read_at(self, member->data_offset, compressed, psize))) goto bad;
    if (member->method == 0U) {
        if (psize != usize) goto bad;
        if (usize) xx_mem_copy(plain, compressed, usize);
        written = usize;
    } else if (member->method == 8U) {
        if (!xx_deflate_decompress_memory(compressed, psize, plain, usize, &written, false)) goto bad;
    } else goto bad;
    ok = written == usize && (!member->has_crc || xx_crc32_calc(0, plain, usize) == member->crc32);
    if (!ok) goto bad;
    xx_mem_free(compressed);
    *out = plain;
    *out_size = usize;
    return true;
bad:
    if (compressed) xx_mem_free(compressed);
    if (plain) xx_mem_free(plain);
    return false;
}

/* ZIP executables may put the archive after a PE stub.  The central
 * directory's local offsets are relative to the first ZIP byte. */
static bool xx_sfx_localzip_parse_central(Abstractformat *self, const uint8_t *data, size_t n, xx_sfx_localzip_stream *stream, xx_pd_struct *pd)
{
    size_t search, eocd = SIZE_MAX, central, cursor, base, end;
    uint16_t count, i;
    uint32_t central_size, declared_offset;
    if (n < 22U || !stream) return false;
    search = n > 65557U ? n - 65557U : 0U;
    for (cursor = n - 22U;; --cursor) {
        if (!xx_rt_memcmp(data + cursor, "PK\x05\x06", 4U) && xx_data_get_u16(data + cursor + 4U, 2, 0, false) == 0U &&
            xx_data_get_u16(data + cursor + 6U, 2, 0, false) == 0U &&
            xx_data_get_u16(data + cursor + 8U, 2, 0, false) == xx_data_get_u16(data + cursor + 10U, 2, 0, false) &&
            (size_t)xx_data_get_u16(data + cursor + 20U, 2, 0, false) <= n - cursor - 22U) {
            eocd = cursor;
            break;
        }
        if (cursor == search) break;
    }
    if (eocd == SIZE_MAX) return false;
    count = xx_data_get_u16(data + eocd + 10U, 2, 0, false);
    central_size = xx_data_get_u32(data + eocd + 12U, 4, 0, false);
    declared_offset = xx_data_get_u32(data + eocd + 16U, 4, 0, false);
    if (!count || count > 4096U || central_size > eocd || declared_offset > eocd - central_size) return false;
    central = eocd - (size_t)central_size;
    base = central - (size_t)declared_offset;
    cursor = central;
    end = eocd;
    for (i = 0U; i < count; ++i) {
        uint16_t flags, method, name_len, extra_len, comment_len;
        uint16_t local_name_len, local_extra_len;
        uint32_t packed, plain, crc, relative;
        size_t local, payload, record_size;
        xx_sfx_localzip_member member;
        if ((pd && xx_pd_is_stopped(pd)) || cursor > end || end - cursor < 46U || xx_rt_memcmp(data + cursor, "PK\x01\x02", 4U)) return false;
        flags = xx_data_get_u16(data + cursor + 8U, 2, 0, false);
        method = xx_data_get_u16(data + cursor + 10U, 2, 0, false);
        crc = xx_data_get_u32(data + cursor + 16U, 4, 0, false);
        packed = xx_data_get_u32(data + cursor + 20U, 4, 0, false);
        plain = xx_data_get_u32(data + cursor + 24U, 4, 0, false);
        name_len = xx_data_get_u16(data + cursor + 28U, 2, 0, false);
        extra_len = xx_data_get_u16(data + cursor + 30U, 2, 0, false);
        comment_len = xx_data_get_u16(data + cursor + 32U, 2, 0, false);
        relative = xx_data_get_u32(data + cursor + 42U, 4, 0, false);
        record_size = 46U + (size_t)name_len + (size_t)extra_len + (size_t)comment_len;
        if ((flags & 1U) || (method != 0U && method != 8U) || !name_len || name_len > 4096U || record_size > end - cursor || (size_t)relative > central - base)
            return false;
        local = base + (size_t)relative;
        if (local > central || central - local < 30U || xx_rt_memcmp(data + local, "PK\x03\x04", 4U) || xx_data_get_u16(data + local + 8U, 2, 0, false) != method)
            return false;
        local_name_len = xx_data_get_u16(data + local + 26U, 2, 0, false);
        local_extra_len = xx_data_get_u16(data + local + 28U, 2, 0, false);
        if ((size_t)local_name_len + (size_t)local_extra_len > central - local - 30U || local_name_len != name_len ||
            xx_rt_memcmp(data + local + 30U, data + cursor + 46U, name_len))
            return false;
        payload = local + 30U + (size_t)local_name_len + (size_t)local_extra_len;
        if (packed > central - payload || plain > 256U * 1024U * 1024U) return false;
        xx_mem_zero(&member, sizeof(member));
        member.name = xx_sfx_localzip_make_name(data + cursor + 46U, name_len, true);
        if (!member.name || !xx_sfx_localzip_path_safe(member.name)) {
            xx_str_free(member.name);
            return false;
        }
        member.header_offset = self->base_address + (int64_t)local;
        member.header_size = (int64_t)(payload - local);
        member.data_offset = self->base_address + (int64_t)payload;
        member.packed_size = (int64_t)packed;
        member.unpacked_size = (uint64_t)plain;
        member.method = method;
        member.crc32 = crc;
        member.has_crc = true;
        if (!xx_sfx_localzip_add(stream, &member)) {
            xx_str_free(member.name);
            return false;
        }
        cursor += record_size;
    }
    return cursor == end;
}

/* SoftPaq's !3PS table names three stored records by absolute file offsets.
 * Each record starts with an 8-bit filename length and then raw bytes. */
static bool xx_sfx_localzip_parse_softpaq(Abstractformat *self, const uint8_t *data, size_t n, xx_sfx_localzip_stream *stream)
{
    size_t marker, i;
    uint32_t offsets[3], lengths[3];
    for (marker = 0U; marker + 40U <= n && marker < 131072U; ++marker)
        if (!xx_rt_memcmp(data + marker, "!3PS", 4U)) break;
    if (marker + 40U > n || marker >= 131072U) return false;
    offsets[0] = xx_data_get_u32(data + marker + 12U, 4, 0, false);
    offsets[1] = xx_data_get_u32(data + marker + 28U, 4, 0, false);
    offsets[2] = xx_data_get_u32(data + marker + 36U, 4, 0, false);
    lengths[0] = xx_data_get_u32(data + marker + 8U, 4, 0, false);
    lengths[1] = xx_data_get_u32(data + marker + 24U, 4, 0, false);
    lengths[2] = xx_data_get_u32(data + marker + 32U, 4, 0, false);
    if (offsets[0] < marker + 40U || offsets[0] > n || lengths[0] > n - offsets[0] || offsets[1] != offsets[0] + lengths[0] || lengths[1] > n - offsets[1] ||
        offsets[2] != offsets[1] + lengths[1] || lengths[2] != n - offsets[2])
        return false;
    for (i = 0U; i < 3U; ++i) {
        uint8_t name_len;
        xx_sfx_localzip_member member;
        size_t payload;
        if (!lengths[i] || offsets[i] >= n) return false;
        name_len = data[offsets[i]];
        if (!name_len || name_len > 128U || (uint32_t)name_len + 1U >= lengths[i]) return false;
        payload = (size_t)offsets[i] + 1U + (size_t)name_len;
        xx_mem_zero(&member, sizeof(member));
        member.name = xx_sfx_localzip_make_name(data + offsets[i] + 1U, name_len, false);
        if (!member.name || !xx_sfx_localzip_path_safe(member.name)) {
            xx_str_free(member.name);
            return false;
        }
        member.header_offset = self->base_address + (int64_t)offsets[i];
        member.header_size = (int64_t)(1U + name_len);
        member.data_offset = self->base_address + (int64_t)payload;
        member.packed_size = (int64_t)(lengths[i] - 1U - name_len);
        member.unpacked_size = (uint64_t)member.packed_size;
        member.method = 0U;
        if (!xx_sfx_localzip_add(stream, &member)) {
            xx_str_free(member.name);
            return false;
        }
    }
    return true;
}

static xx_sfx_localzip_stream *xx_sfx_localzip_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_sfx_localzip_stream *stream = NULL;
    uint8_t *data = NULL;
    int64_t total, span;
    size_t at, n, selected = 0U, good = 0U, chain_end = 0U;
    bool is_inftool, is_winimage, is_zerog, is_softpaq;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < 1000 || span > 32 * 1024 * 1024 || (uint64_t)span > SIZE_MAX) return NULL;
    n = (size_t)span;
    data = (uint8_t *)xx_mem_alloc(n);
    if (!data || !xx_sfx_localzip_read_at(self, self->base_address, data, n) || data[0] != 'M' || data[1] != 'Z') goto fail;
    is_inftool = xx_sfx_localzip_has(data, n < 131072U ? n : 131072U, "Error reading archive.", 22U);
    is_winimage = xx_sfx_localzip_has(data, n < 131072U ? n : 131072U, "WinImage", 8U);
    is_zerog = xx_sfx_localzip_has(data, n < 131072U ? n : 131072U, "InstallAnywhere", 15U) ||
               /* Some UPX stubs omit the product banner.  These three distinctive
                * InstallAnywhere paths occur in their complete ZIP directory;
                * parse_central still proves every local header and member range. */
               (xx_sfx_localzip_has(data, n, "InstallerData/IAClasses.zip", sizeof("InstallerData/IAClasses.zip") - 1U) &&
                xx_sfx_localzip_has(data, n, "InstallerData/Execute.zip", sizeof("InstallerData/Execute.zip") - 1U) &&
                xx_sfx_localzip_has(data, n, "Windows/resource/ZGWin32LaunchHelper.exe", sizeof("Windows/resource/ZGWin32LaunchHelper.exe") - 1U));
    is_softpaq = xx_sfx_localzip_has(data, n < 131072U ? n : 131072U, "!3PS", 4U);
    if (!is_inftool && !is_winimage && !is_zerog && !is_softpaq) goto fail;
    stream = (xx_sfx_localzip_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!stream) goto fail;
    if (is_softpaq) {
        if (!xx_sfx_localzip_parse_softpaq(self, data, n, stream)) goto fail;
        stream->archive_size = span;
        xx_mem_free(data);
        return stream;
    }
    if (is_zerog) {
        if (!xx_sfx_localzip_parse_central(self, data, n, stream, pd)) goto fail;
        stream->archive_size = span;
        xx_mem_free(data);
        return stream;
    }
    for (at = 0U; at + 30U <= n; ++at) {
        uint16_t version, flags, method, name_len, extra_len;
        uint32_t packed, plain, crc;
        size_t payload;
        xx_sfx_localzip_member member;
        uint8_t *decoded = NULL;
        size_t decoded_size = 0U;
        if ((pd && xx_pd_is_stopped(pd))) goto fail;
        if (xx_rt_memcmp(data + at, "PK\x03\x04", 4U)) continue;
        version = xx_data_get_u16(data + at + 4U, 2, 0, false);
        flags = xx_data_get_u16(data + at + 6U, 2, 0, false);
        method = xx_data_get_u16(data + at + 8U, 2, 0, false);
        crc = xx_data_get_u32(data + at + 14U, 4, 0, false);
        packed = xx_data_get_u32(data + at + 18U, 4, 0, false);
        plain = xx_data_get_u32(data + at + 22U, 4, 0, false);
        name_len = xx_data_get_u16(data + at + 26U, 2, 0, false);
        extra_len = xx_data_get_u16(data + at + 28U, 2, 0, false);
        if (version < 10U || version > 45U || flags & 9U || (method != 0U && method != 8U) || !name_len || name_len > 4096U ||
            (size_t)name_len + (size_t)extra_len > n - at - 30U)
            continue;
        payload = at + 30U + (size_t)name_len + (size_t)extra_len;
        if (packed > n - payload || plain > 256U * 1024U * 1024U) continue;
        xx_mem_zero(&member, sizeof(member));
        member.name = xx_sfx_localzip_make_name(data + at + 30U, name_len, true);
        if (!member.name || !xx_sfx_localzip_path_safe(member.name)) {
            xx_str_free(member.name);
            goto fail;
        }
        member.header_offset = self->base_address + (int64_t)at;
        member.header_size = (int64_t)(payload - at);
        member.data_offset = self->base_address + (int64_t)payload;
        member.packed_size = (int64_t)packed;
        member.unpacked_size = (uint64_t)plain;
        member.method = method;
        member.crc32 = crc;
        member.has_crc = true;
        if (!xx_sfx_localzip_decode(self, &member, &decoded, &decoded_size, pd)) {
            size_t end = payload + (size_t)packed;
            /* A header that only looks like one inside other data, or a damaged member? A member of the chain starts where
             * the one before it ends or ends where a ZIP header starts: keep it listed, so that its extraction fails
             * instead of the file missing without a word. At least one member must decode (below): a file this reader
             * cannot unpack at all is left to the other readers. */
            if ((pd && xx_pd_is_stopped(pd)) || !((selected && at == chain_end) ||
                (n - end >= 4U && (!xx_rt_memcmp(data + end, "PK\x03\x04", 4U) || !xx_rt_memcmp(data + end, "PK\x01\x02", 4U))))) {
                xx_str_free(member.name);
                continue;
            }
        } else {
            good++;
        }
        xx_mem_free(decoded);
        if (!xx_sfx_localzip_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        selected++;
        chain_end = payload + (size_t)packed;
        at = chain_end - 1U;
    }
    /* A damaged member of the chain counts as a member here: one of two being damaged must not hide the archive. */
    if (!good || (is_inftool && selected < 2U)) goto fail;
    stream->archive_size = span;
    xx_mem_free(data);
    return stream;
fail:
    if (data) xx_mem_free(data);
    xx_sfx_localzip_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_sfx_localzip_init(xx_sfx_localzip *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_SFX_LOCALZIP_FILE_TYPE,
    "application/x-sfx-localzip", "exe", xx_sfx_localzip, archive->format.destroy = xx_sfx_localzip_vtable_destroy;)

xx_sfx_localzip *xx_sfx_localzip_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_sfx_localzip, archive, xx_sfx_localzip_init, device, base_address)

void xx_sfx_localzip_destroy(xx_sfx_localzip *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_sfx_localzip_free(xx_sfx_localzip *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_sfx_localzip_destroy)

static void xx_sfx_localzip_vtable_destroy(Abstractformat *self)
{
    xx_sfx_localzip_destroy((xx_sfx_localzip *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_sfx_localzip_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_sfx_localzip_stream, xx_sfx_localzip_parse, xx_sfx_localzip_stream_free)
}

bool xx_sfx_localzip_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_sfx_localzip, xx_sfx_localzip_stream, xx_sfx_localzip_parse, xx_sfx_localzip_stream_free)
}

int64_t xx_sfx_localzip_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_sfx_localzip_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_sfx_localzip *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_sfx_localzip_set_record(xx_archive_record *record, const xx_sfx_localzip_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->packed_size,
        member->unpacked_size,
        member->method,
        0U, member->crc32, member->is_folder, member->has_crc
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_CRC);
}

xx_archive_record_state *xx_sfx_localzip_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_sfx_localzip_stream, xx_sfx_localzip_parse, xx_sfx_localzip_stream_free, xx_sfx_localzip_set_record)
}

const xx_archive_record *xx_sfx_localzip_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_sfx_localzip_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_sfx_localzip_stream, xx_sfx_localzip_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_sfx_localzip_unpack, xx_sfx_localzip_stream, xx_sfx_localzip_member, xx_sfx_localzip_decode, xx_sfx_localzip_path_safe)
bool xx_sfx_localzip_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_sfx_localzip_unpack_ops, pd);
}

void xx_sfx_localzip_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
