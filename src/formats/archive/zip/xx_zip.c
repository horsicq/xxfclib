/* Copyright (c) 2026 hors<horsicq@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "xxfclib/codepages/xx_codepage.h"
#include "xx_zip_private.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/zip/xx_zip.h"
#include "../../common/xx_format_options.h"
#include "../../common/xx_utf8_validation.h"
#include "xx_zip_defs.h"
#include "xx_zip_legacy_encoder.h"
#include "xxfclib/io/xx_io.h"
#include "../../../io/xx_io_policy.h"
#include "xxfclib/global/xx_global.h"

/* Reserved device names and OS entropy live behind the io platform layer. */
#include "../../../io/platforms/xx_io_platform.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/sha/xx_sha.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/dcl/xx_dcl.h"
#include "xxfclib/algo/bzip2/xx_bzip2.h"
#include "xxfclib/algo/lzma/xx_lzma.h"
#include "xxfclib/algo/ppmd7/xx_ppmd7.h"
#include "xxfclib/algo/ppmd8/xx_ppmd8.h"
#include "xxfclib/algo/shrink/xx_shrink.h"
#include "xxfclib/algo/reduce/xx_reduce.h"
#include "xxfclib/algo/implode/xx_implode.h"
#include "xxfclib/algo/zstd/xx_zstd.h"
#include "xxfclib/formats/archive/xz/xx_xz.h"
#include "xxfclib/algo/zipcrypto/xx_zipcrypto.h"
#include "xxfclib/algo/aes_winzip/xx_aes_winzip.h"
#include "xxfclib/algo/cmpsc/xx_cmpsc.h"
#if !defined(XXFC_PROFILE_DIE_ENGINE)
#include "xxfclib/algo/packmp3/xx_packmp3.h"
#include "xxfclib/algo/wavpack/xx_wavpack.h"
#include "xxfclib/algo/winzipjpeg/xx_winzipjpeg.h"
#endif
#include "../../xx_archive_salvage.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define XX_ZIP_LZMA2_VERSION 0x0409U
#define XX_ZIP_LZMA2_HEADER_SIZE 5U
#define XX_ZIP_LZMA2_MAX_PROP 40U
/* ':' names a drive or a file's stream on Windows; elsewhere it is an
 * ordinary character of a member name ("9:00-notes.txt", "a:b"). */
#ifdef _WIN32
#define XX_ZIP_COLON_RESERVED true
#else
#define XX_ZIP_COLON_RESERVED false
#endif

/* Forward declaration of vtable callbacks */
static void xx_zip_vtable_destroy(Abstractformat *self);
static bool xx_zip_read_exact_at(xx_io_device *device, int64_t offset, void *buffer, size_t size);
static bool xx_zip_unpack_reference_to_device(Abstractformat *format, const xx_archive_record_state *state, const xx_archive_record *record, const uint8_t *digest,
                                              xx_io_device *destination, xx_pd_struct *pd);

/* ZIP filenames without the UTF-8 flag use the original DOS code page. */
static wchar_t *xx_zip_cp437_to_unicode(const char *name, size_t length)
{
    wchar_t *wide;
    size_t i;
    if (!name || length > (SIZE_MAX / sizeof(wchar_t)) - 1U) return NULL;
    wide = (wchar_t *)xx_mem_alloc((length + 1U) * sizeof(wchar_t));
    if (!wide) return NULL;
    for (i = 0; i < length; ++i) {
        unsigned char byte = (unsigned char)name[i];
        wide[i] = (wchar_t)(byte < 0x80U ? byte : xx_codepage_decode_byte(xx_codepage_by_number(437), (unsigned char)(byte), 0xfffd));
    }
    wide[length] = L'\0';
    return wide;
}

void xx_zip_init(xx_zip *zip, xx_io_device *dev, int64_t base_address)
{
    if (!zip) {
        return;
    }
    xx_mem_zero(zip, sizeof(xx_zip));

    /* Initialize base Abstractformat */
    xx_format_init(&zip->format, dev, base_address);

    /* Setup default ZIP format attributes */
    zip->format.endian = XX_ENDIAN_LITTLE;
    zip->format.file_type = XX_FILE_TYPE_ZIP;
    zip->format.handle_type = XX_FILE_TYPE_ZIP;
    zip->format.format_type = XX_TYPE_ARCHIVE;
    zip->format.is_archive = true;
    zip->format.is_executable = false;
    xx_format_set_mime_type(&zip->format, "application/zip");
    xx_format_set_extension(&zip->format, "zip");

    /* Setup vtable callbacks */
    zip->format.check_is_valid = xx_zip_check_is_valid;
    zip->format.handle_split_format = xx_zip_handle_split_format;
    zip->format.handle_base_info = xx_zip_handle_base_info;
    zip->format.get_format_size = xx_zip_get_format_size;
    zip->format.get_number_of_archive_records = xx_zip_get_number_of_archive_records;
    zip->format.create_archive_records_reading = xx_zip_create_archive_records_reading;
    zip->format.get_current_archive_record = xx_zip_get_current_archive_record;
    zip->format.unpack_current_archive_record = xx_zip_unpack_current_archive_record;
    zip->format.archive_record_move_to_next = xx_zip_archive_record_move_to_next;
    zip->format.free_archive_records_reading = xx_zip_free_archive_records_reading;
#if !defined(XXFC_PROFILE_APK_EMUL) && (!defined(XXFC_ARCHIVE_WRITE_TAR_ONLY) || !XXFC_ARCHIVE_WRITE_TAR_ONLY)
    zip->format.create_archive_records_writing = xx_zip_create_archive_records_writing;
    zip->format.pack_archive_record = xx_zip_pack_archive_record;
    zip->format.finalize_archive_records_writing = xx_zip_finalize_archive_records_writing;
    zip->format.free_archive_records_writing = xx_zip_free_archive_records_writing;
#endif
    zip->format.destroy = xx_zip_vtable_destroy;

    zip->is_zip64 = false;
    zip->number_of_records = 0;
    zip->cd_offset = -1;
    zip->cd_size = 0;
    zip->eocd_offset = -1;
    zip->zip64_eocd_offset = -1;
    zip->comment[0] = '\0';
    zip->lhdr_cache_offset = -1;
    zip->lhdr_cache_size = 0;
    zip->lhdr_cache = NULL;
    zip->cd_cache = NULL;
    zip->unpack_dir_cache = NULL;
    zip->zc_dictionary_enabled = true;
    zip->zc_tried = false;
    zip->zc_have = false;
    zip->zc_index = 0;
    zip->zc_key0 = 0;
    zip->zc_key1 = 0;
    zip->zc_key2 = 0;
}

xx_zip *xx_zip_create(xx_io_device *dev, int64_t base_address)
{
    xx_zip *zip = (xx_zip *)xx_mem_alloc(sizeof(xx_zip));
    if (!zip) {
        return NULL;
    }
    xx_zip_init(zip, dev, base_address);
    return zip;
}

void xx_zip_destroy(xx_zip *zip)
{
    xx_zip_cleanup_analysis(zip);
    if (!zip) {
        return;
    }
    if (zip->lhdr_cache) {
        xx_mem_free(zip->lhdr_cache);
        zip->lhdr_cache = NULL;
    }
    if (zip->cd_cache) {
        xx_mem_free(zip->cd_cache);
        zip->cd_cache = NULL;
    }
    xx_mem_free(zip->unpack_dir_cache);
    zip->unpack_dir_cache = NULL;
    xx_mem_free(zip->format.priv); /* the local run found last (xx_zip_run) */
    zip->format.priv = NULL;
    if (zip->format.close) {
        zip->format.close(&zip->format);
    }
    xx_format_cleanup_extra_parameters(&zip->format);
}

static void xx_zip_vtable_destroy(Abstractformat *self)
{
    if (self) {
        xx_zip *zip = (xx_zip *)self;
        xx_zip_destroy(zip);
    }
}

void xx_zip_free(xx_zip *zip)
{
    if (!zip) {
        return;
    }
    xx_zip_destroy(zip);
    xx_mem_free(zip);
}

static uint16_t xx_zip_split_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t xx_zip_split_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t xx_zip_split_u64(const uint8_t *p)
{
    return xx_zip_split_u32(p) | ((uint64_t)xx_zip_split_u32(p + 4) << 32);
}

static bool xx_zip_split_read_sized(xx_io_device *device, int64_t offset, void *buffer, size_t size, size_t capacity)
{
    size_t done = 0;
    int64_t total = xx_io_total_size(device);
    if (offset < 0 || total < offset || (uint64_t)size > (uint64_t)(total - offset) || xx_io_seek64(device, offset, SEEK_SET) != 0) return false;
    while (done < size) {
        size_t request = size - done < capacity ? size - done : capacity;
        ssize_t count;
        if (request > (SIZE_MAX >> 1U)) request = SIZE_MAX >> 1U;
        count = xx_io_read(device, (uint8_t *)buffer + done, request);
        if (count <= 0 || (size_t)count > request) return false;
        done += (size_t)count;
    }
    return true;
}

static bool xx_zip_split_read(xx_io_device *device, int64_t offset, void *buffer, size_t size)
{
    return xx_zip_split_read_sized(device, offset, buffer, size, xx_get_file_buffer_size());
}

/* EOCD candidates must include their complete comment. For multi-volume input
 * also require exact EOF, so a stray appended disk cannot become an overlay. */
static int64_t xx_zip_find_tail_record(xx_io_device *device, bool exact_end, int mode)
{
    uint8_t *buffer;
    int64_t total = xx_io_total_size(device), result = -1;
    size_t size, done = 0, capacity = xx_get_file_buffer_size();
    uint32_t signature = 0;
    int64_t fallback = -1;
    if (total < 22) return -1;
    size = total > 65557 ? 65557 : (size_t)total;
    if (capacity > size) capacity = size;
    buffer = (uint8_t *)xx_mem_alloc(capacity);
    if (!buffer) return -1;
    /* Scan the same complete comment-search range. The latest valid candidate
     * is the first one the former backwards scan would have accepted. */
    while (done < size) {
        size_t chunk = size - done < capacity ? size - done : capacity, i;
        if (!xx_zip_split_read_sized(device, total - (int64_t)size + (int64_t)done, buffer, chunk, capacity)) {
            result = -1;
            break;
        }
        for (i = 0; i < chunk; ++i) {
            signature = (signature >> 8) | ((uint32_t)buffer[i] << 24);
            if (done + i >= 3 && signature == XX_ZIP_EOCD_SIGNATURE) {
                size_t at = done + i - 3;
                uint8_t header[22]; /* Complete fixed EOCD protocol frame. */
                if (mode == 0) {
                    result = total - (int64_t)size + (int64_t)at;
                    continue;
                }
                if (at <= size - sizeof(header)) {
                    size_t end;
                    if (!xx_zip_split_read_sized(device, total - (int64_t)size + (int64_t)at, header, sizeof(header), capacity)) {
                        xx_mem_free(buffer);
                        return -1;
                    }
                    end = at + sizeof(header) + xx_zip_split_u16(header + 20);
                    fallback = total - (int64_t)size + (int64_t)at;
                    if (end <= size && (!exact_end || end == size)) result = total - (int64_t)size + (int64_t)at;
                }
            }
        }
        done += chunk;
    }
    xx_mem_free(buffer);
    if (result < 0 && done == size && mode == 1) result = fallback;
    return result;
}

static int64_t xx_zip_split_find_eocd(xx_io_device *device, bool exact_end)
{
    return xx_zip_find_tail_record(device, exact_end, 2);
}

static bool xx_zip_disk_offset(xx_zip *zip, uint32_t disk, uint64_t relative, uint64_t header_size, int64_t *absolute)
{
    xx_io_volume volume;
    int64_t start;
    if (!zip->is_split) {
        int64_t total = xx_io_total_size(zip->format.device);
        if (disk || total < 0 || relative > (uint64_t)total || header_size > (uint64_t)total - relative) return false;
        *absolute = (int64_t)relative;
        return true;
    }
    if (disk >= zip->split_disk_count) return false;
    if (!xx_io_multivolume_get_volume(zip->format.device, disk, &volume, &start)) {
        /* The optional PK00 marker may occur in an otherwise ordinary file. */
        if (disk || zip->split_disk_count != 1 || xx_io_multivolume_count(zip->format.device) != 0) return false;
        start = 0;
        volume.size = xx_io_total_size(zip->format.device);
    }
    if (start < 0 || volume.size < 0 || relative > (uint64_t)volume.size || header_size > (uint64_t)volume.size - relative || relative > (uint64_t)(INT64_MAX - start))
        return false;
    *absolute = start + (int64_t)relative;
    return true;
}

static bool xx_zip_split_header_fits(xx_zip *zip, int64_t offset, int64_t size)
{
    size_t i;
    if (!zip->is_split || !xx_io_multivolume_count(zip->format.device)) return true;
    for (i = 0; i < zip->split_disk_count; ++i) {
        xx_io_volume volume;
        int64_t start;
        if (!xx_io_multivolume_get_volume(zip->format.device, i, &volume, &start)) return false;
        if (offset >= start && offset - start < volume.size) return size >= 0 && size <= volume.size - (offset - start);
    }
    return false;
}

typedef struct xx_zip_entry_values {
    uint64_t unpacked, packed, relative;
    uint32_t disk;
} xx_zip_entry_values;

/* `size` bytes at `offset` of the extra field held in memory, or of the device. */
static bool xx_zip_extra_bytes(xx_io_device *device, const uint8_t *extra, int64_t offset, void *buffer, size_t size)
{
    if (!extra) return xx_zip_split_read(device, offset, buffer, size);
    xx_rt_memcpy(buffer, extra + offset, size);
    return true;
}

/* ZIP64 fields are conditional and ordered, not a fixed-width structure.
 * Keep values unsigned until range checks have proved they fit int64_t.
 * The extra field is `size` bytes at `offset` of the device, or of `extra`
 * when that is given. */
static bool xx_zip_parse_zip64_extra(xx_io_device *device, const uint8_t *extra, int64_t offset, uint16_t size, xx_zip_entry_values *values, bool local)
{
    bool need_unpacked = values->unpacked == UINT32_MAX;
    bool need_packed = values->packed == UINT32_MAX;
    bool need_relative = !local && values->relative == UINT32_MAX;
    bool need_disk = !local && values->disk == UINT16_MAX;
    bool found = false;
    uint32_t left = size;
    if (!need_unpacked && !need_packed && !need_relative && !need_disk) return true;
    while (left) {
        uint8_t header[4], extended[28];
        uint16_t block;
        size_t needed = 0, position = 0;
        if (left < 4 || !xx_zip_extra_bytes(device, extra, offset, header, sizeof(header))) return false;
        block = xx_zip_split_u16(header + 2);
        if (block > left - 4) return false;
        if (xx_zip_split_u16(header) == 1) {
            if (found) return false;
            found = true;
            /* A local ZIP64 size pair always includes both size fields. */
            needed = local ? 16 : (need_unpacked ? 8 : 0) + (need_packed ? 8 : 0) + (need_relative ? 8 : 0) + (need_disk ? 4 : 0);
            if (block < needed || !xx_zip_extra_bytes(device, extra, offset + 4, extended, needed)) return false;
            if (local || need_unpacked) {
                values->unpacked = xx_zip_split_u64(extended + position);
                position += 8;
            }
            if (local || need_packed) {
                values->packed = xx_zip_split_u64(extended + position);
                position += 8;
            }
            if (need_relative) {
                values->relative = xx_zip_split_u64(extended + position);
                position += 8;
            }
            if (need_disk) values->disk = xx_zip_split_u32(extended + position);
        }
        offset += 4 + block;
        left -= 4 + block;
    }
    return found && values->packed <= INT64_MAX && values->unpacked <= INT64_MAX && values->relative <= INT64_MAX;
}

static bool xx_zip_read_zip64_extra(xx_io_device *device, int64_t offset, uint16_t size, xx_zip_entry_values *values, bool local)
{
    return xx_zip_parse_zip64_extra(device, NULL, offset, size, values, local);
}

/* General-purpose flag bits that change how an entry is read: encryption (0),
 * compression options (1, 2), data descriptor (3), enhanced deflate (4),
 * patched data (5), strong encryption (6), UTF-8 names (11) and masked local
 * headers (13). APPNOTE leaves bits 7-10, 12, 14 and 15 unused or reserved;
 * some writers set them in the local header only (PKZIP's ZIP2EXE stores bit
 * 15 there), so local and central headers need only agree on these bits. */
#define XX_ZIP_SIGNIFICANT_FLAGS 0x287FU

static bool xx_zip_split_validate_cd(xx_zip *zip, uint64_t count, int64_t cd_offset, int64_t cd_size, uint32_t counted_disk, uint64_t entries_disk, uint64_t entries_last,
                                     xx_pd_struct *pd)
{
    uint8_t central[46], local[30], left[256], right[256];
    int64_t cursor = cd_offset, cd_end = cd_offset + cd_size;
    int64_t last_start = 0, counted_start = 0, counted_end = INT64_MAX;
    uint64_t index, observed_last = 0, observed_disk = 0;
    if (xx_io_multivolume_count(zip->format.device) && !xx_io_multivolume_get_volume(zip->format.device, zip->split_disk_count - 1, NULL, &last_start)) return false;
    if (xx_io_multivolume_count(zip->format.device)) {
        xx_io_volume counted_volume;
        if (!xx_io_multivolume_get_volume(zip->format.device, counted_disk, &counted_volume, &counted_start)) return false;
        counted_end = counted_start + counted_volume.size;
    }
    for (index = 0; index < count; ++index) {
        uint16_t name_size, extra_size, comment_size;
        xx_zip_entry_values entry, local_sizes;
        int64_t local_offset, header_size, entry_size, compared;
        if (xx_pd_is_stopped(pd) || cursor > cd_end || cd_end - cursor < 46 || !xx_zip_split_read(zip->format.device, cursor, central, sizeof(central)) ||
            xx_zip_split_u32(central) != XX_ZIP_CENTRAL_DIRECTORY_HEADER_SIGNATURE)
            return false;
        if (cursor >= last_start) ++observed_last;
        if (cursor >= counted_start && cursor < counted_end) ++observed_disk;
        name_size = xx_zip_split_u16(central + 28);
        extra_size = xx_zip_split_u16(central + 30);
        comment_size = xx_zip_split_u16(central + 32);
        entry.disk = xx_zip_split_u16(central + 34);
        entry.packed = xx_zip_split_u32(central + 20);
        entry.unpacked = xx_zip_split_u32(central + 24);
        entry.relative = xx_zip_split_u32(central + 42);
        entry_size = 46 + (int64_t)name_size + extra_size + comment_size;
        if (entry_size > cd_end - cursor || !xx_zip_split_header_fits(zip, cursor, entry_size) ||
            !xx_zip_read_zip64_extra(zip->format.device, cursor + 46 + name_size, extra_size, &entry, false) ||
            !xx_zip_disk_offset(zip, entry.disk, entry.relative, sizeof(local), &local_offset) ||
            !xx_zip_split_read(zip->format.device, local_offset, local, sizeof(local)) || xx_zip_split_u32(local) != XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE ||
            xx_zip_split_u16(local + 26) != name_size || ((xx_zip_split_u16(local + 6) ^ xx_zip_split_u16(central + 8)) & XX_ZIP_SIGNIFICANT_FLAGS) ||
            xx_zip_split_u16(local + 8) != xx_zip_split_u16(central + 10))
            return false;
        header_size = 30 + (int64_t)name_size + xx_zip_split_u16(local + 28);
        if (!xx_zip_disk_offset(zip, entry.disk, entry.relative, (uint64_t)header_size, &local_offset) || local_offset > cd_offset ||
            header_size > cd_offset - local_offset || entry.packed > (uint64_t)(cd_offset - local_offset - header_size))
            return false;
        local_sizes.unpacked = xx_zip_split_u32(local + 22);
        local_sizes.packed = xx_zip_split_u32(local + 18);
        local_sizes.relative = 0;
        local_sizes.disk = 0;
        if (!xx_zip_read_zip64_extra(zip->format.device, local_offset + 30 + name_size, xx_zip_split_u16(local + 28), &local_sizes, true)) return false;
        if (!(xx_zip_split_u16(local + 6) & 8) &&
            (local_sizes.packed != entry.packed || local_sizes.unpacked != entry.unpacked || xx_zip_split_u32(local + 14) != xx_zip_split_u32(central + 16)))
            return false;
        for (compared = 0; compared < name_size;) {
            size_t amount = (size_t)(name_size - compared);
            if (amount > sizeof(left)) amount = sizeof(left);
            if (!xx_zip_split_read(zip->format.device, cursor + 46 + compared, left, amount) ||
                !xx_zip_split_read(zip->format.device, local_offset + 30 + compared, right, amount) || xx_rt_memcmp(left, right, amount) != 0)
                return false;
            compared += (int64_t)amount;
        }
        cursor += entry_size;
    }
    if (cursor < cd_end) {
        uint8_t signature[6];
        if (cd_end - cursor < 6 || !xx_zip_split_read(zip->format.device, cursor, signature, sizeof(signature)) || xx_zip_split_u32(signature) != 0x05054B50U ||
            cd_end - cursor != 6 + (int64_t)xx_zip_split_u16(signature + 4))
            return false;
    }
    return observed_disk == entries_disk && (entries_last == UINT64_MAX || observed_last == entries_last);
}

bool xx_zip_handle_split_format(Abstractformat *self, xx_pd_struct *pd)
{
    xx_zip candidate;
    xx_zip *zip;
    uint8_t first[4], eocd[22], locator[20], end64[56];
    uint32_t last_disk, cd_disk, marker = 0, end64_disk = 0;
    uint64_t count, size, relative, entries_disk, entries_last;
    size_t supplied;
    int64_t total, eocd_offset, cd_offset, directory_limit, end64_offset = -1, end64_size = 0;
    bool native_split, has_zip64_locator;
    if (self && self->handle_split_format == xx_zip_handle_split_format && !self->split_format_handling) return xx_format_handle_split_format(self, pd);
    if (!self || !self->device || xx_pd_is_stopped(pd)) return false;
    zip = (xx_zip *)self;
    supplied = xx_io_multivolume_count(self->device);
    total = xx_io_total_size(self->device);
    if (xx_zip_split_read(self->device, self->base_address, first, sizeof(first))) {
        uint32_t signature = xx_zip_split_u32(first);
        if (signature == 0x08074B50U || signature == 0x30304B50U) marker = 4;
    }
    /* Without a marker it can be one ordinary ZIP cut into parts as it was:
     * data may follow its end records, or it has none. */
    eocd_offset = xx_zip_split_find_eocd(self->device, marker != 0);
    if (eocd_offset < 0) {
        if (!marker) return true; /* includes an empty writer */
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Incomplete multi-volume ZIP: EOCD not found");
        return false;
    }
    if (!xx_zip_split_read(self->device, eocd_offset, eocd, sizeof(eocd))) return false;
    last_disk = xx_zip_split_u16(eocd + 4);
    cd_disk = xx_zip_split_u16(eocd + 6);
    count = xx_zip_split_u16(eocd + 10);
    size = xx_zip_split_u32(eocd + 12);
    relative = xx_zip_split_u32(eocd + 16);
    entries_disk = entries_last = xx_zip_split_u16(eocd + 8);
    directory_limit = eocd_offset;
    has_zip64_locator = eocd_offset >= 20 && xx_zip_split_read(self->device, eocd_offset - 20, locator, sizeof(locator)) &&
                        xx_zip_split_u32(locator) == XX_ZIP_ZIP64_EOCD_LOCATOR_SIGNATURE;
    native_split = marker || last_disk || cd_disk;
    if (has_zip64_locator) {
        uint32_t locator_disk = xx_zip_split_u32(locator + 4);
        uint32_t locator_disks = xx_zip_split_u32(locator + 16);
        if (locator_disks > 1 || locator_disk) native_split = true;
        else if (!marker && locator_disks == 1 && (last_disk == 0 || last_disk == UINT16_MAX) && (cd_disk == 0 || cd_disk == UINT16_MAX)) {
            uint64_t plain_end64_offset = xx_zip_split_u64(locator + 8);
            if (plain_end64_offset <= INT64_MAX && xx_zip_split_read(self->device, (int64_t)plain_end64_offset, end64, sizeof(end64)) &&
                xx_zip_split_u32(end64) == XX_ZIP_ZIP64_EOCD_SIGNATURE && !xx_zip_split_u32(end64 + 16) && !xx_zip_split_u32(end64 + 20))
                native_split = false;
        }
    }
    if (!native_split) return true; /* ordinary ZIP or raw byte-split .zip.001 */
    if (self->base_address != 0) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Native split ZIP requires base offset zero");
        return false;
    }
    candidate = *zip;
    candidate.is_split = true;
    candidate.is_zip64 = has_zip64_locator;
    candidate.split_marker_size = marker;
    if (has_zip64_locator) {
        uint32_t disks = xx_zip_split_u32(locator + 16);
        uint64_t record_size;
        end64_disk = xx_zip_split_u32(locator + 4);
        if (!disks || disks == UINT32_MAX || (uint64_t)(supplied ? supplied : 1) != disks || end64_disk >= disks || (last_disk != UINT16_MAX && last_disk != disks - 1)) {
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Inconsistent ZIP64 locator disk numbers");
            return false;
        }
        last_disk = disks - 1;
        candidate.split_disk_count = disks;
        if (!xx_zip_disk_offset(&candidate, end64_disk, xx_zip_split_u64(locator + 8), sizeof(end64), &end64_offset) ||
            !xx_zip_split_read(self->device, end64_offset, end64, sizeof(end64)) || xx_zip_split_u32(end64) != XX_ZIP_ZIP64_EOCD_SIGNATURE ||
            xx_zip_split_u32(end64 + 16) != end64_disk) {
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Invalid disk-relative ZIP64 end record");
            return false;
        }
        record_size = xx_zip_split_u64(end64 + 4);
        if (record_size < 44 || record_size > INT64_MAX - 12 || end64_offset > eocd_offset - 20 || record_size + 12 != (uint64_t)(eocd_offset - 20 - end64_offset) ||
            !xx_zip_split_header_fits(&candidate, end64_offset, (int64_t)record_size + 12) || !xx_zip_split_header_fits(&candidate, eocd_offset - 20, 20)) {
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Invalid ZIP64 end record extent");
            return false;
        }
        end64_size = (int64_t)record_size + 12;
        directory_limit = end64_offset;
        /* Nonsentinel EOCD fields describe the same directory. The count on
         * the last disk is checked separately if the ZIP64 record is earlier. */
        if ((cd_disk != UINT16_MAX && cd_disk != xx_zip_split_u32(end64 + 20)) || (count != UINT16_MAX && count != xx_zip_split_u64(end64 + 32)) ||
            (size != UINT32_MAX && size != xx_zip_split_u64(end64 + 40)) || (relative != UINT32_MAX && relative != xx_zip_split_u64(end64 + 48))) {
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Conflicting ZIP and ZIP64 directory metadata");
            return false;
        }
        cd_disk = xx_zip_split_u32(end64 + 20);
        count = xx_zip_split_u64(end64 + 32);
        size = xx_zip_split_u64(end64 + 40);
        relative = xx_zip_split_u64(end64 + 48);
        entries_disk = xx_zip_split_u64(end64 + 24);
        if (entries_last == UINT16_MAX) entries_last = UINT64_MAX;
    } else {
        if (last_disk == UINT16_MAX || cd_disk == UINT16_MAX || count == UINT16_MAX || entries_disk == UINT16_MAX || size == UINT32_MAX || relative == UINT32_MAX) {
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZIP64 sentinel has no ZIP64 end locator");
            return false;
        }
        candidate.split_disk_count = last_disk + 1;
        end64_disk = last_disk;
    }
    if ((uint64_t)(supplied ? supplied : 1) != (uint64_t)last_disk + 1 || cd_disk > end64_disk || count > INT64_MAX || size > INT64_MAX || relative > INT64_MAX ||
        entries_disk > count || (entries_last != UINT64_MAX && entries_last > count) || eocd_offset + 22 + xx_zip_split_u16(eocd + 20) != total) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Missing, extra, or inconsistent ZIP volumes");
        return false;
    }
    if (supplied) {
        size_t i;
        for (i = 0; i < supplied; ++i) {
            xx_io_volume volume;
            int64_t start;
            if (!xx_io_multivolume_get_volume(self->device, i, &volume, &start) || volume.size <= 0 ||
                (i == last_disk && (eocd_offset < start || total - eocd_offset > volume.size || (has_zip64_locator && eocd_offset - 20 < start)))) {
                xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Empty or incorrectly ordered ZIP volume");
                return false;
            }
        }
    }
    if (!xx_zip_split_read(self->device, marker, first, sizeof(first)) ||
        (xx_zip_split_u32(first) != XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE && xx_zip_split_u32(first) != XX_ZIP_EOCD_SIGNATURE &&
         !(count == 0 && xx_zip_split_u32(first) == XX_ZIP_ZIP64_EOCD_SIGNATURE)) ||
        !xx_zip_disk_offset(&candidate, cd_disk, relative, count ? 46 : 0, &cd_offset) || cd_offset > directory_limit || size > (uint64_t)(directory_limit - cd_offset) ||
        count > size / 46 || !xx_zip_split_validate_cd(&candidate, count, cd_offset, (int64_t)size, end64_disk, entries_disk, entries_last, pd)) {
        if (!pd || !pd->last_error) xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Invalid split ZIP directory or local-header mapping");
        return false;
    }
    if (xx_pd_is_stopped(pd)) return false;
    zip->is_split = true;
    zip->split_disk_count = candidate.split_disk_count;
    zip->split_marker_size = marker;
    zip->eocd_offset = eocd_offset;
    zip->is_zip64 = has_zip64_locator;
    zip->zip64_eocd_offset = end64_offset;
    zip->zip64_eocd_size = end64_size;
    zip->cd_offset = cd_offset;
    zip->cd_size = (int64_t)size;
    zip->number_of_records = count;
    return true;
}

/* The local header offset of the central directory entry at `entry`: its
 * 32-bit field, or for the sentinel the ZIP64 extra field's (after the sizes
 * that are sentinels too), or UINT64_MAX when that does not hold up. */
static uint64_t xx_zip_entry_header_offset(xx_io_device *device, int64_t entry)
{
    uint32_t offset = xx_io_get_u32(device, entry + 42, false);
    int64_t extra = entry + 46 + (int64_t)xx_io_get_u16(device, entry + 28, false), end = extra + (int64_t)xx_io_get_u16(device, entry + 30, false);
    int64_t field = 0;
    if (offset != UINT32_MAX) return offset;
    if (xx_io_get_u32(device, entry + 24, false) == UINT32_MAX) field += 8;
    if (xx_io_get_u32(device, entry + 20, false) == UINT32_MAX) field += 8;
    while (extra + 4 <= end) {
        uint16_t id = xx_io_get_u16(device, extra, false), size = xx_io_get_u16(device, extra + 2, false);
        if (extra + 4 + (int64_t)size > end) break;
        if (id == 0x0001U) return field + 8 <= (int64_t)size ? xx_io_get_u64(device, extra + 4 + field, false) : UINT64_MAX;
        extra += 4 + (int64_t)size;
    }
    return UINT64_MAX;
}

/* A ZIP after other data, when its opener allows that: the end records, the
 * central directory that ends at them and the first entry's local header
 * must hold up, with offsets from the start of the file (as zip -A adjusts
 * them, base 0) or from the start of the ZIP, which becomes the base. A
 * ZIP64 one (its EOCD holds sentinels) is found through its end locator:
 * the ZIP64 end record is where the locator says (base 0), or the usual
 * 56-byte record right before the locator. */
static bool xx_zip_find_leading_data(xx_zip *zip)
{
    Abstractformat *self = &zip->format;
    xx_io_device *device = self->device;
    int64_t eocd, directory = -1, shift = -1;
    uint64_t first;
    if (!zip->allow_leading_data || zip->is_split || zip->split_marker_size || self->base_address != 0) return false;
    eocd = xx_zip_find_tail_record(device, false, 1);
    if (eocd < 0) return false;
    if (eocd >= 20 && xx_io_get_u32(device, eocd - 20, false) == XX_ZIP_ZIP64_EOCD_LOCATOR_SIGNATURE) {
        int64_t locator = eocd - 20, candidates[2];
        uint64_t relative = xx_io_get_u64(device, locator + 8, false);
        size_t i;
        candidates[0] = relative <= (uint64_t)locator ? (int64_t)relative : -1;
        candidates[1] = locator - 56;
        for (i = 0; i < 2U && shift < 0; ++i) {
            int64_t record = candidates[i];
            uint64_t size, cd_size, cd_offset;
            if (record < 0 || locator - record < 56 || xx_io_get_u32(device, record, false) != XX_ZIP_ZIP64_EOCD_SIGNATURE) continue;
            size = xx_io_get_u64(device, record + 4, false);
            cd_size = xx_io_get_u64(device, record + 40, false);
            cd_offset = xx_io_get_u64(device, record + 48, false);
            if (size < 44U || size > (uint64_t)(locator - record) - 12U || !xx_io_get_u64(device, record + 32, false) || cd_size < 46U || cd_size > (uint64_t)record ||
                cd_offset > (uint64_t)record - cd_size)
                continue;
            /* The directory ends at the record, and the locator agrees. */
            directory = record - (int64_t)cd_size;
            if ((uint64_t)(record - (directory - (int64_t)cd_offset)) != relative) continue;
            shift = directory - (int64_t)cd_offset;
        }
    }
    if (shift < 0) {
        /* No ZIP64 end records: the classic ones. */
        uint32_t cd_size, cd_offset;
        if (!xx_io_get_u16(device, eocd + 10, false)) return false;
        cd_size = xx_io_get_u32(device, eocd + 12, false);
        cd_offset = xx_io_get_u32(device, eocd + 16, false);
        if (cd_size == UINT32_MAX || cd_offset == UINT32_MAX || cd_size < 46U || (int64_t)cd_size > eocd) return false;
        directory = eocd - (int64_t)cd_size;
        if (directory < (int64_t)cd_offset) return false;
        shift = directory - (int64_t)cd_offset;
    }
    if (xx_io_get_u32(device, directory, false) != XX_ZIP_CENTRAL_DIRECTORY_HEADER_SIGNATURE) return false;
    first = xx_zip_entry_header_offset(device, directory);
    if (first > (uint64_t)(directory - shift) || xx_io_get_u32(device, shift + (int64_t)first, false) != XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE) return false;
    self->base_address = shift;
    return true;
}

/* Bytes of the device where a walk over records stands. After a small record
 * the next fill takes the whole window, so that small records share one read;
 * after a large one, whose data the walk skips, just the start of the next.
 * So a walk reads at most about twice the bytes it passes, and the number of
 * reads follows their amount (about one per 32 KiB), not the number of
 * records. A stop request is seen at every fill. */
typedef struct xx_zip_window {
    uint8_t *data; /* owned, XX_ZIP_WINDOW bytes from the first fill on */
    int64_t offset;
    size_t size;
    bool whole; /* the next fill takes the whole window */
} xx_zip_window;

/* The longest fixed local header, name and extra field. */
#define XX_ZIP_WINDOW ((size_t)30 + 2U * (size_t)UINT16_MAX)

/* `need` bytes at `at`, valid until the next call, or NULL. */
static const uint8_t *xx_zip_window_at(xx_zip_window *window, xx_io_device *device, int64_t at, int64_t total, size_t need, xx_pd_struct *pd)
{
    size_t want = window->whole ? XX_ZIP_WINDOW : need > 512U ? need : 512U;
    if (at < 0 || at > total || need > XX_ZIP_WINDOW || (uint64_t)need > (uint64_t)(total - at)) return NULL;
    if (at >= window->offset && at - window->offset <= (int64_t)window->size && need <= window->size - (size_t)(at - window->offset))
        return window->data + (size_t)(at - window->offset);
    if (xx_pd_is_stopped(pd) || (!window->data && !(window->data = (uint8_t *)xx_mem_alloc(XX_ZIP_WINDOW)))) return NULL;
    if ((uint64_t)want > (uint64_t)(total - at)) want = (size_t)(total - at);
    window->size = 0;
    if (!xx_zip_read_exact_at(device, at, window->data, want)) return NULL;
    window->offset = at;
    window->size = want;
    return window->data;
}

/* A ZIP without end records: a run of complete local records from the
 * start, as a volume of a split set that was cut at member boundaries holds
 * them (XArchive's XZip reads such deliberately central-directory-less
 * streams). A record is a local header, its name, extra field and packed
 * data, all within the file, and it must be plausible: a name without NUL
 * (valid UTF-8 when flagged so), a compression method APPNOTE 4.4.5 assigns,
 * and sizes that method allows (stored data is as long as the file, longer
 * only when encrypted; nothing packed unpacks to nothing). A size held as
 * 0xFFFFFFFF comes from the ZIP64 extra block by the local-header rule of
 * xx_zip_parse_zip64_extra. The run stops at the first record that is not
 * one, or that defers its sizes to a data descriptor (bit 3: only a central
 * directory gives them). The run walk and the record reader share this test. */
typedef struct xx_zip_local_info {
    const uint8_t *head; /* the fixed header, name and extra field, in the window */
    uint64_t packed, unpacked;
    bool zip64;
} xx_zip_local_info;

static bool xx_zip_local_method_known(uint16_t method)
{
    return (method <= 10U && method != 7U) || method == 12U || method == 14U || method == 16U || (method >= 18U && method <= 20U) ||
           (method >= 93U && method <= 99U);
}

/* The size of the record at `at`, or 0 where the run stops. */
static int64_t xx_zip_local_record(xx_io_device *device, xx_zip_window *window, int64_t at, int64_t total, xx_zip_local_info *info, xx_pd_struct *pd)
{
    const uint8_t *h = xx_zip_window_at(window, device, at, total, 30, pd);
    uint16_t flags, method, name, extra;
    xx_zip_entry_values values;
    int64_t head, size;
    if (!h || xx_zip_split_u32(h) != XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE) return 0;
    flags = xx_zip_split_u16(h + 6);
    method = xx_zip_split_u16(h + 8);
    name = xx_zip_split_u16(h + 26);
    extra = xx_zip_split_u16(h + 28);
    head = 30 + (int64_t)name + (int64_t)extra;
    if ((flags & 0x0008U) || !name || head > total - at || !xx_zip_local_method_known(method)) return 0;
    h = xx_zip_window_at(window, device, at, total, (size_t)head, pd);
    if (!h) return 0;
    values.packed = xx_zip_split_u32(h + 18);
    values.unpacked = xx_zip_split_u32(h + 22);
    values.relative = 0;
    values.disk = 0;
    info->zip64 = values.packed == UINT32_MAX || values.unpacked == UINT32_MAX;
    if (info->zip64 && !xx_zip_parse_zip64_extra(NULL, h + 30 + name, 0, extra, &values, true)) return 0;
    if (values.packed > (uint64_t)(total - at - head) ||
        (method == 0U ? ((flags & 0x0001U) ? values.packed < values.unpacked : values.packed != values.unpacked) : (!values.packed && values.unpacked)))
        return 0;
    if (xx_rt_memchr(h + 30, 0, name) || ((flags & 0x0800U) && !bounded_utf8(h + 30, name, NULL))) return 0;
    info->head = h;
    info->packed = values.packed;
    info->unpacked = values.unpacked;
    size = head + (int64_t)values.packed;
    window->whole = size <= (int64_t)(XX_ZIP_WINDOW / 2U);
    return size;
}

/* The records of the ZIP are a local run: no central directory (cd_offset
 * and eocd_offset are -1), number_of_records local records from the base,
 * ending at format_size. Set by xx_zip_handle_base_info only. */
static bool xx_zip_is_local_run(const xx_zip *zip)
{
    return zip->eocd_offset < 0 && zip->cd_offset < 0 && zip->number_of_records > 0 && !zip->is_split;
}

/* Bytes searched for an end record signature after the run and in the tail:
 * as many as a tail search reads, an end record and the longest comment. */
#define XX_ZIP_LOCAL_RUN_WINDOW 65557

static bool xx_zip_end_signature_in(xx_io_device *device, int64_t from, int64_t to, xx_pd_struct *pd)
{
    static const uint8_t eocd[4] = {0x50U, 0x4BU, 0x05U, 0x06U};
    return to - from >= 4 && xx_io_find_bytes_buffer_optimize_ex(device, from, to - from, eocd, sizeof(eocd), xx_get_file_buffer_size(), pd) >= 0;
}

/* The local run a walk found, owned by the reader in format.priv, for the
 * next call on that reader (handle_base_info after check_is_valid, or a
 * repeated handle_base_info). It holds for the device, its size and the base
 * the walk had: xx_format_set_base_address moves the base and leaves what
 * belongs to the concrete reader alone. */
typedef struct xx_zip_run {
    const xx_io_device *device;
    int64_t total, base;
    int64_t end; /* where the run stops */
    uint64_t records;
    bool zip64;
    bool cut; /* a local header, or the part of one the file still has, follows */
} xx_zip_run;

/* The local run of the ZIP at its base, accepted when at least one record
 * holds up and no end record follows the run: an end record means a central
 * directory that did not hold up, a damaged archive rather than a stream.
 * XArchive searches every byte after the run for the signature; this looks
 * where an end record of these records can be, so detection reads a bounded
 * amount: right after the central directory entries that follow the run (a
 * whole archive with data appended), in the window after the run, and in the
 * tail window. NULL when there is none, or on a stop request.
 *
 * What stops the run does not refuse it: a local header that is cut off, or
 * whose data runs past the end of the file, leaves the complete records
 * before it as the archive and itself as overlay, as XArchive has it. Such a
 * file is a truncated ZIP, or one with a member only the lost directory
 * describes: `cut` says that a member follows which is not in the run. A run
 * that ends with the file, or before anything else, is taken as whole. */
static const xx_zip_run *xx_zip_local_run(xx_zip *zip, xx_pd_struct *pd)
{
    xx_io_device *device = zip->format.device;
    int64_t total = xx_io_total_size(device), base = zip->format.base_address, at = base, size, cd, after, tail;
    xx_zip_run *run = (xx_zip_run *)zip->format.priv;
    xx_zip_window window;
    xx_zip_local_info info;
    const uint8_t *entry;
    static const uint8_t local[4] = {0x50U, 0x4BU, 0x03U, 0x04U};
    uint8_t follows[4];
    size_t rest;
    uint64_t n = 0, i;
    bool zip64 = false;
    if (zip->is_split || zip->split_marker_size) return NULL;
    if (run && run->device == device && run->total == total && run->base == base) return run;
    xx_mem_free(run);
    zip->format.priv = NULL;
    if (base < 0 || total < base) return NULL;
    xx_mem_zero(&window, sizeof(window));
    while (n < (uint64_t)INT32_MAX && (size = xx_zip_local_record(device, &window, at, total, &info, pd)) > 0) {
        zip64 = zip64 || info.zip64;
        ++n;
        at += size;
    }
    /* Central directory entries that follow the run, at most one per record. */
    for (cd = at, i = 0; i < n && (entry = xx_zip_window_at(&window, device, cd, total, 46, pd)) != NULL; ++i) {
        size = 46 + (int64_t)xx_zip_split_u16(entry + 28) + (int64_t)xx_zip_split_u16(entry + 30) + (int64_t)xx_zip_split_u16(entry + 32);
        if (xx_zip_split_u32(entry) != XX_ZIP_CENTRAL_DIRECTORY_HEADER_SIGNATURE || size > total - cd) break;
        window.whole = true;
        cd += size;
    }
    xx_mem_free(window.data);
    if (!n || xx_pd_is_stopped(pd)) return NULL;
    after = total - at > XX_ZIP_LOCAL_RUN_WINDOW ? at + XX_ZIP_LOCAL_RUN_WINDOW : total;
    tail = total - after > XX_ZIP_LOCAL_RUN_WINDOW ? total - XX_ZIP_LOCAL_RUN_WINDOW : after;
    if ((cd > at && total - cd >= 4 &&
         (xx_io_get_u32(device, cd, false) == XX_ZIP_EOCD_SIGNATURE || xx_io_get_u32(device, cd, false) == XX_ZIP_ZIP64_EOCD_SIGNATURE)) ||
        xx_zip_end_signature_in(device, at, after, pd) || xx_zip_end_signature_in(device, tail, total, pd) || xx_pd_is_stopped(pd))
        return NULL;
    run = (xx_zip_run *)xx_mem_alloc(sizeof(*run));
    if (!run) return NULL;
    run->device = device;
    run->total = total;
    run->base = base;
    run->end = at;
    run->records = n;
    run->zip64 = zip64;
    rest = total - at < (int64_t)sizeof(follows) ? (size_t)(total - at) : sizeof(follows);
    run->cut = rest && xx_zip_read_exact_at(device, at, follows, rest) && !xx_rt_memcmp(follows, local, rest);
    zip->format.priv = run;
    return run;
}

/* The record of the local run entry at `offset`: the fields a central
 * directory entry would give, from its local header (no attributes or
 * comment), with the data offset known. *entry_size is the whole record. */
static bool xx_zip_parse_local_entry(xx_zip *zip, xx_zip_window *window, int64_t offset, xx_archive_record *rec, int64_t *entry_size, xx_pd_struct *pd)
{
    xx_io_device *device = zip->format.device;
    xx_zip_local_info info;
    const uint8_t *h;
    char stack[256], *name;
    int64_t size;
    uint16_t flags, length, extra;
    bool ok;
    xx_archive_record_init(rec);
    size = xx_zip_local_record(device, window, offset, xx_io_total_size(device), &info, pd);
    if (size <= 0) return false;
    h = info.head;
    flags = xx_zip_split_u16(h + 6);
    length = xx_zip_split_u16(h + 26);
    extra = xx_zip_split_u16(h + 28);
    rec->header_offset = offset;
    rec->header_size = 30 + (int64_t)length + extra;
    rec->data_offset = offset + rec->header_size;
    rec->compressed_size = (int64_t)info.packed;
    name = length < sizeof(stack) ? stack : (char *)xx_mem_alloc((size_t)length + 1U);
    ok = name != NULL;
    if (ok) {
        wchar_t *wide;
        xx_rt_memcpy(name, h + 30, length);
        name[length] = 0;
        ok = xx_archive_record_set_original_name(rec, name) &&
             xx_archive_record_set_meta_bool(rec, XX_META_ID_IS_FOLDER, name[length - 1] == '/' || name[length - 1] == '\\');
        /* A local header does not name the system that made it, as a central
         * directory entry does. Info-ZIP on Unix and macOS leaves the flag
         * off UTF-8 names, and a code page 437 name is practically never
         * valid UTF-8, so the bytes decide. */
        wide = ok ? ((flags & 0x0800U) || bounded_utf8((const uint8_t *)name, length, NULL) ? xx_str_utf8_to_unicode(name) : xx_zip_cp437_to_unicode(name, length))
                  : NULL;
        if (wide) {
            (void)xx_archive_record_set_original_name_w(rec, wide);
            xx_str_wfree(wide);
        }
    }
    if (name != stack) xx_mem_free(name);
    ok = ok && xx_archive_record_set_meta_u64(rec, XX_META_ID_UNCOMPRESSED_SIZE, info.unpacked) &&
         xx_archive_record_set_meta_u64(rec, XX_META_ID_COMPRESSED_SIZE, info.packed) &&
         xx_archive_record_set_meta_u64(rec, XX_META_ID_CRC32, xx_zip_split_u32(h + 14)) &&
         xx_archive_record_set_meta_u64(rec, XX_META_ID_COMPRESSION_METHOD, xx_zip_split_u16(h + 8)) && xx_archive_record_set_meta_u64(rec, XX_META_ID_FLAGS, flags) &&
         xx_archive_record_set_meta_u64(rec, XX_META_ID_VERSION_NEEDED, xx_zip_split_u16(h + 4)) &&
         xx_archive_record_set_meta_i64(rec, XX_META_ID_RELATIVE_OFFSET_LOCAL_HEADER, offset - zip->format.base_address) &&
         xx_archive_record_set_meta_u64(rec, XX_META_ID_LAST_MOD_TIME, xx_zip_split_u16(h + 10)) &&
         xx_archive_record_set_meta_u64(rec, XX_META_ID_LAST_MOD_DATE, xx_zip_split_u16(h + 12)) &&
         xx_archive_record_set_meta_bool(rec, XX_META_ID_IS_ENCRYPTED, (flags & 1U) != 0);
    if (ok && extra) {
        xx_var value;
        xx_var_init(&value);
        ok = xx_var_set_bytes(&value, h + 30 + length, extra) && xx_archive_record_set_meta(rec, XX_META_ID_EXTRA_FIELD, &value);
        xx_var_cleanup(&value);
    }
    if (!ok) {
        xx_archive_record_cleanup(rec);
        xx_archive_record_init(rec);
        return false;
    }
    *entry_size = size;
    return true;
}

bool xx_zip_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || !self->device || !xx_format_handle_split_format(self, pd)) {
        return false;
    }

    int64_t total_size = xx_io_total_size(self->device);
    if (total_size < 22) { /* Minimum size for an empty ZIP (EOCD is 22 bytes) */
        return false;
    }

    /* Check magic at base_address: must be local file header or EOCD */
    uint32_t magic = xx_io_get_u32(self->device, self->base_address + ((xx_zip *)self)->split_marker_size, false);
    if (magic != XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE && magic != XX_ZIP_EOCD_SIGNATURE &&
        !(magic == XX_ZIP_ZIP64_EOCD_SIGNATURE && ((xx_zip *)self)->is_split && ((xx_zip *)self)->number_of_records == 0)) {
        return xx_zip_find_leading_data((xx_zip *)self);
    }

    if (magic == XX_ZIP_EOCD_SIGNATURE) {
        return true;
    }

    if (xx_zip_find_tail_record(self->device, false, 0) >= 0) return true;
    return xx_zip_local_run((xx_zip *)self, pd) != NULL;
}

bool xx_zip_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || !self->device || !xx_format_handle_split_format(self, pd)) {
        return false;
    }

    xx_zip *zip = (xx_zip *)self;
    int64_t total_size = xx_io_total_size(self->device);
    if (xx_zip_is_local_run(zip)) {
        /* A run of another base or device: nothing of it counts here. */
        zip->number_of_records = 0;
        zip->is_zip64 = false;
        zip->directory_damaged = false;
        self->number_of_archive_records = 0;
        self->format_size = -1;
        self->overlay_offset = -1;
        self->overlay_size = 0;
    }
    if (total_size < 22) {
        self->is_valid = false;
        return false;
    }

    /* Check magic at base_address: must be local file header or EOCD */
    uint32_t magic = xx_io_get_u32(self->device, self->base_address + zip->split_marker_size, false);
    if (magic != XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE && magic != XX_ZIP_EOCD_SIGNATURE &&
        !(magic == XX_ZIP_ZIP64_EOCD_SIGNATURE && zip->is_split && zip->number_of_records == 0) && !xx_zip_find_leading_data(zip)) {
        self->is_valid = false;
        return false;
    }

    int64_t eocd_found_pos = xx_zip_find_tail_record(self->device, false, 1);

    if (eocd_found_pos < 0 && magic == XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE) {
        const xx_zip_run *run = xx_zip_local_run(zip, pd);
        if (!run) {
            self->is_valid = false;
            return false;
        }
        /* The local run takes the central directory's place. */
        zip->eocd_offset = -1;
        zip->cd_offset = -1;
        zip->cd_size = 0;
        zip->number_of_records = run->records;
        zip->is_zip64 = run->zip64;
        zip->directory_damaged = run->cut;
        zip->comment[0] = '\0';
        self->format_size = run->end;
        self->overlay_offset = total_size > run->end ? run->end : -1;
        self->overlay_size = total_size > run->end ? total_size - run->end : 0;
        self->file_type = zip->is_zip64 ? XX_FILE_TYPE_ZIP64 : XX_FILE_TYPE_ZIP;
        self->endian = XX_ENDIAN_LITTLE;
        self->is_archive = true;
        self->is_executable = false;
        self->format_type = XX_TYPE_ARCHIVE;
        self->number_of_archive_records = zip->number_of_records;
        self->is_valid = true;
        return true;
    }

    if (eocd_found_pos < self->base_address || eocd_found_pos > total_size - 22) {
        self->is_valid = false;
        return false;
    }

    if (zip->is_split) eocd_found_pos = zip->eocd_offset;
    zip->eocd_offset = eocd_found_pos;

    /* Read standard EOCD record */
    uint16_t total_records = xx_io_get_u16(self->device, eocd_found_pos + 10, false);
    uint32_t cd_size = xx_io_get_u32(self->device, eocd_found_pos + 12, false);
    uint32_t cd_offset = xx_io_get_u32(self->device, eocd_found_pos + 16, false);
    uint16_t comment_len = xx_io_get_u16(self->device, eocd_found_pos + 20, false);
    if ((int64_t)comment_len > total_size - eocd_found_pos - 22) {
        self->is_valid = false;
        return false;
    }

    if (!zip->is_split) {
        zip->number_of_records = total_records;
        if (cd_size == UINT32_MAX || cd_offset == UINT32_MAX) {
            /* ZIP64 values replace these sentinels below. */
            zip->cd_size = -1;
            zip->cd_offset = -1;
        } else {
            zip->cd_size = cd_size;
            if (self->base_address < 0 || (uint64_t)cd_offset > (uint64_t)(INT64_MAX - self->base_address) ||
                (uint64_t)cd_offset > (uint64_t)(eocd_found_pos - self->base_address) ||
                (uint64_t)cd_size > (uint64_t)(eocd_found_pos - self->base_address) - cd_offset) {
                self->is_valid = false;
                return false;
            }
            zip->cd_offset = self->base_address + (int64_t)cd_offset;
        }
    }

    /* Read archive comment */
    if (comment_len > 0) {
        size_t to_copy = (comment_len < (uint16_t)(sizeof(zip->comment) - 1)) ? comment_len : (sizeof(zip->comment) - 1);
        size_t copied = 0, capacity = xx_get_file_buffer_size();
        if (xx_io_seek64(self->device, eocd_found_pos + 22, SEEK_SET) == 0) {
            while (copied < to_copy) {
                size_t request = to_copy - copied < capacity ? to_copy - copied : capacity;
                ssize_t count = xx_io_read(self->device, zip->comment + copied, request);
                if (count <= 0) break;
                if ((size_t)count > request) {
                    copied = 0;
                    break;
                }
                copied += (size_t)count;
            }
            zip->comment[copied] = '\0';
        }
    } else {
        zip->comment[0] = '\0';
    }

    /* Calculate format size & overlays */
    int64_t format_end = eocd_found_pos + 22 + comment_len;
    self->format_size = format_end;
    if (total_size > format_end) {
        self->overlay_offset = format_end;
        self->overlay_size = total_size - format_end;
    } else {
        self->overlay_offset = -1;
        self->overlay_size = 0;
    }

    /* Check ZIP64 locator */
    if (!zip->is_split) zip->is_zip64 = false;
    if (!zip->is_split && eocd_found_pos >= 20) {
        int64_t locator_offset = eocd_found_pos - 20;
        uint32_t loc_sig = xx_io_get_u32(self->device, locator_offset, false);
        if (loc_sig == XX_ZIP_ZIP64_EOCD_LOCATOR_SIGNATURE) {
            zip->is_zip64 = true;
            uint64_t zip64_eocd_relative = xx_io_get_u64(self->device, locator_offset + 8, false);
            if (self->base_address < 0 || locator_offset < self->base_address || zip64_eocd_relative > INT64_MAX ||
                zip64_eocd_relative > (uint64_t)(INT64_MAX - self->base_address) || zip64_eocd_relative > (uint64_t)(locator_offset - self->base_address) ||
                (uint64_t)(locator_offset - self->base_address) - zip64_eocd_relative < 56) {
                self->is_valid = false;
                return false;
            }
            int64_t zip64_eocd_offset = self->base_address + (int64_t)zip64_eocd_relative;
            uint32_t eocd64_sig = xx_io_get_u32(self->device, zip64_eocd_offset, false);
            uint64_t directory_size = xx_io_get_u64(self->device, zip64_eocd_offset + 40, false);
            uint64_t directory_offset = xx_io_get_u64(self->device, zip64_eocd_offset + 48, false);
            uint64_t record_size = xx_io_get_u64(self->device, zip64_eocd_offset + 4, false);
            uint64_t zip64_records = xx_io_get_u64(self->device, zip64_eocd_offset + 32, false);
            if (eocd64_sig != XX_ZIP_ZIP64_EOCD_SIGNATURE || directory_size > INT64_MAX || directory_offset > INT64_MAX ||
                directory_offset > (uint64_t)(INT64_MAX - self->base_address) || zip64_records > INT64_MAX || record_size < 44 || record_size > INT64_MAX - 12 ||
                record_size + 12 > (uint64_t)locator_offset - zip64_eocd_offset || directory_offset > zip64_eocd_relative ||
                directory_size > zip64_eocd_relative - directory_offset || (total_records != UINT16_MAX && total_records != zip64_records) ||
                (cd_size != UINT32_MAX && cd_size != directory_size) || (cd_offset != UINT32_MAX && cd_offset != directory_offset)) {
                self->is_valid = false;
                return false;
            }
            zip->number_of_records = zip64_records;
            zip->cd_size = (int64_t)directory_size;
            zip->cd_offset = self->base_address + (int64_t)directory_offset;
            zip->zip64_eocd_offset = zip64_eocd_offset;
            zip->zip64_eocd_size = (int64_t)record_size + 12;
        }
    }

    if (!zip->is_zip64 && (total_records == 0xFFFF || cd_size == 0xFFFFFFFF || cd_offset == 0xFFFFFFFF)) {
        zip->is_zip64 = true;
    }

    if (!zip->is_split &&
        ((zip->is_zip64 && zip->zip64_eocd_offset < 0) || zip->number_of_records > INT64_MAX || zip->cd_offset < self->base_address || zip->cd_size < 0 ||
         zip->cd_offset > eocd_found_pos || zip->cd_size > eocd_found_pos - zip->cd_offset || zip->number_of_records > (uint64_t)zip->cd_size / 46U)) {
        self->is_valid = false;
        return false;
    }

    self->file_type = zip->is_zip64 ? XX_FILE_TYPE_ZIP64 : XX_FILE_TYPE_ZIP;
    self->endian = XX_ENDIAN_LITTLE;
    self->is_archive = true;
    self->is_executable = false;
    self->format_type = XX_TYPE_ARCHIVE;
    self->number_of_archive_records = zip->number_of_records;
    self->is_valid = true;

    return true;
}

int64_t xx_zip_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || !xx_format_handle_split_format(self, pd)) {
        return -1;
    }
    if (!self->base_info_handled) {
        xx_format_handle_base_info(self, pd);
    }
    return self->format_size;
}

uint64_t xx_zip_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || !xx_format_handle_split_format(self, pd)) {
        return 0;
    }
    if (!self->base_info_handled) {
        xx_format_handle_base_info(self, pd);
    }
    xx_zip *zip = (xx_zip *)self;
    return zip->number_of_records;
}

/* Some installer writers include a single C terminator in a lowercase central
 * name. Accept only that precise spelling, authenticated against a bounded
 * local header with identical codec, sizes and checksum. Keep the local case.
 * Interior NULs and UTF-8/encrypted variants retain their previous rejection. */
/* Some SFX writers (Netzip XZIP-SFX) keep a lower-cased, NUL-terminated
 * spelling in the central directory, with '\\' separators, while the local
 * header holds the real name. Accept it only when the local header repeats
 * every checked field; a folder's local name ends in '/' where the central
 * spelling has its terminator. The local spelling is used. */
static bool xx_zip_c_terminated_name(xx_io_device *device, int64_t local, int64_t directory, char *name, size_t length,
                                     uint16_t flags, uint16_t method, uint32_t crc, uint64_t packed, uint64_t raw)
{
    uint8_t h[30], spelling[4096];
    size_t i;
    uint16_t n, extra;
    bool folder;
    if (flags || (method != 8 && method != 0) || (method == 0 && packed != raw) || length < 2 || length > sizeof(spelling) || name[length - 1] ||
        xx_rt_memchr(name, 0, length - 1) || local < 0 || directory < 30 || local > directory - 30 || !xx_zip_read_exact_at(device, local, h, 30) ||
        xx_rt_memcmp(h, "PK\3\4", 4) || (xx_data_get_u16(h + 6, 2, 0, false) & ~2U) || xx_data_get_u16(h + 8, 2, 0, false) != method ||
        xx_data_get_u32(h + 14, 4, 0, false) != crc || xx_data_get_u32(h + 18, 4, 0, false) != packed || xx_data_get_u32(h + 22, 4, 0, false) != raw)
        return false;
    n = xx_data_get_u16(h + 26, 2, 0, false); extra = xx_data_get_u16(h + 28, 2, 0, false);
    folder = (size_t)n == length && method == 0 && !packed;
    if (((size_t)n + 1 != length && !folder) || (uint64_t)30 + n + extra + packed > (uint64_t)(directory - local) ||
        !xx_zip_read_exact_at(device, local + 30, spelling, n)) return false;
    if (folder && spelling[n - 1] != '/' && spelling[n - 1] != '\\') return false;
    for (i = 0; i < (folder ? (size_t)n - 1 : (size_t)n); ++i) {
        unsigned a = (unsigned char)name[i], b = spelling[i];
        if (b < 32 || b >= 127 || a < 32 || a >= 127) return false;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a == '\\') a = '/';
        if (b == '\\') b = '/';
        if (a != b) return false;
    }
    if (folder) --n;
    xx_rt_memcpy(name, spelling, n);
    return true;
}

/* The Info-ZIP Unicode Path extra field (0x7075): the UTF-8 name of an entry
 * whose header name is in another code page. It counts only while its CRC-32
 * is that of the header name; an empty or damaged one is ignored. NULL when
 * there is none. */
static wchar_t *xx_zip_unicode_path(const uint8_t *extra, size_t size, const char *name, size_t name_size)
{
    size_t at = 0U;
    while (size - at >= 4U) {
        size_t type = (size_t)extra[at] | ((size_t)extra[at + 1U] << 8), length = (size_t)extra[at + 2U] | ((size_t)extra[at + 3U] << 8);
        const uint8_t *data = extra + at + 4U;
        if (length > size - at - 4U) break;
        if (type == 0x7075U && length > 5U && data[0] == 1U && data[5] != 0U && xx_zip_split_u32(data + 1) == xx_crc32(XX_CRC_TYPE_CRC32, name, name_size) &&
            bounded_utf8(data + 5, length - 5U, NULL)) {
            wchar_t *wide = NULL;
            char *text = (char *)xx_mem_alloc(length - 4U);
            if (text) {
                xx_rt_memcpy(text, data + 5, length - 5U);
                text[length - 5U] = '\0';
                wide = xx_str_utf8_to_unicode(text);
                xx_mem_free(text);
            }
            return wide;
        }
        at += 4U + length;
    }
    return NULL;
}

bool xx_zip_parse_cd_entry(xx_zip *zip, xx_io_device *device, int64_t dev_size, int64_t curr_offset, xx_archive_record *rec, int64_t *entry_size_out)
{
    uint8_t fixed[46];
    const uint8_t *entry_ptr = NULL;
    char stack_fn[256];
    char *fn_buf = NULL;
    bool fn_buf_is_alloc = false;
    char stack_comment[256];
    char *cbuf = NULL;
    bool cbuf_is_alloc = false;

    if (!device || !rec) {
        return false;
    }
    if (curr_offset < 0 || curr_offset > dev_size || dev_size - curr_offset < 46) {
        return false;
    }

    if (zip && zip->cd_cache && curr_offset >= zip->cd_offset && (uint64_t)(curr_offset - zip->cd_offset) + 46 <= (uint64_t)zip->cd_size) {
        entry_ptr = zip->cd_cache + (size_t)(curr_offset - zip->cd_offset);
        xx_rt_memcpy(fixed, entry_ptr, 46);
    } else {
        if (!xx_zip_read_exact_at(device, curr_offset, fixed, sizeof(fixed))) {
            return false;
        }
    }
    uint32_t sig = (uint32_t)fixed[0] | ((uint32_t)fixed[1] << 8) | ((uint32_t)fixed[2] << 16) | ((uint32_t)fixed[3] << 24);
    if (sig != XX_ZIP_CENTRAL_DIRECTORY_HEADER_SIGNATURE) {
        return false;
    }

#define XX_ZIP_FIXED_U16(position) ((uint16_t)((uint16_t)fixed[(position)] | ((uint16_t)fixed[(position) + 1U] << 8)))
#define XX_ZIP_FIXED_U32(position)                                                                                                 \
    ((uint32_t)((uint32_t)fixed[(position)] | ((uint32_t)fixed[(position) + 1U] << 8) | ((uint32_t)fixed[(position) + 2U] << 16) | \
                ((uint32_t)fixed[(position) + 3U] << 24)))
    uint16_t version_made_by = XX_ZIP_FIXED_U16(4);
    uint16_t version_needed = XX_ZIP_FIXED_U16(6);
    uint16_t flags = XX_ZIP_FIXED_U16(8);
    uint16_t method = XX_ZIP_FIXED_U16(10);
    uint16_t last_mod_time = XX_ZIP_FIXED_U16(12);
    uint16_t last_mod_date = XX_ZIP_FIXED_U16(14);
    uint32_t crc32 = XX_ZIP_FIXED_U32(16);
    uint32_t comp_size_32 = XX_ZIP_FIXED_U32(20);
    uint32_t uncomp_size_32 = XX_ZIP_FIXED_U32(24);
    uint16_t fn_len = XX_ZIP_FIXED_U16(28);
    uint16_t extra_len = XX_ZIP_FIXED_U16(30);
    uint16_t comment_len = XX_ZIP_FIXED_U16(32);
    uint16_t disk_start = XX_ZIP_FIXED_U16(34);
    uint16_t internal_attrs = XX_ZIP_FIXED_U16(36);
    uint32_t external_attrs = XX_ZIP_FIXED_U32(38);
    uint32_t rel_offset_32 = XX_ZIP_FIXED_U32(42);
#undef XX_ZIP_FIXED_U16
#undef XX_ZIP_FIXED_U32

    int64_t total_entry_size = 46 + (int64_t)fn_len + (int64_t)extra_len + (int64_t)comment_len;
    if (total_entry_size > dev_size - curr_offset) {
        return false;
    }
    if (entry_ptr && (size_t)(curr_offset - zip->cd_offset) + (size_t)total_entry_size > (size_t)zip->cd_size) {
        entry_ptr = NULL;
    }

    xx_zip_entry_values values;
    values.unpacked = uncomp_size_32;
    values.packed = comp_size_32;
    values.relative = rel_offset_32;
    values.disk = disk_start;
    if (uncomp_size_32 == UINT32_MAX || comp_size_32 == UINT32_MAX || rel_offset_32 == UINT32_MAX || disk_start == UINT16_MAX) {
        if (!xx_zip_read_zip64_extra(device, curr_offset + 46 + fn_len, extra_len, &values, false)) return false;
    }
    if (values.unpacked > INT64_MAX || values.packed > INT64_MAX || values.relative > INT64_MAX) {
        return false;
    }
    uint64_t uncomp_size = values.unpacked;
    uint64_t comp_size = values.packed;
    int64_t rel_offset = (int64_t)values.relative;
    uint32_t disk_number_start = values.disk;

    int64_t local_offset = rel_offset;
    if (zip->is_split) {
        if (!xx_zip_disk_offset(zip, disk_number_start, (uint64_t)rel_offset, 30, &local_offset)) return false;
    } else {
        if (zip->format.base_address < 0 || rel_offset > INT64_MAX - zip->format.base_address) return false;
        local_offset += zip->format.base_address;
    }
    xx_archive_record_init(rec);

    rec->header_offset = local_offset;
    rec->compressed_size = (int64_t)comp_size;

    /* Local header size & data offset are resolved lazily on demand via xx_zip_resolve_record_data_offset. */
    rec->header_size = 0;
    rec->data_offset = -1;

    /* Read filename */
    if (fn_len > 0) {
        size_t display_length = fn_len;
        if (fn_len < sizeof(stack_fn)) {
            fn_buf = stack_fn;
        } else {
            fn_buf = (char *)xx_mem_alloc(fn_len + 1);
            fn_buf_is_alloc = true;
        }
        if (!fn_buf) goto parse_failed;
        if (entry_ptr) {
            xx_rt_memcpy(fn_buf, entry_ptr + 46, fn_len);
        } else {
            if (!xx_zip_read_exact_at(device, curr_offset + 46, fn_buf, fn_len)) {
                goto parse_failed;
            }
        }
        fn_buf[fn_len] = '\0';
        if (xx_rt_memchr(fn_buf, '\0', fn_len) != NULL) {
            if (zip && zip->allow_nul_names) display_length = strlen(fn_buf);
            else if (!xx_zip_c_terminated_name(device, local_offset, zip->cd_offset, fn_buf, fn_len, flags, method, crc32, comp_size, uncomp_size)) goto parse_failed;
            else --display_length;
        }

        wchar_t *wfn = NULL;
        /* Info-ZIP on Unix and macOS writes UTF-8 names without the flag.
         * A code page 437 name is practically never valid UTF-8. */
        uint16_t made_by = (uint16_t)(version_made_by >> 8);
        if ((flags & 0x0800) != 0 || ((made_by == 3U || made_by == 19U) && bounded_utf8((const uint8_t *)fn_buf, display_length, NULL))) {
            wfn = xx_str_utf8_to_unicode(fn_buf);
        } else {
            wfn = xx_zip_cp437_to_unicode(fn_buf, display_length);
        }
        if (extra_len > 9U) {
            uint8_t *extra = entry_ptr ? NULL : (uint8_t *)xx_mem_alloc(extra_len);
            wchar_t *path = NULL;
            if (entry_ptr) path = xx_zip_unicode_path(entry_ptr + 46 + fn_len, extra_len, fn_buf, fn_len);
            else if (extra && xx_zip_read_exact_at(device, curr_offset + 46 + fn_len, extra, extra_len)) path = xx_zip_unicode_path(extra, extra_len, fn_buf, fn_len);
            xx_mem_free(extra);
            if (path) {
                if (wfn) xx_str_wfree(wfn);
                wfn = path;
            }
        }

        bool name_set = xx_archive_record_set_original_name(rec, fn_buf);
        if (wfn) {
            (void)xx_archive_record_set_original_name_w(rec, wfn);
            xx_str_wfree(wfn);
        }
        char last_char = display_length ? fn_buf[display_length - 1] : '\0';
        bool is_dir = last_char == '/' || last_char == '\\' || (external_attrs & 0x10) != 0;
        if (fn_buf_is_alloc) {
            xx_mem_free(fn_buf);
            fn_buf_is_alloc = false;
        }
        if (!name_set || !xx_archive_record_set_meta_bool(rec, XX_META_ID_IS_FOLDER, is_dir)) goto parse_failed;
    } else {
        bool is_dir = ((external_attrs & 0x10) != 0);
        if (!xx_archive_record_set_meta_bool(rec, XX_META_ID_IS_FOLDER, is_dir)) goto parse_failed;
    }

    /* Populate all ZIP metadata */
    if (!xx_archive_record_set_meta_u64(rec, XX_META_ID_UNCOMPRESSED_SIZE, uncomp_size) || !xx_archive_record_set_meta_u64(rec, XX_META_ID_COMPRESSED_SIZE, comp_size) ||
        !xx_archive_record_set_meta_u64(rec, XX_META_ID_CRC32, crc32) || !xx_archive_record_set_meta_u64(rec, XX_META_ID_COMPRESSION_METHOD, method) ||
        !xx_archive_record_set_meta_u64(rec, XX_META_ID_ATTRIBUTES, external_attrs) || !xx_archive_record_set_meta_u64(rec, XX_META_ID_EXTERNAL_ATTRS, external_attrs) ||
        !xx_archive_record_set_meta_u64(rec, XX_META_ID_INTERNAL_ATTRS, internal_attrs) || !xx_archive_record_set_meta_u64(rec, XX_META_ID_FLAGS, flags) ||
        !xx_archive_record_set_meta_u64(rec, XX_META_ID_VERSION_NEEDED, version_needed) ||
        !xx_archive_record_set_meta_u64(rec, XX_META_ID_VERSION_MADE_BY, version_made_by) ||
        !xx_archive_record_set_meta_u64(rec, XX_META_ID_DISK_NUMBER_START, disk_number_start) ||
        !xx_archive_record_set_meta_i64(rec, XX_META_ID_RELATIVE_OFFSET_LOCAL_HEADER, rel_offset) ||
        !xx_archive_record_set_meta_u64(rec, XX_META_ID_LAST_MOD_TIME, last_mod_time) || !xx_archive_record_set_meta_u64(rec, XX_META_ID_LAST_MOD_DATE, last_mod_date) ||
        !xx_archive_record_set_meta_bool(rec, XX_META_ID_IS_ENCRYPTED, (flags & 1) != 0))
        goto parse_failed;

    /* Read extra field */
    if (extra_len > 0) {
        uint8_t stack_ebuf[256];
        uint8_t *ebuf = (extra_len <= sizeof(stack_ebuf)) ? stack_ebuf : (uint8_t *)xx_mem_alloc(extra_len);
        xx_var evar;
        bool extra_ok;
        if (!ebuf) goto parse_failed;
        if (entry_ptr) {
            xx_rt_memcpy(ebuf, entry_ptr + 46 + fn_len, extra_len);
        } else {
            if (!xx_zip_read_exact_at(device, curr_offset + 46 + fn_len, ebuf, extra_len)) {
                if (ebuf != stack_ebuf) xx_mem_free(ebuf);
                goto parse_failed;
            }
        }
        xx_var_init(&evar);
        extra_ok = xx_var_set_bytes(&evar, ebuf, extra_len) && xx_archive_record_set_meta(rec, XX_META_ID_EXTRA_FIELD, &evar);
        xx_var_cleanup(&evar);
        if (ebuf != stack_ebuf) xx_mem_free(ebuf);
        if (!extra_ok) goto parse_failed;
    }

    /* Read comment */
    if (comment_len > 0) {
        if (comment_len < sizeof(stack_comment)) {
            cbuf = stack_comment;
        } else {
            cbuf = (char *)xx_mem_alloc(comment_len + 1);
            cbuf_is_alloc = true;
        }
        if (!cbuf) goto parse_failed;
        if (entry_ptr) {
            xx_rt_memcpy(cbuf, entry_ptr + 46 + fn_len + extra_len, comment_len);
        } else {
            if (!xx_zip_read_exact_at(device, curr_offset + 46 + fn_len + extra_len, cbuf, comment_len)) {
                goto parse_failed;
            }
        }
        cbuf[comment_len] = '\0';
        if (xx_rt_memchr(cbuf, '\0', comment_len) != NULL) {
            goto parse_failed;
        }
        bool comment_ok = xx_archive_record_set_meta_str(rec, XX_META_ID_COMMENT, cbuf);
        if (cbuf_is_alloc) {
            xx_mem_free(cbuf);
            cbuf_is_alloc = false;
        }
        if (!comment_ok) goto parse_failed;
    }

    if (entry_size_out) *entry_size_out = total_entry_size;
    return true;

parse_failed:
    if (fn_buf_is_alloc) xx_mem_free(fn_buf);
    if (cbuf_is_alloc) xx_mem_free(cbuf);
    xx_archive_record_cleanup(rec);
    xx_archive_record_init(rec);
    return false;
}

bool xx_zip_resolve_record_data_offset_ex(xx_zip *zip, xx_archive_record *rec, uint8_t *magic, bool *has_magic)
{
    if (has_magic) *has_magic = false;
    if (!zip || !zip->format.device || !rec) {
        return false;
    }
    if (rec->data_offset >= 0) {
        return true;
    }
    int64_t local_offset = rec->header_offset;
    int64_t dev_size = xx_io_total_size(zip->format.device);
    if (local_offset >= 0 && local_offset <= dev_size - 30) {
        const uint8_t *buf = NULL;
        size_t avail = 0;
        uint8_t stack_buf[256];

        /* Check if local_offset is already in cached block */
        if (zip->lhdr_cache && local_offset >= zip->lhdr_cache_offset && local_offset + 30 <= zip->lhdr_cache_offset + (int64_t)zip->lhdr_cache_size) {
            size_t rel = (size_t)(local_offset - zip->lhdr_cache_offset);
            buf = zip->lhdr_cache + rel;
            avail = zip->lhdr_cache_size - rel;
        } else {
            /* Try allocating 128 KB cache buffer on first miss */
            if (!zip->lhdr_cache) {
                zip->lhdr_cache = (uint8_t *)xx_mem_alloc(131072);
                zip->lhdr_cache_offset = -1;
                zip->lhdr_cache_size = 0;
            }
            if (zip->lhdr_cache) {
                size_t to_fetch = 131072;
                if ((int64_t)to_fetch > dev_size - local_offset) {
                    to_fetch = (size_t)(dev_size - local_offset);
                }
                if (xx_io_read_at(zip->format.device, local_offset, zip->lhdr_cache, to_fetch)) {
                    zip->lhdr_cache_offset = local_offset;
                    zip->lhdr_cache_size = to_fetch;
                    buf = zip->lhdr_cache;
                    avail = to_fetch;
                }
            }
            if (!buf) {
                size_t to_read = sizeof(stack_buf);
                if ((int64_t)to_read > dev_size - local_offset) {
                    to_read = (size_t)(dev_size - local_offset);
                }
                if (xx_io_read_at(zip->format.device, local_offset, stack_buf, to_read)) {
                    buf = stack_buf;
                    avail = to_read;
                }
            }
        }

        if (!buf || avail < 30) {
            return false;
        }

        uint32_t loc_sig = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) | ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
        if (loc_sig == XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE) {
            uint16_t loc_fn_len = (uint16_t)((uint16_t)buf[26] | ((uint16_t)buf[27] << 8));
            uint16_t loc_extra_len = (uint16_t)((uint16_t)buf[28] | ((uint16_t)buf[29] << 8));
            int64_t loc_hdr_size = 30 + (int64_t)loc_fn_len + (int64_t)loc_extra_len;
            if (loc_hdr_size > dev_size - local_offset || (uint64_t)rec->compressed_size > (uint64_t)(dev_size - local_offset - loc_hdr_size)) {
                return false;
            }
            rec->header_size = loc_hdr_size;
            rec->data_offset = local_offset + loc_hdr_size;
            if (magic && has_magic) {
                if (loc_hdr_size + 4 <= (int64_t)avail) {
                    xx_rt_memcpy(magic, buf + loc_hdr_size, 4);
                    *has_magic = true;
                } else if (local_offset + loc_hdr_size + 4 <= dev_size) {
                    if (xx_io_read_at(zip->format.device, local_offset + loc_hdr_size, magic, 4)) {
                        *has_magic = true;
                    }
                }
            }
            return true;
        }
    }
    return false;
}

bool xx_zip_resolve_record_data_offset(xx_zip *zip, xx_archive_record *rec)
{
    return xx_zip_resolve_record_data_offset_ex(zip, rec, NULL, NULL);
}

static bool xx_zip_get_u64_limit(const Abstractformat *format, const xx_list_s *options, uint32_t meta_id, bool *present, uint64_t *limit)
{
    const xx_var *value;
    int64_t signed_value;
    if (!present || !limit) {
        return false;
    }
    *present = false;
    *limit = 0U;
    value = xx_format_resolve_extra_parameter(format, options, meta_id);
    if (!value) {
        return true;
    }
    *present = true;
    switch ((xx_var_type_t)value->type) {
        case XX_VAR_TYPE_UINT8:
        case XX_VAR_TYPE_UINT16:
        case XX_VAR_TYPE_UINT32:
        case XX_VAR_TYPE_UINT64: *limit = xx_var_get_u64(value); return true;
        case XX_VAR_TYPE_INT8:
        case XX_VAR_TYPE_INT16:
        case XX_VAR_TYPE_INT32:
        case XX_VAR_TYPE_INT64:
            signed_value = xx_var_get_i64(value);
            if (signed_value < 0) {
                return false;
            }
            *limit = (uint64_t)signed_value;
            return true;
        default: return false;
    }
}

static bool xx_zip_add_memory(uint64_t *total, uint64_t amount)
{
    if (!total || *total > UINT64_MAX - amount) {
        return false;
    }
    *total += amount;
    return true;
}

static bool xx_zip_method_uses_member_buffers(uint16_t method)
{
    return method == 10U || method == 16U || method == 94U || method == 96U || method == 97U;
}

/* Concrete members share their whole-member allocation budget with method-92
 * reference lookup. Encrypted dispatch budgets its own buffers separately. */
static bool xx_zip_check_unencrypted_allocation_budget(const Abstractformat *format, const xx_list_s *options, const xx_archive_record *record, xx_pd_struct *pd)
{
    bool present;
    uint64_t limit, required = 0U, unpacked;
    uint16_t method;
    if (!format || !record) return false;
    if (!xx_zip_get_u64_limit(format, options, XX_META_ID_OPT_MEMORY_LIMIT, &present, &limit)) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZIP extraction limits must be nonnegative integers");
        return false;
    }
    if (!present || xx_archive_record_get_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false)) return true;
    method = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, 0);
    if (!xx_zip_method_uses_member_buffers(method)) return true;
    unpacked = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, 0);
    /* A zero-byte ZIP member with no payload returns before allocation. */
    if (record->compressed_size == 0 && unpacked == 0U) return true;
    if (record->compressed_size < 0 || !xx_zip_add_memory(&required, (uint64_t)record->compressed_size) || !xx_zip_add_memory(&required, unpacked ? unpacked : 1U) ||
        required > limit) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ZIP extraction exceeds the configured memory limit");
        return false;
    }
    return true;
}

typedef struct xx_zip_stream_state {
    int64_t curr_offset;
    uint64_t current_index;
    uint64_t total_records;
    bool annotate_zipcrypto;
    xx_zip_window window; /* local headers of a local run */
} xx_zip_stream_state;

static void xx_zip_stream_state_free(void *ptr)
{
    xx_zip_stream_state *state = (xx_zip_stream_state *)ptr;
    if (!state) return;
    xx_mem_free(state->window.data);
    xx_mem_free(state);
}

#if !defined(XXFC_PROFILE_APK_EMUL)
/* Defined with the ZipCrypto recovery helpers below. Surfaces a recovered
 * key-state credential on an encrypted member for list-time reporting. */
static void xx_zip_zipcrypto_annotate(xx_zip *zip, xx_archive_record_state *state, xx_pd_struct *pd);
#endif

static xx_archive_record_state *xx_zip_create_archive_records_reading_impl(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd,
                                                                          bool annotate_zipcrypto)
{
    if (!self || !self->device || !xx_format_handle_split_format(self, pd)) {
        return NULL;
    }
    if (!self->base_info_handled) {
        if (!xx_format_handle_base_info(self, pd)) {
            return NULL;
        }
    }
    if (!self->is_valid) {
        return NULL;
    }

    xx_zip *zip = (xx_zip *)self;
    int pd_level = -1;
    xx_archive_record_state *state = (xx_archive_record_state *)xx_mem_alloc(sizeof(xx_archive_record_state));
    if (!state) {
        return NULL;
    }
    xx_archive_record_state_init(state, self);

    /* Copy options if supplied */
    if (options && options->count > 0) {
        for (size_t i = 0; i < options->count; ++i) {
            const xx_meta *opt_item = (const xx_meta *)xx_list_at((const xx_list_t *)options, i);
            if (opt_item) {
                xx_meta new_opt;
                xx_meta_init(&new_opt, opt_item->meta_id);
                if (!xx_var_copy(&new_opt.var, &opt_item->var) || !xx_list_append(&state->options, &new_opt)) {
                    xx_meta_cleanup(&new_opt);
                    xx_archive_record_state_free(state);
                    return NULL;
                }
            }
        }
    }

    xx_zip_stream_state *zstate = (xx_zip_stream_state *)xx_mem_alloc(sizeof(xx_zip_stream_state));
    if (!zstate) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    xx_mem_zero(zstate, sizeof(xx_zip_stream_state));
    zstate->curr_offset = xx_zip_is_local_run(zip) ? self->base_address : zip->cd_offset;
    zstate->current_index = 0;
    zstate->total_records = zip->number_of_records;
    zstate->annotate_zipcrypto = annotate_zipcrypto;

    state->internal_state = zstate;
    state->free_internal = xx_zip_stream_state_free;
    state->total_records = (int64_t)zip->number_of_records;
    state->current_index = -1;
    state->has_record = false;

    if (pd) {
        pd_level = xx_pd_enter_level(pd, zip->number_of_records, "Reading ZIP records");
    }

    if (zip->number_of_records > 0 && zip->cd_offset >= 0 && zip->cd_size > 0 && zip->cd_size <= 32 * 1024 * 1024) {
        if (!zip->cd_cache) {
            zip->cd_cache = (uint8_t *)xx_mem_alloc((size_t)zip->cd_size);
            if (zip->cd_cache) {
                if (!xx_zip_read_exact_at(self->device, zip->cd_offset, zip->cd_cache, (size_t)zip->cd_size)) {
                    xx_mem_free(zip->cd_cache);
                    zip->cd_cache = NULL;
                }
            }
        }
    }

    if (zip->number_of_records > 0 && (zip->cd_offset >= 0 || xx_zip_is_local_run(zip))) {
        int64_t dev_size = xx_io_total_size(self->device);
        int64_t entry_size = 0;
        if (!(xx_zip_is_local_run(zip) ? xx_zip_parse_local_entry(zip, &zstate->window, zstate->curr_offset, &state->current_record, &entry_size, pd)
                                       : xx_zip_parse_cd_entry(zip, self->device, dev_size, zstate->curr_offset, &state->current_record, &entry_size))) {
            xx_pd_leave_level(pd, pd_level);
            xx_archive_record_state_free(state);
            return NULL;
        }
        if (xx_pd_is_stopped(pd)) {
            xx_pd_leave_level(pd, pd_level);
            xx_archive_record_state_free(state);
            return NULL;
        }
        state->has_record = true;
        state->current_index = 0;
        zstate->curr_offset += entry_size;
        if (pd_level >= 0) {
            xx_pd_set_current(pd, pd_level, 1);
        }
    }
    xx_pd_leave_level(pd, pd_level);

#if !defined(XXFC_PROFILE_APK_EMUL)
    if (zstate->annotate_zipcrypto) xx_zip_zipcrypto_annotate(zip, state, pd);
#endif
    return state;
}

xx_archive_record_state *xx_zip_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    return xx_zip_create_archive_records_reading_impl(self, options, pd, true);
}

const xx_archive_record *xx_zip_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    if (!state || !state->has_record) {
        return NULL;
    }
    return &state->current_record;
}

bool xx_zip_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    if (!self || !self->device || !state || !state->internal_state || xx_pd_is_stopped(pd)) {
        return false;
    }
    xx_zip_stream_state *zstate = (xx_zip_stream_state *)state->internal_state;
    int pd_level = xx_pd_enter_level(pd, zstate->total_records, "Reading ZIP records");
    if (pd_level >= 0) {
        xx_pd_set_current(pd, pd_level, zstate->current_index + 1U);
    }

    /* Clean up the current record */
    if (state->has_record) {
        xx_archive_record_cleanup(&state->current_record);
        xx_archive_record_init(&state->current_record);
        state->has_record = false;
    }

    {
        uint64_t next_index = zstate->current_index + 1U;
        if (next_index >= zstate->total_records) {
            xx_pd_leave_level(pd, pd_level);
            return false;
        }

        if (pd && xx_pd_is_stopped(pd)) {
            xx_pd_leave_level(pd, pd_level);
            return false;
        }

        {
            int64_t dev_size = xx_io_total_size(self->device);
            int64_t entry_size = 0;
            if (!(xx_zip_is_local_run((xx_zip *)self) ? xx_zip_parse_local_entry((xx_zip *)self, &zstate->window, zstate->curr_offset, &state->current_record,
                                                                                 &entry_size, pd)
                                                      : xx_zip_parse_cd_entry((xx_zip *)self, self->device, dev_size, zstate->curr_offset, &state->current_record,
                                                                              &entry_size))) {
                if (!xx_pd_is_stopped(pd)) ((xx_zip *)self)->directory_damaged = true;
                xx_pd_leave_level(pd, pd_level);
                return false;
            }
            if (xx_pd_is_stopped(pd)) {
                xx_archive_record_cleanup(&state->current_record);
                xx_archive_record_init(&state->current_record);
                xx_pd_leave_level(pd, pd_level);
                return false;
            }

            zstate->current_index = next_index;
            state->has_record = true;
            state->current_index = (int64_t)next_index;
            zstate->curr_offset += entry_size;
        }

        if (pd_level >= 0) {
            xx_pd_set_current(pd, pd_level, next_index + 1U);
        }
    }

    xx_pd_leave_level(pd, pd_level);
#if !defined(XXFC_PROFILE_APK_EMUL)
    if (zstate->annotate_zipcrypto) xx_zip_zipcrypto_annotate((xx_zip *)self, state, pd);
#endif
    return true;
}

typedef struct xx_zip_aes_info_s {
    uint16_t vendor_version;
    uint8_t strength;
    uint16_t compression_method;
} xx_zip_aes_info;

typedef struct xx_zip_password_s {
    const uint8_t *bytes;
    size_t size;
    char *owned_utf8;
} xx_zip_password;

typedef struct xx_zip_buffer_sink_s {
    uint8_t *buffer;
    size_t capacity;
    size_t position;
} xx_zip_buffer_sink;

typedef struct xx_zip_verify_sink_s {
    uint32_t crc;
    uint64_t position;
    xx_io_device *target;
} xx_zip_verify_sink;

typedef struct xx_zip_limit_sink_s {
    xx_io_device *target;
    uint64_t limit;
    uint64_t position;
    xx_pd_struct *pd;
} xx_zip_limit_sink;

static uint16_t xx_zip_read_le16_bytes(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

#if !defined(XXFC_PROFILE_APK_EMUL)
static bool xx_zip_parse_aes_extra(const xx_archive_record *record, xx_zip_aes_info *info)
{
    const xx_var *extra_var;
    const uint8_t *extra;
    size_t extra_size = 0;
    size_t offset = 0;

    if (!record || !info) {
        return false;
    }
    extra_var = xx_archive_record_find_meta(record, XX_META_ID_EXTRA_FIELD);
    extra = extra_var ? (const uint8_t *)xx_var_get_bytes(extra_var, &extra_size) : NULL;

    while (extra && offset + 4U <= extra_size) {
        uint16_t tag = xx_zip_read_le16_bytes(extra + offset);
        uint16_t field_size = xx_zip_read_le16_bytes(extra + offset + 2U);
        const uint8_t *field;
        offset += 4U;
        if ((size_t)field_size > extra_size - offset) {
            return false;
        }
        field = extra + offset;
        if (tag == 0x9901U) {
            if (field_size < 7U || field[2] != 'A' || field[3] != 'E') {
                return false;
            }
            info->vendor_version = xx_zip_read_le16_bytes(field);
            info->strength = field[4];
            info->compression_method = xx_zip_read_le16_bytes(field + 5U);
            return (info->vendor_version == 1U || info->vendor_version == 2U) && xx_winzip_aes_key_size(info->strength) != 0U;
        }
        offset += field_size;
    }
    return false;
}

static bool xx_zip_get_password(const Abstractformat *format, const xx_list_s *options, xx_zip_password *password)
{
    const xx_var *value;

    if (!password) {
        return false;
    }
    xx_mem_zero(password, sizeof(*password));
    value = xx_format_resolve_extra_parameter(format, options, XX_META_ID_OPT_PASSWORD);
    if (!value) {
        return false;
    }

    if (value->type == XX_VAR_TYPE_BYTES || value->type == XX_VAR_TYPE_BYTES_VIEW) {
        password->bytes = (const uint8_t *)xx_var_get_bytes(value, &password->size);
        return password->bytes != NULL || password->size == 0U;
    }
    if (value->type == XX_VAR_TYPE_STRING || value->type == XX_VAR_TYPE_STRING_VIEW) {
        password->bytes = (const uint8_t *)xx_var_get_str(value);
        password->size = value->val.str.len;
        return password->bytes != NULL || password->size == 0U;
    }
    if (value->type == XX_VAR_TYPE_WSTRING || value->type == XX_VAR_TYPE_WSTRING_VIEW) {
        const wchar_t *wide = xx_var_get_wstr(value);
        size_t wide_size = value->val.wstr.len;
        wchar_t *terminated;
        if ((!wide && wide_size != 0U) || wide_size > (SIZE_MAX / sizeof(wchar_t)) - 1U) {
            return false;
        }
        terminated = (wchar_t *)xx_mem_alloc((wide_size + 1U) * sizeof(wchar_t));
        if (!terminated) {
            return false;
        }
        if (wide_size > 0U) {
            xx_mem_copy(terminated, wide, wide_size * sizeof(wchar_t));
        }
        terminated[wide_size] = L'\0';
        password->owned_utf8 = xx_str_unicode_to_utf8(terminated);
        xx_mem_zero(terminated, (wide_size + 1U) * sizeof(wchar_t));
        xx_mem_free(terminated);
        if (!password->owned_utf8) {
            return false;
        }
        password->bytes = (const uint8_t *)password->owned_utf8;
        password->size = xx_str_len(password->owned_utf8);
        return true;
    }
    return false;
}

static void xx_zip_cleanup_password(xx_zip_password *password)
{
    if (!password) {
        return;
    }
    if (password->owned_utf8) {
        xx_mem_zero(password->owned_utf8, password->size);
        xx_str_free(password->owned_utf8);
    }
    xx_mem_zero(password, sizeof(*password));
}

#endif

static bool xx_zip_read_exact_at(xx_io_device *device, int64_t offset, void *buffer, size_t size)
{
    uint8_t *bytes = (uint8_t *)buffer;
    size_t done = 0;
    size_t capacity = xx_get_file_buffer_size();

    if (!device || offset < 0 || (!buffer && size != 0U) || xx_io_seek64(device, offset, SEEK_SET) != 0) {
        return false;
    }
    while (done < size) {
        size_t chunk = size - done < capacity ? size - done : capacity;
        ssize_t amount;
        if (chunk > (SIZE_MAX >> 1U)) chunk = SIZE_MAX >> 1U;
        amount = xx_io_read(device, bytes + done, chunk);
        if (amount <= 0 || (size_t)amount > chunk) {
            return false;
        }
        done += (size_t)amount;
    }
    return true;
}

static bool xx_zip_read_exact_at_progress(xx_io_device *device, int64_t offset, void *buffer, size_t size, xx_pd_struct *pd)
{
    uint8_t *bytes = (uint8_t *)buffer;
    size_t done = 0;
    size_t capacity = xx_get_file_buffer_size();
    if (!device || (!buffer && size != 0U) || offset < 0 || xx_pd_is_stopped(pd) || xx_io_seek64(device, offset, SEEK_SET) != 0) {
        return false;
    }
    while (done < size) {
        size_t chunk = size - done;
        ssize_t amount;
        if (xx_pd_is_stopped(pd)) {
            return false;
        }
        if (chunk > capacity) {
            chunk = capacity;
        }
        if (chunk > (SIZE_MAX >> 1U)) chunk = SIZE_MAX >> 1U;
        amount = xx_io_read(device, bytes + done, chunk);
        if (amount <= 0 || (size_t)amount > chunk) {
            return false;
        }
        done += (size_t)amount;
    }
    return !xx_pd_is_stopped(pd);
}

#if !defined(XXFC_PROFILE_APK_EMUL) && (!defined(XXFC_ARCHIVE_WRITE_TAR_ONLY) || !XXFC_ARCHIVE_WRITE_TAR_ONLY)
static bool xx_zip_write_exact(xx_io_device *device, const void *buffer, size_t size)
{
    const uint8_t *bytes = (const uint8_t *)buffer;
    size_t done = 0;
    size_t capacity = xx_get_file_buffer_size();

    if (!device || (!buffer && size != 0U)) {
        return false;
    }
    while (done < size) {
        size_t chunk = size - done < capacity ? size - done : capacity;
        ssize_t amount;
        if (chunk > (SIZE_MAX >> 1U)) chunk = SIZE_MAX >> 1U;
        amount = xx_io_write(device, bytes + done, chunk);
        if (amount <= 0 || (size_t)amount > chunk) {
            return false;
        }
        done += (size_t)amount;
    }
    return true;
}
#endif

static bool xx_zip_write_exact_progress(xx_io_device *device, const void *buffer, size_t size, xx_pd_struct *pd)
{
    const uint8_t *bytes = (const uint8_t *)buffer;
    size_t done = 0;
    size_t capacity = xx_get_file_buffer_size();
    if (!device || (!buffer && size != 0U)) {
        return false;
    }
    while (done < size) {
        size_t chunk = size - done;
        ssize_t amount;
        if (xx_pd_is_stopped(pd)) {
            return false;
        }
        if (chunk > capacity) {
            chunk = capacity;
        }
        if (chunk > (SIZE_MAX >> 1U)) chunk = SIZE_MAX >> 1U;
        amount = xx_io_write(device, bytes + done, chunk);
        if (amount <= 0 || (size_t)amount > chunk) {
            return false;
        }
        done += (size_t)amount;
    }
    return !xx_pd_is_stopped(pd);
}

static bool xx_zip_crc32_progress(const void *buffer, size_t size, uint32_t *crc, xx_pd_struct *pd)
{
    const uint8_t *bytes = (const uint8_t *)buffer;
    xx_crc_context context;
    size_t done = 0;
    if ((!buffer && size != 0U) || !crc || !xx_crc_context_init_type(&context, XX_CRC_TYPE_CRC32)) {
        return false;
    }
    while (done < size) {
        size_t chunk = size - done;
        if (xx_pd_is_stopped(pd)) {
            return false;
        }
        if (chunk > 65536U) {
            chunk = 65536U;
        }
        xx_crc_context_update(&context, bytes + done, chunk);
        done += chunk;
    }
    if (xx_pd_is_stopped(pd)) {
        return false;
    }
    *crc = (uint32_t)xx_crc_context_final(&context);
    return true;
}

static ssize_t xx_zip_buffer_sink_write(xx_io_device *device, const void *buffer, size_t size)
{
    xx_zip_buffer_sink *sink;
    if (!device || !device->priv || (!buffer && size != 0U)) {
        return -1;
    }
    sink = (xx_zip_buffer_sink *)device->priv;
    if (size > sink->capacity - sink->position) {
        return -1;
    }
    if (size > 0U) {
        xx_mem_copy(sink->buffer + sink->position, buffer, size);
        sink->position += size;
    }
    return (ssize_t)size;
}

static int64_t xx_zip_buffer_sink_size(xx_io_device *device)
{
    const xx_zip_buffer_sink *sink;
    if (!device || !device->priv) {
        return -1;
    }
    sink = (const xx_zip_buffer_sink *)device->priv;
#if SIZE_MAX > INT64_MAX
    if (sink->position > (size_t)INT64_MAX) {
        return -1;
    }
#endif
    return (int64_t)sink->position;
}

static void xx_zip_init_buffer_sink(xx_io_device *device, xx_zip_buffer_sink *sink, uint8_t *buffer, size_t capacity)
{
    xx_mem_zero(device, sizeof(*device));
    xx_mem_zero(sink, sizeof(*sink));
    sink->buffer = buffer;
    sink->capacity = capacity;
    device->write = xx_zip_buffer_sink_write;
    device->total_size = xx_zip_buffer_sink_size;
    device->get_total_size = xx_zip_buffer_sink_size;
    device->size = xx_zip_buffer_sink_size;
    device->priv = sink;
}

static ssize_t xx_zip_verify_sink_write(xx_io_device *device, const void *buffer, size_t size)
{
    xx_zip_verify_sink *sink;
    ssize_t written;
    if (!device || !device->priv || (!buffer && size != 0U) || size > (size_t)PTRDIFF_MAX) {
        return -1;
    }
    sink = (xx_zip_verify_sink *)device->priv;
    if ((uint64_t)size > (uint64_t)INT64_MAX - sink->position) {
        return -1;
    }
    /* A real extraction target can accept a short prefix. CRC and count
     * only bytes it actually accepted, so a caller's retry cannot count any
     * byte twice or authenticate bytes that were never written. */
    written = sink->target ? xx_io_write(sink->target, buffer, size) : (ssize_t)size;
    if (written < 0 || (size_t)written > size) return -1;
    if (written > 0) {
        sink->crc = xx_crc32_calc(sink->crc, buffer, (size_t)written);
        sink->position += (uint64_t)written;
    }
    return written;
}

static int64_t xx_zip_verify_sink_size(xx_io_device *device)
{
    const xx_zip_verify_sink *sink;
    if (!device || !device->priv) {
        return -1;
    }
    sink = (const xx_zip_verify_sink *)device->priv;
    return (int64_t)sink->position;
}

static bool xx_zip_init_verify_sink(xx_io_device *device, xx_zip_verify_sink *sink)
{
    if (!device || !sink) {
        return false;
    }
    xx_mem_zero(device, sizeof(*device));
    xx_mem_zero(sink, sizeof(*sink));
    device->write = xx_zip_verify_sink_write;
    device->total_size = xx_zip_verify_sink_size;
    device->get_total_size = xx_zip_verify_sink_size;
    device->size = xx_zip_verify_sink_size;
    device->priv = sink;
    return true;
}

static ssize_t xx_zip_limit_sink_write(xx_io_device *device, const void *buffer, size_t size)
{
    xx_zip_limit_sink *sink;
    ssize_t written;
    if (!device || !device->priv || (!buffer && size != 0U) || size > (size_t)PTRDIFF_MAX) {
        return -1;
    }
    sink = (xx_zip_limit_sink *)device->priv;
    if (!sink->target || xx_pd_is_stopped(sink->pd) || (uint64_t)size > sink->limit - sink->position) {
        return -1;
    }
    written = xx_io_write(sink->target, buffer, size);
    if (written <= 0 || (size_t)written > size) {
        return written;
    }
    sink->position += (uint64_t)written;
    return written;
}

static int64_t xx_zip_limit_sink_size(xx_io_device *device)
{
    const xx_zip_limit_sink *sink;
    if (!device || !device->priv) {
        return -1;
    }
    sink = (const xx_zip_limit_sink *)device->priv;
    return (int64_t)sink->position;
}

static void xx_zip_init_limit_sink(xx_io_device *device, xx_zip_limit_sink *sink, xx_io_device *target, uint64_t limit, xx_pd_struct *pd)
{
    xx_mem_zero(device, sizeof(*device));
    xx_mem_zero(sink, sizeof(*sink));
    sink->target = target;
    sink->limit = limit;
    sink->pd = pd;
    device->write = xx_zip_limit_sink_write;
    device->total_size = xx_zip_limit_sink_size;
    device->get_total_size = xx_zip_limit_sink_size;
    device->size = xx_zip_limit_sink_size;
    device->priv = sink;
}

/* ZIP method 95 carries a complete XZ stream. Expose only the compressed
 * member's byte range to the existing native XZ reader. */
#if !defined(XXFC_PROFILE_APK_EMUL)
typedef struct xx_zip_xz_window_s {
    xx_io_device *source;
    int64_t offset, length, position;
} xx_zip_xz_window;

static ssize_t xx_zip_xz_window_read(xx_io_device *device, void *buffer, size_t count)
{
    xx_zip_xz_window *window = (xx_zip_xz_window *)device->priv;
    int64_t saved;
    ssize_t result;
    if (!window || !buffer || window->position < 0 || window->position > window->length) return -1;
    if (count > (size_t)(window->length - window->position)) count = (size_t)(window->length - window->position);
    if (!count) return 0;
    saved = xx_io_tell(window->source);
    if (saved < 0 || xx_io_seek64(window->source, window->offset + window->position, SEEK_SET)) return -1;
    result = xx_io_read(window->source, buffer, count);
    if (xx_io_seek64(window->source, saved, SEEK_SET)) return -1;
    if (result > 0 && (size_t)result <= count) window->position += result;
    return result;
}

static int xx_zip_xz_window_seek(xx_io_device *device, int64_t offset, int whence)
{
    xx_zip_xz_window *window = (xx_zip_xz_window *)device->priv;
    int64_t base;
    if (!window) return -1;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = window->position;
    else if (whence == SEEK_END) base = window->length;
    else return -1;
    if (offset < -base || offset > window->length - base) return -1;
    window->position = base + offset;
    return 0;
}

static int64_t xx_zip_xz_window_tell(xx_io_device *device)
{
    xx_zip_xz_window *window = (xx_zip_xz_window *)device->priv;
    return window ? window->position : -1;
}

static int64_t xx_zip_xz_window_size(xx_io_device *device)
{
    xx_zip_xz_window *window = (xx_zip_xz_window *)device->priv;
    return window ? window->length : -1;
}

static bool xx_zip_xz_unpack(xx_io_device *source, int64_t offset, int64_t length, xx_io_device *destination, uint64_t expected, xx_pd_struct *pd)
{
    xx_zip_xz_window window;
    xx_io_device bounded;
    xx_xz xz;
    bool result;
    if (!source || !destination || offset < 0 || length < 32 || offset > INT64_MAX - length) return false;
    xx_mem_zero(&window, sizeof(window));
    xx_mem_zero(&bounded, sizeof(bounded));
    window.source = source;
    window.offset = offset;
    window.length = length;
    bounded.read = xx_zip_xz_window_read;
    bounded.seek64 = xx_zip_xz_window_seek;
    bounded.tell = xx_zip_xz_window_tell;
    bounded.total_size = xx_zip_xz_window_size;
    bounded.priv = &window;
    xx_xz_init(&xz, &bounded, 0);
    result = xx_xz_unpack_to_device(&xz, destination, pd) && xz.uncompressed_size == expected && xz.format.format_size == length;
    xx_xz_destroy(&xz);
    return result;
}

/* ZIP method 10 is the standalone PKWARE DCL stream, not ZIP method 6's
 * tree-prefixed Implode stream. Keep this in-memory decoder bounded while
 * checking the DCL terminator and exact compressed/uncompressed extents. */
static bool xx_zip_dcl_unpack(xx_io_device *source, int64_t source_offset, int64_t compressed_size, uint64_t plain_size, xx_io_device *destination, xx_pd_struct *pd)
{
    const size_t limit = 64U * 1024U * 1024U;
    uint8_t *compressed = NULL, *plain = NULL;
    size_t consumed = 0U, produced = 0U, written = 0U;
    int64_t cursor;
    bool ok = false;
    if (!source || !destination || source_offset < 0 || compressed_size < 3 || (uint64_t)compressed_size > limit || plain_size > limit || xx_pd_is_stopped(pd))
        return false;
    cursor = xx_io_tell(source);
    if (cursor < 0) return false;
    compressed = (uint8_t *)xx_mem_alloc((size_t)compressed_size);
    plain = (uint8_t *)xx_mem_alloc(plain_size ? (size_t)plain_size : 1U);
    if (!compressed || !plain) goto done;
    ok = xx_zip_read_exact_at_progress(source, source_offset, compressed, (size_t)compressed_size, pd) &&
         xx_dcl_scan_memory(compressed, (size_t)compressed_size, (size_t)plain_size, &consumed, &produced) && consumed == (size_t)compressed_size &&
         produced == (size_t)plain_size && xx_dcl_decode_memory(compressed, (size_t)compressed_size, plain, (size_t)plain_size, &written) &&
         written == (size_t)plain_size && !xx_pd_is_stopped(pd) && xx_zip_write_exact_progress(destination, plain, (size_t)plain_size, pd);
done:
    if (xx_io_seek64(source, cursor, SEEK_SET) != 0) ok = false;
    if (plain) xx_mem_free(plain);
    if (compressed) xx_mem_free(compressed);
    return ok && !xx_pd_is_stopped(pd);
}

/* The native media/CMPSC decoders take bounded whole-member buffers. */
#define XX_ZIP_MEMORY_CODEC_LIMIT (64U * 1024U * 1024U)
static bool xx_zip_unpack_memory_codec(xx_io_device *source, int64_t offset, int64_t packed, uint64_t unpacked, uint16_t method, xx_io_device *destination,
                                       xx_pd_struct *pd)
{
    uint8_t *input = NULL, *output = NULL;
    size_t written = 0;
    bool result = false;
    if (!source || !destination || offset < 0 || packed <= 0 || (uint64_t)packed > XX_ZIP_MEMORY_CODEC_LIMIT || unpacked > XX_ZIP_MEMORY_CODEC_LIMIT ||
        xx_pd_is_stopped(pd))
        return false;
    input = (uint8_t *)xx_mem_alloc((size_t)packed);
    output = (uint8_t *)xx_mem_alloc(unpacked ? (size_t)unpacked : 1U);
    if (!input || !output || !xx_zip_read_exact_at_progress(source, offset, input, (size_t)packed, pd)) goto done;
    if (method == 16U) result = xx_cmpsc_zip_decode_memory(input, (size_t)packed, output, (size_t)unpacked, &written, pd);
#if !defined(XXFC_PROFILE_DIE_ENGINE)
    else if (method == 94U) result = xx_packmp3_decompress_memory(input, (size_t)packed, output, (size_t)unpacked, &written);
    else if (method == 96U) result = xx_winzipjpeg_decompress_memory(input, (size_t)packed, output, (size_t)unpacked, &written);
    else if (method == 97U) result = xx_wavpack_decompress_memory(input, (size_t)packed, output, (size_t)unpacked, &written);
#endif
    result = result && written == unpacked && !xx_pd_is_stopped(pd) && xx_zip_write_exact_progress(destination, output, written, pd);
done:
    if (output) {
        xx_mem_zero(output, unpacked ? (size_t)unpacked : 1U);
        xx_mem_free(output);
    }
    if (input) xx_mem_free(input);
    return result;
}

#endif

static bool xx_zip_method_is_supported(uint16_t method)
{
#if defined(XXFC_PROFILE_APK_EMUL)
    return method == 0 || method == 8;
#else
    switch (method) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
        case 8:
        case 9:
        case 10:
        case 12:
        case 14:
        case 16:
        case 20: /* original Zstandard method ID (APPNOTE 6.3.7) */
        case 33:
        case 93:
        case 94:
        case 95:
        case 96:
        case 97:
        case 98: return true;
        default: return false;
    }
#endif
}

static bool xx_zip_unpack_method_to_device_unchecked(xx_io_device *source, int64_t source_offset, int64_t compressed_size, uint16_t method, uint16_t flags,
                                                     uint64_t uncompressed_size, xx_io_device *destination, xx_pd_struct *pd)
{
    int64_t expected_size;

    if (!source || !destination || source_offset < 0 || compressed_size < 0 || uncompressed_size > (uint64_t)INT64_MAX || (!xx_zip_method_is_supported(method)) ||
        (compressed_size == 0 && uncompressed_size != 0U)) {
        return false;
    }
    expected_size = (int64_t)uncompressed_size;
    /* APPNOTE 4.3.8: zero-byte members have no file data. */
    if (compressed_size == 0 && uncompressed_size == 0U) return true;

#if defined(XXFC_PROFILE_APK_EMUL)
    (void)expected_size;
    (void)flags;
    if (method == 0) return (uint64_t)compressed_size == uncompressed_size && xx_store_unpack_device(source, source_offset, compressed_size, destination, pd);
    return method == 8 && xx_deflate_unpack_device(source, source_offset, compressed_size, destination, false, pd);
#else
    switch (method) {
        case 0: return (uint64_t)compressed_size == uncompressed_size && xx_store_unpack_device(source, source_offset, compressed_size, destination, pd);
        case 1: return xx_shrink_unpack_device(source, source_offset, compressed_size, destination, expected_size, pd);
        case 2:
        case 3:
        case 4:
        case 5: return xx_reduce_unpack_device(source, source_offset, compressed_size, destination, expected_size, (int)method - 1, pd);
        case 6: return xx_implode_unpack_device(source, source_offset, compressed_size, destination, expected_size, (flags & 0x0002U) != 0U, (flags & 0x0004U) != 0U, pd);
        case 8:
        case 9: return xx_deflate_unpack_device(source, source_offset, compressed_size, destination, method == 9U, pd);
        case 10: return xx_zip_dcl_unpack(source, source_offset, compressed_size, uncompressed_size, destination, pd);
        case 12: return xx_bzip2_unpack_device(source, source_offset, compressed_size, destination, pd);
        case 16:
        case 94:
        case 96:
        case 97: return xx_zip_unpack_memory_codec(source, source_offset, compressed_size, uncompressed_size, method, destination, pd);
        case 14: {
            uint8_t header[9];
            if (compressed_size < (int64_t)sizeof(header) || !xx_zip_read_exact_at(source, source_offset, header, sizeof(header)) || header[2] != XX_LZMA_PROPS_SIZE ||
                header[3] != 0U) {
                return false;
            }
            return xx_lzma_unpack_device(source, source_offset + (int64_t)sizeof(header), compressed_size - (int64_t)sizeof(header), header + 4U, XX_LZMA_PROPS_SIZE,
                                         expected_size, destination, pd);
        }
        case 33: {
            uint8_t header[XX_ZIP_LZMA2_HEADER_SIZE];
            uint8_t end_marker;
            if (compressed_size < (int64_t)(sizeof(header) + 1U) || source_offset > INT64_MAX - compressed_size ||
                !xx_zip_read_exact_at(source, source_offset, header, sizeof(header)) || xx_zip_read_le16_bytes(header) != XX_ZIP_LZMA2_VERSION ||
                xx_zip_read_le16_bytes(header + 2U) != XX_LZMA2_PROPS_SIZE || header[4] > XX_ZIP_LZMA2_MAX_PROP ||
                !xx_zip_read_exact_at(source, source_offset + compressed_size - 1, &end_marker, sizeof(end_marker)) || end_marker != 0U) {
                return false;
            }
            return xx_lzma2_unpack_device(source, source_offset + (int64_t)sizeof(header), compressed_size - (int64_t)sizeof(header), header[4], destination, pd);
        }
        case 20:
        case 93: /* Streamed, as XArchive does: memory holds the frame's window, not the member. */
            return xx_zstd_unpack_device_streaming(source, source_offset, compressed_size, destination, uncompressed_size, 0U, pd);
        case 95: return xx_zip_xz_unpack(source, source_offset, compressed_size, destination, uncompressed_size, pd);
        case 98: {
            uint8_t header[2];
            uint16_t properties;
            int order = 0;
            uint32_t memory_mb = 0;
            int restore_method = 0;
            if (compressed_size < (int64_t)sizeof(header) || !xx_zip_read_exact_at(source, source_offset, header, sizeof(header))) {
                return false;
            }
            properties = xx_zip_read_le16_bytes(header);
            if (!xx_ppmd8_parse_zip_props(properties, &order, &memory_mb, &restore_method)) {
                return false;
            }
            return xx_ppmd8_unpack_device(source, source_offset + 2, compressed_size - 2, expected_size, order, memory_mb, restore_method, destination, pd);
        }
        default: return false;
    }
#endif
}

static bool xx_zip_unpack_method_to_device(xx_io_device *source, int64_t source_offset, int64_t compressed_size, uint16_t method, uint16_t flags,
                                           uint64_t uncompressed_size, xx_io_device *destination, xx_pd_struct *pd)
{
    xx_io_device limited_device;
    xx_zip_limit_sink limited;
    if (!destination || uncompressed_size > (uint64_t)INT64_MAX) {
        return false;
    }
    xx_zip_init_limit_sink(&limited_device, &limited, destination, uncompressed_size, pd);
    return xx_zip_unpack_method_to_device_unchecked(source, source_offset, compressed_size, method, flags, uncompressed_size, &limited_device, pd) &&
           limited.position == uncompressed_size && !xx_pd_is_stopped(pd);
}

static bool xx_zip_verify_unencrypted_record(Abstractformat *format, const xx_archive_record_state *state, const xx_archive_record *record, xx_pd_struct *pd)
{
    xx_io_device destination;
    xx_zip_verify_sink sink;
    uint16_t method;
    uint16_t flags;
    uint64_t uncompressed_size;
    uint64_t expected_crc;
    if (!format || !format->device || !record || record->compressed_size < 0 || xx_pd_is_stopped(pd)) {
        return false;
    }
    if (record->data_offset < 0) {
        if (!xx_zip_resolve_record_data_offset((xx_zip *)format, (xx_archive_record *)record)) return false;
    }
    if (record->data_offset < 0) {
        return false;
    }
    method = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, 0);
    flags = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_FLAGS, 0);
    uncompressed_size = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, 0);
    expected_crc = xx_archive_record_get_meta_u64(record, XX_META_ID_CRC32, UINT64_MAX);
    if (uncompressed_size > (uint64_t)INT64_MAX || expected_crc > UINT32_MAX || !xx_zip_init_verify_sink(&destination, &sink) ||
        !(method == 92U
              ? xx_zip_unpack_reference_to_device(format, state, record, NULL, &destination, pd)
              : xx_zip_unpack_method_to_device(format->device, record->data_offset, record->compressed_size, method, flags, uncompressed_size, &destination, pd))) {
        return false;
    }
    return sink.position == uncompressed_size && sink.crc == expected_crc && !xx_pd_is_stopped(pd);
}

/* Some ZIP writers encode an empty directory with an empty Deflate stream
 * (typically 03 00). Its compressed length is therefore nonzero. Authenticate
 * that stream before publishing a directory, just as TEST authenticates files.
 * An exact zero-byte sink rejects any hidden/nonempty directory payload. */
static bool xx_zip_verify_directory_record(Abstractformat *format, const xx_archive_record *record, xx_pd_struct *pd)
{
    xx_io_device destination, verified;
    xx_zip_limit_sink sink;
    xx_zip_verify_sink checksum;
    uint16_t method;
    int64_t consumed = 0;
    if (!format || !format->device || !record || xx_pd_is_stopped(pd) || record->compressed_size < 0 ||
        xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, UINT64_MAX) != 0U ||
        xx_archive_record_get_meta_u64(record, XX_META_ID_CRC32, UINT64_MAX) != 0U || xx_archive_record_get_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false))
        return false;
    if (record->data_offset < 0) {
        if (!xx_zip_resolve_record_data_offset((xx_zip *)format, (xx_archive_record *)record)) return false;
    }
    if (record->data_offset < 0) return false;
    if (record->compressed_size == 0) return true;
    method = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, UINT16_MAX);
    if (method != 8U && method != 9U) return false;
    if (!xx_zip_init_verify_sink(&verified, &checksum)) return false;
    xx_zip_init_limit_sink(&destination, &sink, &verified, 0U, pd);
    return xx_deflate_unpack_device_ex(format->device, record->data_offset, record->compressed_size, &destination, method == 9U, 0U, NULL, 0U, &consumed, pd) &&
           consumed == record->compressed_size && sink.position == 0U && !xx_pd_is_stopped(pd);
}

static void xx_zip_normalize_record_path(char *path)
{
    if (!path) {
        return;
    }
    while (*path) {
        if (*path == '\\') {
            *path = '/';
        }
        ++path;
    }
}

static bool xx_zip_derived_name_matches(const xx_archive_record *record, const char *prefix, const char *suffix, bool single_component, bool exact)
{
    const char *name;
    const wchar_t *name_w;
    char *owned_name = NULL;
    size_t name_length;
    size_t prefix_length;
    size_t suffix_length;
    bool result = false;

    if (!record || !prefix) {
        return false;
    }
    name = xx_archive_record_get_original_name(record);
    name_w = xx_archive_record_get_original_name_w(record);
    if (name) {
        owned_name = xx_str_dup(name);
    } else if (name_w) {
        owned_name = xx_str_unicode_to_utf8(name_w);
    }
    if (!owned_name) {
        return false;
    }
    xx_zip_normalize_record_path(owned_name);
    if (exact) {
        result = xx_rt_strcmp(owned_name, prefix) == 0;
        xx_str_free(owned_name);
        return result;
    }

    name_length = xx_rt_strlen(owned_name);
    prefix_length = xx_rt_strlen(prefix);
    suffix_length = suffix ? xx_rt_strlen(suffix) : 0U;
    if (suffix && name_length > prefix_length + suffix_length && xx_rt_memcmp(owned_name, prefix, prefix_length) == 0 &&
        xx_rt_memcmp(owned_name + name_length - suffix_length, suffix, suffix_length) == 0) {
        const char *middle = owned_name + prefix_length;
        size_t middle_length = name_length - prefix_length - suffix_length;
        result = true;
        if (single_component && xx_rt_memchr(middle, '/', middle_length) != NULL) {
            result = false;
        }
    }
    xx_str_free(owned_name);
    return result;
}

static bool xx_zip_has_valid_file_impl(Abstractformat *self, const char *prefix, const char *suffix, bool single_component, bool exact, uint64_t max_size,
                                       xx_pd_struct *pd)
{
    enum {
        XX_ZIP_DERIVED_RECORD_LIMIT = 20000
    };
    xx_zip probe;
    xx_archive_record_state *state = NULL;
    bool result = false;
    uint64_t visited = 0;

    if (!self || !self->device || !prefix || !prefix[0] || (!exact && (!suffix || !suffix[0])) || max_size == 0U) {
        return false;
    }

    /* Use a plain ZIP view so a derived handle_base_info callback cannot
     * recurse while the mandatory record is being located. */
    xx_zip_init(&probe, self->device, self->base_address);
    if (!xx_zip_handle_base_info(&probe.format, pd)) {
        xx_zip_destroy(&probe);
        return false;
    }
    probe.format.base_info_handled = true;

    /* Keep the caller's progress hierarchy untouched when a matching entry is
     * found before the end of the central directory. */
    state = xx_zip_create_archive_records_reading(&probe.format, NULL, NULL);
    while (state && state->has_record && visited < (uint64_t)XX_ZIP_DERIVED_RECORD_LIMIT) {
        const xx_archive_record *record = xx_zip_get_current_archive_record(&probe.format, state);
        bool name_matches = xx_zip_derived_name_matches(record, prefix, suffix, single_component, exact);

        if (pd && xx_pd_is_stopped(pd)) {
            break;
        }
        ++visited;
        if (name_matches) {
            uint64_t unpacked_size = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, 0);
            uint64_t expected_crc = xx_archive_record_get_meta_u64(record, XX_META_ID_CRC32, UINT64_MAX);
            uint16_t method = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, UINT64_MAX);
            uint16_t flags = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_FLAGS, 0);
            int64_t packed_size = record->compressed_size;
            int64_t device_size = xx_io_total_size(self->device);

            if (record->data_offset < 0) {
                (void)xx_zip_resolve_record_data_offset((xx_zip *)self, (xx_archive_record *)record);
            }

            if (unpacked_size > 0U && unpacked_size <= max_size && unpacked_size <= (uint64_t)SIZE_MAX && packed_size > 0 && (uint64_t)packed_size <= max_size &&
                record->data_offset >= 0 && device_size >= 0 && record->data_offset <= device_size && packed_size <= device_size - record->data_offset &&
                !xx_archive_record_get_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false) && (xx_zip_method_is_supported(method) || method == 92U)) {
                uint8_t *decoded = (uint8_t *)xx_mem_alloc((size_t)unpacked_size);
                if (decoded) {
                    xx_io_device destination;
                    xx_zip_buffer_sink sink;
                    xx_zip_init_buffer_sink(&destination, &sink, decoded, (size_t)unpacked_size);
                    result = (method == 92U
                                  ? xx_zip_unpack_reference_to_device(&probe.format, state, record, NULL, &destination, pd)
                                  : xx_zip_unpack_method_to_device(self->device, record->data_offset, packed_size, method, flags, unpacked_size, &destination, pd)) &&
                             sink.position == (size_t)unpacked_size && expected_crc <= UINT32_MAX &&
                             xx_crc32(XX_CRC_TYPE_CRC32, decoded, (size_t)unpacked_size) == (uint32_t)expected_crc;
                    xx_mem_zero(decoded, (size_t)unpacked_size);
                    xx_mem_free(decoded);
                }
            }
            break;
        }
        if (!xx_zip_archive_record_move_to_next(&probe.format, state, NULL)) {
            break;
        }
    }

    if (state) {
        xx_zip_free_archive_records_reading(&probe.format, state);
    }
    xx_zip_destroy(&probe);
    return result;
}

bool xx_zip_has_valid_file(Abstractformat *self, const char *record_name, uint64_t max_size, xx_pd_struct *pd)
{
    return xx_zip_has_valid_file_impl(self, record_name, NULL, false, true, max_size, pd);
}

bool xx_zip_has_valid_file_pattern(Abstractformat *self, const char *prefix, const char *suffix, bool single_component, uint64_t max_size, xx_pd_struct *pd)
{
    return xx_zip_has_valid_file_impl(self, prefix, suffix, single_component, false, max_size, pd);
}

#if !defined(XXFC_PROFILE_APK_EMUL)

/* --- Traditional ZipCrypto key-state recovery ------------------------------
 * Legacy self-extracting archives encrypt their members with traditional
 * ZipCrypto but store no in-file password. A dictionary of known post-password
 * key-states is tried against an encrypted member's 12-byte header; a check-
 * byte match is confirmed by decrypting and decoding the member and verifying
 * its CRC-32. The confirmed key triple is cached on the reader and reused for
 * every later member, so one recovery decrypts the whole archive. Recovery
 * engages only when enabled for the reader and no supplied password works, so
 * the normal (password or unencrypted) paths are never slowed. */

static bool xx_zip_zipcrypto_confirm(xx_zip *zip, const uint8_t *envelope, size_t envelope_size, uint16_t method, uint16_t flags, uint32_t crc32, uint16_t last_mod_time,
                                     uint64_t uncompressed_size, uint32_t key0, uint32_t key1, uint32_t key2, xx_pd_struct *pd)
{
    uint8_t *compressed = NULL;
    uint8_t *plain = NULL;
    size_t compressed_capacity;
    size_t compressed_size = 0;
    size_t plain_size;
    xx_io_device *compressed_device = NULL;
    xx_io_device plain_device;
    xx_zip_buffer_sink plain_sink;
    uint32_t actual_crc;
    bool ok = false;

    (void)zip;
    if (envelope_size < XX_ZIPCRYPTO_HEADER_SIZE || !xx_zip_method_is_supported(method) || uncompressed_size > (uint64_t)SIZE_MAX) return false;
    compressed_capacity = envelope_size - XX_ZIPCRYPTO_HEADER_SIZE;
    plain_size = (size_t)uncompressed_size;
    if (compressed_capacity > XX_ZIP_MEMORY_CODEC_LIMIT || plain_size > XX_ZIP_MEMORY_CODEC_LIMIT) return false;

    compressed = (uint8_t *)xx_mem_alloc(compressed_capacity ? compressed_capacity : 1U);
    plain = (uint8_t *)xx_mem_alloc(plain_size ? plain_size : 1U);
    if (!compressed || !plain) goto done;
    if (!xx_zipcrypto_decrypt_envelope_keystate(envelope, envelope_size, key0, key1, key2, crc32, last_mod_time, (flags & 0x0008U) != 0U, compressed, compressed_capacity,
                                                &compressed_size, pd) ||
        (uint64_t)compressed_size > (uint64_t)INT64_MAX)
        goto done;
    compressed_device = xx_io_mem_open_ro(compressed, compressed_size);
    if (!compressed_device) goto done;
    xx_zip_init_buffer_sink(&plain_device, &plain_sink, plain, plain_size);
    if (!xx_zip_unpack_method_to_device(compressed_device, 0, (int64_t)compressed_size, method, flags, uncompressed_size, &plain_device, pd) ||
        plain_sink.position != plain_size)
        goto done;
    if (!xx_zip_crc32_progress(plain, plain_size, &actual_crc, pd) || actual_crc != crc32) goto done;
    ok = true;
done:
    if (compressed_device) xx_io_close(compressed_device);
    if (plain) {
        xx_mem_zero(plain, plain_size);
        xx_mem_free(plain);
    }
    if (compressed) {
        xx_mem_zero(compressed, compressed_capacity);
        xx_mem_free(compressed);
    }
    return ok;
}

/* Attempt, at most once per archive, to recover the ZipCrypto key-state. Scans
 * the central directory for the first content-bearing, decodable encrypted
 * member, reads its envelope, and tries each dictionary key-state whose header
 * check byte matches, confirming the winner by decode + CRC. The confirmed key
 * triple is cached on the reader. Returns true when a confirmed key is held.
 * Scanning the directory here (rather than trusting the member being unpacked)
 * keeps recovery order-independent, so an empty/directory member that happens
 * to come first is still decrypted from the cached key. The zc_tried guard is
 * set first, so the directory walk's own record callbacks cannot re-enter. */
static bool xx_zip_zipcrypto_ensure(xx_zip *zip, xx_pd_struct *pd)
{
    xx_archive_record_state *scan;
    const xx_archive_record *rec;
    uint8_t *envelope = NULL;
    size_t envelope_size = 0;
    uint16_t flags = 0, method = 0, last_mod_time = 0;
    uint32_t crc32 = 0;
    uint64_t uncompressed_size = 0;
    int64_t data_offset = -1, csize = 0;
    bool found = false;

    if (!zip) return false;
    if (zip->zc_have) return true;
    if (zip->zc_tried || !zip->zc_dictionary_enabled) return zip->zc_have;
    zip->zc_tried = true;

    scan = xx_zip_create_archive_records_reading(&zip->format, NULL, pd);
    if (!scan) return false;
    for (rec = xx_zip_get_current_archive_record(&zip->format, scan); rec != NULL; rec = xx_zip_get_current_archive_record(&zip->format, scan)) {
        uint16_t f = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_FLAGS, 0);
        uint16_t m = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_COMPRESSION_METHOD, 0);
        uint64_t u = xx_archive_record_get_meta_u64(rec, XX_META_ID_UNCOMPRESSED_SIZE, 0);
        int64_t c = rec->compressed_size;
        if ((f & 0x0001U) != 0U && (f & 0x0040U) == 0U && m != 99U && xx_zip_method_is_supported(m) && u > 0U && u <= (uint64_t)SIZE_MAX &&
            c >= (int64_t)XX_ZIPCRYPTO_HEADER_SIZE && (uint64_t)c <= (uint64_t)SIZE_MAX && (size_t)c - XX_ZIPCRYPTO_HEADER_SIZE <= XX_ZIP_MEMORY_CODEC_LIMIT) {
            if (rec->data_offset < 0) {
                (void)xx_zip_resolve_record_data_offset(zip, (xx_archive_record *)rec);
            }
            if (rec->data_offset >= 0) {
                flags = f;
                method = m;
                uncompressed_size = u;
                csize = c;
                crc32 = (uint32_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_CRC32, 0);
                last_mod_time = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_LAST_MOD_TIME, 0);
                data_offset = rec->data_offset;
                found = true;
                break;
            }
        }
        if (xx_pd_is_stopped(pd) || !xx_zip_archive_record_move_to_next(&zip->format, scan, pd)) break;
    }
    xx_zip_free_archive_records_reading(&zip->format, scan);
    if (!found) return false;

    envelope_size = (size_t)csize;
    envelope = (uint8_t *)xx_mem_alloc(envelope_size);
    if (envelope && xx_zip_read_exact_at_progress(zip->format.device, data_offset, envelope, envelope_size, pd)) {
        size_t start, idx = 0;
        for (start = 0; xx_zipcrypto_recover_keystate(envelope, crc32, last_mod_time, (flags & 0x0008U) != 0U, start, &idx); start = idx + 1U) {
            uint32_t k0, k1, k2;
            if (xx_pd_is_stopped(pd) || !xx_zipcrypto_keystate_lookup(idx, &k0, &k1, &k2)) break;
            if (xx_zip_zipcrypto_confirm(zip, envelope, envelope_size, method, flags, crc32, last_mod_time, uncompressed_size, k0, k1, k2, pd)) {
                zip->zc_key0 = k0;
                zip->zc_key1 = k1;
                zip->zc_key2 = k2;
                zip->zc_index = idx;
                zip->zc_have = true;
                break;
            }
        }
    }
    if (envelope) {
        xx_mem_zero(envelope, envelope_size);
        xx_mem_free(envelope);
    }
    return zip->zc_have;
}

bool xx_zip_recover_zipcrypto_keystate(xx_zip *zip, xx_pd_struct *pd)
{
    return xx_zip_zipcrypto_ensure(zip, pd);
}

/* List-time reporting: when a recovered key-state is (or becomes) available and
 * no password was supplied, surface it on each encrypted member so `xfu p` and
 * the listing report the recovered credential. Never overrides an existing
 * password (e.g. the PE self-extractor demolition path keeps its own string). */
static void xx_zip_zipcrypto_annotate(xx_zip *zip, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_archive_record *record;
    char text[64];

    if (!zip || !zip->zc_dictionary_enabled || !state || !state->has_record) return;
    record = &state->current_record;
    if (!xx_archive_record_get_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false)) return;
    if (xx_archive_record_get_meta_str(record, XX_META_ID_PASSWORD)) return;
    if (xx_format_resolve_extra_parameter(&zip->format, &state->options, XX_META_ID_OPT_PASSWORD)) return;
    if (!zip->zc_have && !xx_zip_zipcrypto_ensure(zip, pd)) return;
    if (!zip->zc_have) return;
    if (xx_rt_snprintf(text, sizeof(text), "recovered ZipCrypto key (dictionary index %lu)", (unsigned long)zip->zc_index) < 0) return;
    (void)xx_archive_record_set_meta_str(record, XX_META_ID_PASSWORD, text);
}

static bool xx_zip_unpack_encrypted_to_device(Abstractformat *format, const xx_archive_record_state *state, const xx_archive_record *record, uint16_t outer_method,
                                              uint16_t flags, xx_io_device *destination, xx_pd_struct *pd)
{
    xx_zip_password password;
    xx_zip_aes_info aes_info = {0};
    uint8_t *envelope = NULL;
    uint8_t *compressed = NULL;
    uint8_t *plain = NULL;
    size_t envelope_size = 0;
    size_t compressed_capacity = 0;
    size_t compressed_size = 0;
    size_t plain_size;
    int64_t record_compressed_size;
    uint64_t uncompressed_size;
    uint32_t expected_crc;
    uint16_t last_mod_time;
    uint16_t actual_method = outer_method;
    bool is_aes = outer_method == 99U;
    bool verify_crc = true;
    bool memory_limit_present = false;
    uint64_t memory_limit = 0U;
    uint64_t required_memory = 0U;
    bool success = false;
    bool has_password = false;
    xx_io_device *compressed_device = NULL;
    xx_io_device plain_device;
    xx_zip_buffer_sink plain_sink;

    if (!format || !format->device || !state || !record) {
        return false;
    }
    xx_mem_zero(&password, sizeof(password));
    record_compressed_size = record->compressed_size;
    uncompressed_size = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, 0);
    expected_crc = (uint32_t)xx_archive_record_get_meta_u64(record, XX_META_ID_CRC32, 0);
    last_mod_time = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_LAST_MOD_TIME, 0);

    if (record->data_offset < 0) {
        if (!xx_zip_resolve_record_data_offset((xx_zip *)format, (xx_archive_record *)record)) goto cleanup;
    }
    if (record->data_offset < 0 || record_compressed_size < 0 || (uint64_t)record_compressed_size > (uint64_t)SIZE_MAX || uncompressed_size > (uint64_t)SIZE_MAX) {
        goto cleanup;
    }
    envelope_size = (size_t)record_compressed_size;

    /* Derive all allocation sizes and enforce the optional budget before
     * reading payload bytes or allocating any whole-member buffer. */
    if (is_aes) {
        size_t salt_size;
        if (!xx_zip_parse_aes_extra(record, &aes_info)) {
            goto cleanup;
        }
        salt_size = xx_winzip_aes_salt_size(aes_info.strength);
        if (envelope_size < salt_size + XX_WINZIP_AES_PASSWORD_VERIFIER_SIZE + XX_WINZIP_AES_AUTH_CODE_SIZE) {
            goto cleanup;
        }
        compressed_capacity = envelope_size - salt_size - XX_WINZIP_AES_PASSWORD_VERIFIER_SIZE - XX_WINZIP_AES_AUTH_CODE_SIZE;
        actual_method = aes_info.compression_method;
        verify_crc = aes_info.vendor_version == 1U;
    } else {
        if ((flags & 0x0040U) != 0U || envelope_size < XX_ZIPCRYPTO_HEADER_SIZE) {
            goto cleanup;
        }
        compressed_capacity = envelope_size - XX_ZIPCRYPTO_HEADER_SIZE;
    }
    if (actual_method == 92U && compressed_capacity != XX_SHA1_DIGEST_SIZE) {
        goto cleanup;
    }
    if (xx_zip_method_uses_member_buffers(actual_method) && (compressed_capacity > XX_ZIP_MEMORY_CODEC_LIMIT || uncompressed_size > XX_ZIP_MEMORY_CODEC_LIMIT)) {
        goto cleanup;
    }
    plain_size = (size_t)uncompressed_size;
    if (!xx_zip_get_u64_limit(format, &state->options, XX_META_ID_OPT_MEMORY_LIMIT, &memory_limit_present, &memory_limit)) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZIP extraction limits must be nonnegative integers");
        goto cleanup;
    }
    if (memory_limit_present && (!xx_zip_add_memory(&required_memory, envelope_size ? (uint64_t)envelope_size : 1U) ||
                                 !xx_zip_add_memory(&required_memory, compressed_capacity ? (uint64_t)compressed_capacity : 1U) ||
                                 (actual_method != 92U && !xx_zip_add_memory(&required_memory, plain_size ? (uint64_t)plain_size : 1U)) ||
                                 (xx_zip_method_uses_member_buffers(actual_method) && (!xx_zip_add_memory(&required_memory, compressed_capacity) ||
                                                                                       !xx_zip_add_memory(&required_memory, plain_size ? (uint64_t)plain_size : 1U))) ||
                                 required_memory > memory_limit)) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ZIP extraction exceeds the configured memory limit");
        goto cleanup;
    }
    /* A supplied password is required for AES. For traditional ZipCrypto a
     * missing password is not fatal: the key-state dictionary may recover a key
     * for legacy self-extractors that store no in-file password. */
    has_password = xx_zip_get_password(format, &state->options, &password);
    if (!has_password && is_aes) {
        goto cleanup;
    }
    envelope = (uint8_t *)xx_mem_alloc(envelope_size ? envelope_size : 1U);
    if (!envelope || !xx_zip_read_exact_at_progress(format->device, record->data_offset, envelope, envelope_size, pd)) {
        goto cleanup;
    }

    if (is_aes) {
        compressed = (uint8_t *)xx_mem_alloc(compressed_capacity ? compressed_capacity : 1U);
        if (xx_pd_is_stopped(pd) || !compressed ||
            !xx_winzip_aes_decrypt_envelope_progress(envelope, envelope_size, password.bytes, password.size, aes_info.strength, compressed, compressed_capacity,
                                                     &compressed_size, pd) ||
            xx_pd_is_stopped(pd)) {
            goto cleanup;
        }
    } else {
        xx_zip *zip = (xx_zip *)format;
        bool decrypted = false;
        compressed = (uint8_t *)xx_mem_alloc(compressed_capacity ? compressed_capacity : 1U);
        if (xx_pd_is_stopped(pd) || !compressed) {
            goto cleanup;
        }
        /* 1. A confirmed key-state (CRC-verified for this archive) is
         * authoritative. Preferring it over any supplied password avoids a
         * rare header-check false accept from an unrelated password string. */
        if (zip->zc_dictionary_enabled && zip->zc_have &&
            xx_zipcrypto_decrypt_envelope_keystate(envelope, envelope_size, zip->zc_key0, zip->zc_key1, zip->zc_key2, expected_crc, last_mod_time,
                                                   (flags & 0x0008U) != 0U, compressed, compressed_capacity, &compressed_size, pd)) {
            decrypted = true;
        }
        /* 2. A genuinely supplied password (including an explicit empty one)
         * keeps the normal path unchanged when no recovered key is held. When
         * NO password was supplied we skip this: an empty-password keystream
         * passes the 1-byte header verifier ~1/256 of the time and would
         * wrongly mark the member decrypted, hiding the dictionary recovery in
         * step 3 and losing a recoverable member. */
        if (!decrypted && has_password &&
            xx_zipcrypto_decrypt_envelope_progress(envelope, envelope_size, password.bytes, password.size, expected_crc, last_mod_time, (flags & 0x0008U) != 0U,
                                                   compressed, compressed_capacity, &compressed_size, pd)) {
            decrypted = true;
        }
        /* 3. No working password: recover a key-state from the dictionary. */
        if (!decrypted && zip->zc_dictionary_enabled) {
            if (!zip->zc_have) {
                (void)xx_zip_zipcrypto_ensure(zip, pd);
            }
            if (zip->zc_have && xx_zipcrypto_decrypt_envelope_keystate(envelope, envelope_size, zip->zc_key0, zip->zc_key1, zip->zc_key2, expected_crc, last_mod_time,
                                                                       (flags & 0x0008U) != 0U, compressed, compressed_capacity, &compressed_size, pd)) {
                decrypted = true;
            }
        }
        if (!decrypted || xx_pd_is_stopped(pd)) {
            goto cleanup;
        }
    }

    if ((!xx_zip_method_is_supported(actual_method) && actual_method != 92U) || (uint64_t)compressed_size > (uint64_t)INT64_MAX) {
        goto cleanup;
    }
    if (actual_method == 92U) {
        uint8_t digest[XX_SHA1_DIGEST_SIZE];
        xx_io_device verify_device;
        xx_zip_verify_sink verify_sink;
        if (compressed_size != sizeof(digest)) {
            goto cleanup;
        }
        xx_mem_copy(digest, compressed, sizeof(digest));
        /* The reference contains only a digest. Release its decrypted envelope
         * before decoding the concrete member so its allocation budget applies
         * to the actual peak, without retaining a whole-output staging buffer. */
        xx_mem_zero(compressed, compressed_capacity);
        xx_mem_free(compressed);
        compressed = NULL;
        xx_mem_zero(envelope, envelope_size);
        xx_mem_free(envelope);
        envelope = NULL;
        if (!destination) {
            if (!xx_zip_init_verify_sink(&verify_device, &verify_sink)) {
                goto cleanup;
            }
            destination = &verify_device;
        }
        success = xx_zip_unpack_reference_to_device(format, state, record, digest, destination, pd);
        xx_mem_zero(digest, sizeof(digest));
        goto cleanup;
    }
    plain = (uint8_t *)xx_mem_alloc(plain_size ? plain_size : 1U);
    if (!plain) {
        goto cleanup;
    }
    compressed_device = xx_io_mem_open_ro(compressed, compressed_size);
    if (!compressed_device) {
        goto cleanup;
    }
    xx_zip_init_buffer_sink(&plain_device, &plain_sink, plain, plain_size);
    if (!xx_zip_unpack_method_to_device(compressed_device, 0, (int64_t)compressed_size, actual_method, flags, uncompressed_size, &plain_device, pd) ||
        plain_sink.position != plain_size) {
        goto cleanup;
    }
    if (verify_crc) {
        uint32_t actual_crc;
        if (!xx_zip_crc32_progress(plain, plain_size, &actual_crc, pd) || actual_crc != expected_crc) {
            goto cleanup;
        }
    }

    if (!destination) {
        success = true;
    } else if (xx_zip_write_exact_progress(destination, plain, plain_size, pd)) {
        success = true;
    }

cleanup:
    if (compressed_device) {
        xx_io_close(compressed_device);
    }
    if (plain) {
        xx_mem_zero(plain, (size_t)uncompressed_size);
        xx_mem_free(plain);
    }
    if (compressed) {
        xx_mem_zero(compressed, compressed_capacity);
        xx_mem_free(compressed);
    }
    if (envelope) {
        xx_mem_zero(envelope, envelope_size);
        xx_mem_free(envelope);
    }
    xx_zip_cleanup_password(&password);
    return success;
}

typedef struct xx_zip_reference_sink_s {
    xx_sha1_context sha1;
    xx_crc_context crc;
    uint64_t size;
    uint64_t limit;
    xx_pd_struct *pd;
} xx_zip_reference_sink;

static ssize_t xx_zip_reference_sink_write(xx_io_device *device, const void *buffer, size_t size)
{
    xx_zip_reference_sink *sink = device ? (xx_zip_reference_sink *)device->priv : NULL;
    if (!sink || (!buffer && size) || size > (size_t)PTRDIFF_MAX || (uint64_t)size > sink->limit - sink->size || xx_pd_is_stopped(sink->pd)) return -1;
    xx_sha1_update(&sink->sha1, buffer, size);
    xx_crc_context_update(&sink->crc, buffer, size);
    sink->size += size;
    return (ssize_t)size;
}

static int64_t xx_zip_reference_sink_size(xx_io_device *device)
{
    const xx_zip_reference_sink *sink = device ? (const xx_zip_reference_sink *)device->priv : NULL;
    return sink ? (int64_t)sink->size : -1;
}

/* WinZip method 92 carries the SHA-1 of another member's decoded bytes.
 * Search concrete members only: reference cycles cannot trigger recursion.
 * CRC/size narrow the search; SHA-1 authenticates the chosen candidate.
 * Hash to a streaming sink first, then decode to the requested destination,
 * so a CRC collision or dangling reference never publishes candidate data.
 * Wire format independently confirmed by Seed7 lib/zip.s7i getReference()
 * and IO-Compress bin/zipdetails, both upstream implementations. */
static bool xx_zip_unpack_reference_to_device(Abstractformat *format, const xx_archive_record_state *state, const xx_archive_record *record, const uint8_t *digest,
                                              xx_io_device *destination, xx_pd_struct *pd)
{
    uint8_t stored_digest[XX_SHA1_DIGEST_SIZE];
    uint64_t size, crc;
    bool reference_crc_present = true;
    xx_archive_record_state *scan = NULL;
    bool success = false;
    bool allocation_limit_hit = false;
    if (!format || !format->device || !record || !destination || xx_pd_is_stopped(pd)) return false;
    size = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, UINT64_MAX);
    crc = xx_archive_record_get_meta_u64(record, XX_META_ID_CRC32, UINT64_MAX);
    if (size > INT64_MAX || crc > UINT32_MAX) return false;
    if (xx_archive_record_get_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, 0) == 99U) {
        xx_zip_aes_info aes;
        if (!xx_zip_parse_aes_extra(record, &aes)) return false;
        reference_crc_present = aes.vendor_version != 2U;
    }
    if (!digest) {
        if (record->data_offset < 0) {
            (void)xx_zip_resolve_record_data_offset((xx_zip *)format, (xx_archive_record *)record);
        }
        if (record->compressed_size != XX_SHA1_DIGEST_SIZE || record->data_offset < 0 ||
            !xx_zip_read_exact_at_progress(format->device, record->data_offset, stored_digest, sizeof(stored_digest), pd))
            return false;
        digest = stored_digest;
    }
    scan = xx_zip_create_archive_records_reading(format, state ? &state->options : NULL, pd);
    while (scan && scan->has_record && !xx_pd_is_stopped(pd)) {
        const xx_archive_record *candidate = &scan->current_record;
        uint16_t method = (uint16_t)xx_archive_record_get_meta_u64(candidate, XX_META_ID_COMPRESSION_METHOD, UINT16_MAX);
        uint16_t flags = (uint16_t)xx_archive_record_get_meta_u64(candidate, XX_META_ID_FLAGS, 0);
        bool encrypted = xx_archive_record_get_meta_bool(candidate, XX_META_ID_IS_ENCRYPTED, false);
        bool concrete = method != 92U && xx_zip_method_is_supported(method);
        bool candidate_crc_present = true;
        uint64_t candidate_crc = xx_archive_record_get_meta_u64(candidate, XX_META_ID_CRC32, UINT64_MAX);
        if (method == 99U) {
            xx_zip_aes_info aes;
            concrete = xx_zip_parse_aes_extra(candidate, &aes) && aes.compression_method != 92U && xx_zip_method_is_supported(aes.compression_method);
            if (concrete) candidate_crc_present = aes.vendor_version != 2U;
        }
        if (candidate->data_offset < 0) {
            (void)xx_zip_resolve_record_data_offset((xx_zip *)format, (xx_archive_record *)candidate);
        }
        if (concrete && candidate->header_offset != record->header_offset && !xx_archive_record_get_meta_bool(candidate, XX_META_ID_IS_FOLDER, false) &&
            candidate->data_offset >= 0 && candidate->compressed_size >= 0 &&
            xx_archive_record_get_meta_u64(candidate, XX_META_ID_UNCOMPRESSED_SIZE, UINT64_MAX) == size && candidate_crc <= UINT32_MAX &&
            (!reference_crc_present || !candidate_crc_present || candidate_crc == crc)) {
            xx_zip_reference_sink sink;
            xx_io_device hash_device;
            uint8_t actual[XX_SHA1_DIGEST_SIZE];
            bool decoded;
            bool within_budget = encrypted || xx_zip_check_unencrypted_allocation_budget(format, &scan->options, candidate, NULL);
            if (!within_budget) allocation_limit_hit = true;
            xx_mem_zero(&sink, sizeof(sink));
            xx_mem_zero(&hash_device, sizeof(hash_device));
            sink.limit = size;
            sink.pd = pd;
            if (!xx_sha1_init(&sink.sha1) || !xx_crc_context_init_type(&sink.crc, XX_CRC_TYPE_CRC32)) break;
            hash_device.priv = &sink;
            hash_device.write = xx_zip_reference_sink_write;
            hash_device.total_size = xx_zip_reference_sink_size;
            hash_device.get_total_size = xx_zip_reference_sink_size;
            hash_device.size = xx_zip_reference_sink_size;
            decoded = within_budget && (encrypted ? xx_zip_unpack_encrypted_to_device(format, scan, candidate, method, flags, &hash_device, pd)
                                                  : xx_zip_unpack_method_to_device(format->device, candidate->data_offset, candidate->compressed_size, method, flags,
                                                                                   size, &hash_device, pd));
            if (decoded && sink.size == size && (!reference_crc_present || xx_crc_context_final(&sink.crc) == crc) &&
                (!candidate_crc_present || xx_crc_context_final(&sink.crc) == candidate_crc) && xx_sha1_final(&sink.sha1, actual, sizeof(actual)) &&
                (xx_mem_compare(actual, digest, sizeof(actual)) == 0)) {
                within_budget = encrypted || xx_zip_check_unencrypted_allocation_budget(format, &scan->options, candidate, NULL);
                if (!within_budget) allocation_limit_hit = true;
                success = within_budget && (encrypted ? xx_zip_unpack_encrypted_to_device(format, scan, candidate, method, flags, destination, pd)
                                                      : xx_zip_unpack_method_to_device(format->device, candidate->data_offset, candidate->compressed_size, method, flags,
                                                                                       size, destination, pd));
                break;
            }
        }
        if (!xx_zip_archive_record_move_to_next(format, scan, pd)) break;
    }
    if (scan) xx_zip_free_archive_records_reading(format, scan);
    if (!success && !xx_pd_is_stopped(pd))
        xx_pd_set_error(pd, allocation_limit_hit ? XXFC_ERR_OUT_OF_BOUNDS : XXFC_ERR_INVALID_ARG,
                        allocation_limit_hit ? "ZIP extraction exceeds the configured memory limit" : "ZIP reference has no matching valid member");
    return success && !xx_pd_is_stopped(pd);
}

/* Returns an independently allocated extraction name whose components are
 * joined by @p separator, or NULL when the stored name must be refused.  This
 * is the CPIO reader's policy (cpio_safe_output_name) for ZIP's wide names.
 * As Info-ZIP unzip and 7-Zip do, absolute names ("/x", "\x", "//srv/x", and
 * on Windows "C:\x", "C:x") are made relative by dropping leading separators
 * and drive prefixes (7-Zip keeps a drive as a "C_" directory; like the CPIO
 * reader, this drops it), and "." and empty components ("./x", "a//b") are
 * dropped.  Both '/' and '\' separate components on every platform: APPNOTE
 * mandates '/', but Windows zippers have stored '\'.  Refused: any ".."
 * component (so "/../x" and "C:\..\x" cannot escape), control characters,
 * the characters Win32 cannot put in a name, components ending in '.' or ' '
 * (Win32 strips those and so aliases another path) and, on Windows, ':'
 * (a drive, or an NTFS stream) and reserved device names.  The others run on
 * every platform so an archive refused on one host is refused on all; ':'
 * is an ordinary character of a POSIX name, and
 * xx_io_platform_wsegment_is_reserved is false off Windows.  A name with
 * nothing left ("/", "C:\", "./") denotes the output root: NULL is returned
 * and *is_root is set.  The name is the central-directory one; the local
 * header name and the Unicode Path extra field (0x7075) are not consulted;
 * code that starts using either must route it through here too. */
static wchar_t *xx_zip_safe_relative_name(const wchar_t *name, wchar_t separator, bool *is_root)
{
    size_t length;
    size_t index;
    size_t start;
    size_t out = 0U;
    wchar_t *result;
    *is_root = false;
    if (!name || !name[0]) {
        return NULL;
    }
    for (;;) {
        if (name[0] == L'/' || name[0] == L'\\') {
            ++name;
        } else if (XX_ZIP_COLON_RESERVED && !xx_io_extract_names_mapped() && ((name[0] >= L'A' && name[0] <= L'Z') || (name[0] >= L'a' && name[0] <= L'z')) && name[1] == L':') {
            name += 2;
        } else {
            break;
        }
    }
    /* ZIP names are at most 65535 bytes; the guard keeps the size exact. */
    length = xx_str_wlen(name);
    if (length >= SIZE_MAX / sizeof(wchar_t)) {
        return NULL;
    }
    result = (wchar_t *)xx_mem_alloc((length + 1U) * sizeof(wchar_t));
    if (!result) {
        return NULL;
    }
    for (start = 0U, index = 0U; index <= length; ++index) {
        wchar_t c = name[index];
        size_t size;
        if (index != length && c != L'/' && c != L'\\') {
            if (c == L'\x7f' || (!xx_io_extract_names_mapped() && ((uint32_t)c < 0x20U || (c == L':' && XX_ZIP_COLON_RESERVED) || c == L'<' || c == L'>' ||
                                                                   c == L'"' || c == L'|' || c == L'?' || c == L'*'))) {
                xx_mem_free(result);
                return NULL;
            }
            continue;
        }
        size = index - start;
        if (size == 2U && name[start] == L'.' && name[start + 1U] == L'.') {
            xx_mem_free(result);
            return NULL;
        }
        if (size != 0U && !(size == 1U && name[start] == L'.')) {
            /* When names are mapped (xx_io_extract_map_names), the io layer stores
             * such a component as the Qt XFileUnpacker does. */
            if (!xx_io_extract_names_mapped() && (name[index - 1U] == L'.' || name[index - 1U] == L' ' || xx_io_platform_wsegment_is_reserved(name + start, size))) {
                xx_mem_free(result);
                return NULL;
            }
            if (out != 0U) {
                result[out++] = separator;
            }
            xx_mem_copy(result + out, name + start, size * sizeof(wchar_t));
            out += size;
        }
        start = index + 1U;
    }
    if (out == 0U) {
        xx_mem_free(result);
        *is_root = true;
        return NULL;
    }
    result[out] = L'\0';
    return result;
}

static wchar_t *xx_zip_make_destination(const wchar_t *base, const wchar_t *name, bool *is_root)
{
    wchar_t *normalized;
    wchar_t *result;
    size_t base_length;
    bool separator_needed;
    const wchar_t separator = xx_io_platform_wseparator();
    const wchar_t separator_text[2] = {separator, L'\0'};
    *is_root = false;
    if (!base || !name) {
        return NULL;
    }
    normalized = xx_zip_safe_relative_name(name, separator, is_root);
    if (!normalized) {
        return NULL;
    }
    base_length = xx_str_wlen(base);
    separator_needed = base_length != 0U && base[base_length - 1U] != L'/' && base[base_length - 1U] != L'\\';
    result = separator_needed ? xx_str_wconcat3(base, separator_text, normalized) : xx_str_wconcat(base, normalized);
    xx_str_wfree(normalized);
    return result;
}

/* A stage beside `destination`, in its folder (so that the final rename
 * stays on one filesystem), whose name is `suffix` alone: a member name of
 * up to 255 bytes leaves no room for a suffix after it. */
static char *xx_zip_stage_candidate(const char *destination, const char *suffix)
{
    size_t folder = 0U;
    size_t index;
    size_t length = xx_str_len(suffix);
    char *candidate;
    for (index = 0U; destination[index]; ++index) {
        if (destination[index] == '/' || destination[index] == '\\') folder = index + 1U;
    }
    candidate = (char *)xx_mem_alloc(folder + length + 1U);
    if (!candidate) return NULL;
    xx_rt_memcpy(candidate, destination, folder);
    xx_rt_memcpy(candidate + folder, suffix, length + 1U);
    return candidate;
}

/* The folder part of a destination path (up to the last separator). */
static size_t xx_zip_parent_length(const wchar_t *path)
{
    size_t n = 0, last = 0;
    for (; path[n]; ++n)
        if (path[n] == L'/' || path[n] == L'\\') last = n;
    return last;
}

/* Creates the destination's folders unless the previous member went to the
 * same folder.  Extracting thousands of files into a few folders otherwise
 * walks every path component with CreateDirectory for every member. */
static bool xx_zip_ensure_parent(xx_zip *zip, const wchar_t *dest, bool force)
{
    size_t parent = xx_zip_parent_length(dest);
    if (!force && parent && zip->unpack_dir_cache) {
        size_t i = 0;
        while (i < parent && zip->unpack_dir_cache[i] == dest[i]) ++i;
        if (i == parent && zip->unpack_dir_cache[i] == 0) return true;
    }
    if (!xx_store_create_dirs_w(dest, false)) return false;
    if (parent) {
        wchar_t *copy = (wchar_t *)xx_mem_alloc((parent + 1) * sizeof(wchar_t));
        if (copy) {
            xx_mem_copy(copy, dest, parent * sizeof(wchar_t));
            copy[parent] = 0;
        }
        xx_mem_free(zip->unpack_dir_cache);
        zip->unpack_dir_cache = copy;
    }
    return true;
}

static xx_io_device *xx_zip_open_stage_file(const char *destination, char **stage_path)
{
    unsigned int attempt;
    if (!destination || !stage_path) {
        return NULL;
    }
    *stage_path = NULL;
    for (attempt = 0U; attempt < 10000U; ++attempt) {
        char suffix[48];
        char *candidate;
        xx_io_device *device;
        bool retry;
        int length = xx_rt_snprintf(suffix, sizeof(suffix), ".xxfclib.tmp.%u", attempt);
        if (length <= 0 || (size_t)length >= sizeof(suffix)) {
            return NULL;
        }
        candidate = xx_zip_stage_candidate(destination, suffix);
        if (!candidate) {
            return NULL;
        }
        device = xx_io_stage_open(destination, candidate, &retry);
        if (device) {
            *stage_path = candidate;
            return device;
        }
        xx_str_free(candidate);
        if (!retry) return NULL;
    }
    return NULL;
}

#else
static bool xx_zip_unpack_reference_to_device(Abstractformat *format, const xx_archive_record_state *state, const xx_archive_record *record, const uint8_t *digest,
                                              xx_io_device *destination, xx_pd_struct *pd)
{
    (void)format;
    (void)state;
    (void)record;
    (void)digest;
    (void)destination;
    (void)pd;
    return false;
}
#endif

bool xx_zip_unpack_current_archive_record_to_device(Abstractformat *self, xx_archive_record_state *state, xx_io_device *destination, xx_pd_struct *pd)
{
    const xx_archive_record *record;
    uint64_t declared_size, expected_crc, member_limit;
    uint16_t method, flags;
    bool member_limit_present, is_folder, is_encrypted, success;
    xx_io_device limited_device, verified_device;
    xx_zip_limit_sink limited_sink;
    xx_zip_verify_sink verified_sink;
    if (!self || !self->device || !state || state->format != self || !state->has_record || !destination || !destination->write || destination == self->device ||
        xx_pd_is_stopped(pd))
        return false;
    record = &state->current_record;
    declared_size = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, UINT64_MAX);
    expected_crc = xx_archive_record_get_meta_u64(record, XX_META_ID_CRC32, UINT64_MAX);
    is_folder = xx_archive_record_get_meta_bool(record, XX_META_ID_IS_FOLDER, false);
    is_encrypted = xx_archive_record_get_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
    if (declared_size > (uint64_t)INT64_MAX || !xx_zip_get_u64_limit(self, &state->options, XX_META_ID_OPT_MAX_MEMBER_SIZE, &member_limit_present, &member_limit)) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZIP member size or extraction limit is invalid");
        return false;
    }
    if (member_limit_present && declared_size > member_limit) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ZIP member exceeds the configured size limit");
        return false;
    }
    if (!xx_zip_check_unencrypted_allocation_budget(self, &state->options, record, pd)) return false;
    if (is_folder) {
        return xx_zip_verify_directory_record(self, record, pd);
    }
    if (record->data_offset < 0) {
        if (!xx_zip_resolve_record_data_offset((xx_zip *)self, (xx_archive_record *)record)) return false;
    }
    if (record->data_offset < 0 || record->compressed_size < 0) return false;
    method = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, UINT16_MAX);
    flags = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_FLAGS, 0);
    if (is_encrypted) {
#if defined(XXFC_PROFILE_APK_EMUL)
        return false;
#else
        return xx_zip_unpack_encrypted_to_device(self, state, record, method, flags, destination, pd) && !xx_pd_is_stopped(pd);
#endif
    }
    if (expected_crc > UINT32_MAX || !xx_zip_init_verify_sink(&verified_device, &verified_sink)) return false;
    xx_zip_init_limit_sink(&limited_device, &limited_sink, destination, declared_size, pd);
    verified_sink.target = &limited_device;
#if !defined(XXFC_PROFILE_APK_EMUL)
    success =
        method == 92U ? xx_zip_unpack_reference_to_device(self, state, record, NULL, &verified_device, pd) :
#else
    success =
#endif
                      xx_zip_unpack_method_to_device(self->device, record->data_offset, record->compressed_size, method, flags, declared_size, &verified_device, pd);
    if (success && (verified_sink.position != declared_size || verified_sink.crc != expected_crc)) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZIP output CRC or size mismatch");
        success = false;
    }
    return success && !xx_pd_is_stopped(pd);
}

bool xx_zip_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
#if defined(XXFC_PROFILE_APK_EMUL)
    (void)self;
    (void)state;
    (void)pd;
    return false; /* The focused profile extracts only to caller devices. */
#else
    if (!self || !self->device || !state || !state->has_record || xx_pd_is_stopped(pd)) {
        return false;
    }

    const xx_archive_record *rec = &state->current_record;
    bool is_folder = xx_archive_record_get_meta_bool(rec, XX_META_ID_IS_FOLDER, false);
    const char *orig_name = xx_archive_record_get_original_name(rec);
    const wchar_t *orig_name_w = xx_archive_record_get_original_name_w(rec);
    bool member_limit_present;
    uint64_t member_limit;
    uint64_t declared_size = xx_archive_record_get_meta_u64(rec, XX_META_ID_UNCOMPRESSED_SIZE, 0);

    if (!xx_zip_get_u64_limit(self, &state->options, XX_META_ID_OPT_MAX_MEMBER_SIZE, &member_limit_present, &member_limit)) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZIP extraction limits must be nonnegative integers");
        return false;
    }
    if (member_limit_present && declared_size > member_limit) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ZIP member exceeds the configured size limit");
        return false;
    }
    if (!xx_zip_check_unencrypted_allocation_budget(self, &state->options, rec, pd)) return false;

    if (is_folder && !xx_zip_verify_directory_record(self, rec, pd)) {
        return false;
    }

    /* Look for unpack path option */
    const xx_var *unpack_path_var = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!unpack_path_var) {
        unpack_path_var = xx_format_find_option(&state->options, XX_META_ID_UNPACK_PATH);
    }

    const char *unpack_path_str = NULL;
    const wchar_t *unpack_path_wstr = NULL;
    if (unpack_path_var) {
        if (unpack_path_var->type == XX_VAR_TYPE_WSTRING || unpack_path_var->type == XX_VAR_TYPE_WSTRING_VIEW) {
            unpack_path_wstr = xx_var_get_wstr(unpack_path_var);
        } else if (unpack_path_var->type == XX_VAR_TYPE_STRING || unpack_path_var->type == XX_VAR_TYPE_STRING_VIEW) {
            unpack_path_str = xx_var_get_str(unpack_path_var);
        }
    }

    /* If no unpack path is given, fully decode and authenticate the member. */
    if (!unpack_path_wstr && !unpack_path_str) {
        bool is_encrypted;
        uint16_t method;
        uint16_t flags;
        if (is_folder) {
            return true;
        }
        is_encrypted = xx_archive_record_get_meta_bool(rec, XX_META_ID_IS_ENCRYPTED, false);
        if (!is_encrypted) {
            return xx_zip_verify_unencrypted_record(self, state, rec, pd);
        }
        method = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_COMPRESSION_METHOD, 0);
        flags = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_FLAGS, 0);
        return xx_zip_unpack_encrypted_to_device(self, state, rec, method, flags, NULL, pd);
    }

    /* Convert unpack path to unicode wchar_t buffer */
    wchar_t *unpack_path_w = NULL;
    if (unpack_path_wstr) {
        unpack_path_w = xx_str_wdup(unpack_path_wstr);
    } else if (unpack_path_str) {
        unpack_path_w = xx_str_utf8_to_unicode(unpack_path_str);
    }

    if (!unpack_path_w) {
        return false;
    }

    /* Construct destination path: unpack_path_w + separator + orig_name_w */
    wchar_t *item_name_w = NULL;
    if (orig_name_w && orig_name_w[0]) {
        item_name_w = xx_str_wdup(orig_name_w);
    } else if (orig_name && orig_name[0]) {
        item_name_w = xx_str_utf8_to_unicode(orig_name);
    } else {
        item_name_w = xx_str_wdup(L"unnamed_file");
    }

    /* Make absolute and drive-qualified names relative and refuse traversal
       or unmappable names before joining them to the extraction root. */
    bool is_root = false;
    wchar_t *full_dest_w = xx_zip_make_destination(unpack_path_w, item_name_w, &is_root);

    xx_str_wfree(unpack_path_w);
    xx_str_wfree(item_name_w);

    if (!full_dest_w) {
        /* A "/" or "C:\" directory entry is the output directory itself;
           there is nothing to create. */
        return is_root && is_folder;
    }

    bool success = false;
    if (is_folder) {
        success = xx_store_create_dirs_w(full_dest_w, true);
        if (success) {
            uint16_t mod_time = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_LAST_MOD_TIME, 0);
            uint16_t mod_date = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_LAST_MOD_DATE, 0);
            uint32_t attrs = (uint32_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_EXTERNAL_ATTRS, 0);
            if (attrs == 0) {
                attrs = (uint32_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_ATTRIBUTES, 0x10);
            }
            xx_store_apply_dos_time_and_attrs_w(full_dest_w, mod_date, mod_time, attrs);
        }
    } else {
        bool parent_ready = false;
        /* Ensure parent directory exists */
        parent_ready = xx_zip_ensure_parent((xx_zip *)self, full_dest_w, false);
        /* Convert full path to UTF-8 for xx_io_file_open */
        char *dest_path_utf8 = xx_str_unicode_to_utf8(full_dest_w);
        if (parent_ready && dest_path_utf8) {
            /* The local header, and with it the data offset, is resolved
             * lazily (see the record reader). Every other unpack path does
             * this first; without it each file member decoded from offset -1
             * and failed without an error. */
            if (rec->data_offset < 0 && !xx_zip_resolve_record_data_offset((xx_zip *)self, (xx_archive_record *)rec)) {
                xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZIP local header is damaged");
            }
            uint16_t method = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_COMPRESSION_METHOD, 0);
            uint16_t flags = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_FLAGS, 0);
            uint64_t uncomp_size = xx_archive_record_get_meta_u64(rec, XX_META_ID_UNCOMPRESSED_SIZE, 0);
            int64_t comp_size = rec->compressed_size;
            int64_t data_offset = rec->data_offset;
            const xx_var *overwrite_var = xx_format_resolve_extra_parameter(self, &state->options, XX_META_ID_OPT_OVERWRITE);
            bool overwrite = overwrite_var && xx_var_get_bool(overwrite_var);
            char *stage_path = NULL;
            xx_io_device *stage = NULL;
            xx_io_device crc_device;
            xx_zip_verify_sink crc_sink = {0};
            xx_io_device *destination = NULL;

            bool is_encrypted = xx_archive_record_get_meta_bool(rec, XX_META_ID_IS_ENCRYPTED, false);
            /* Without overwrite or salvage the member is written in place: the
             * exclusive create refuses an existing file exactly as the
             * existence check did, and a failed member's partial file is
             * removed below.  Overwrite and salvage keep the stage file. */
            bool direct = !overwrite && !xx_archive_salvage_wanted(&state->options, pd);
            if (direct) {
                stage = xx_io_file_open(dest_path_utf8, "wbx");
                if (!stage && !xx_io_file_exists_a(dest_path_utf8) && xx_zip_ensure_parent((xx_zip *)self, full_dest_w, true)) {
                    /* the cached folder was removed meanwhile */
                    stage = xx_io_file_open(dest_path_utf8, "wbx");
                }
            } else if (overwrite || !xx_io_file_exists_a(dest_path_utf8)) {
                /* the stage file needs the folder too: do not trust the cache */
                (void)xx_zip_ensure_parent((xx_zip *)self, full_dest_w, true);
                stage = xx_zip_open_stage_file(dest_path_utf8, &stage_path);
            }
            if (stage) {
                if (is_encrypted) {
                    destination = stage;
                } else if (xx_zip_init_verify_sink(&crc_device, &crc_sink)) {
                    crc_sink.target = stage;
                    destination = &crc_device;
                }
            }
            if (destination && is_encrypted) {
                success = xx_zip_unpack_encrypted_to_device(self, state, rec, method, flags, destination, pd);
            } else if (destination && method == 92U) {
                success = xx_zip_unpack_reference_to_device(self, state, rec, NULL, destination, pd);
            } else if (destination) {
                success = xx_zip_unpack_method_to_device(self->device, data_offset, comp_size, method, flags, uncomp_size, destination, pd);
            }
            if (stage && xx_io_close(stage) != 0) {
                success = false;
            }
            stage = NULL;
            if (success && !is_encrypted) {
                /* Validate the bytes accepted by the staged file before
                 * publishing it. A second full-output read is unnecessary;
                 * this also detects corrupt split continuation payloads. */
                success = !xx_pd_is_stopped(pd) && uncomp_size <= INT64_MAX && crc_sink.position == uncomp_size &&
                          crc_sink.crc == xx_archive_record_get_meta_u64(rec, XX_META_ID_CRC32, UINT64_MAX);
                if (!success && !xx_pd_is_stopped(pd)) {
                    xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZIP output CRC mismatch");
                }
            }
            if (success && xx_pd_is_stopped(pd)) success = false;
            if (direct) {
                /* in place: nothing to publish; a failure leaves no partial file */
                if (!success && destination) (void)xx_io_file_remove_a(dest_path_utf8);
            } else if (success) {
                success = xx_io_file_replace_a(stage_path, dest_path_utf8, overwrite);
            } else if (stage_path && destination && !is_encrypted && crc_sink.position > 0 && xx_archive_salvage_wanted(&state->options, pd)) {
                /* A damaged member under XX_META_ID_OPT_FORCE: the staged
                 * bytes are what the decoder produced before it failed, or a
                 * whole member whose size or CRC does not match. They are
                 * published as they are; the member still fails. */
                (void)xx_archive_salvage_publish(stage_path, dest_path_utf8, overwrite, (uint64_t)crc_sink.position,
                                                 uncomp_size <= (uint64_t)INT64_MAX ? (int64_t)uncomp_size : -1);
            }
            if (stage_path) {
                /* A successful replace has already moved the stage file. */
                if (!success && xx_io_file_exists_a(stage_path)) {
                    (void)xx_io_file_remove_a(stage_path);
                }
                xx_str_free(stage_path);
            }
            if (success) {
                uint16_t mod_time = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_LAST_MOD_TIME, 0);
                uint16_t mod_date = (uint16_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_LAST_MOD_DATE, 0);
                uint32_t attrs = (uint32_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_EXTERNAL_ATTRS, 0);
                if (attrs == 0) {
                    attrs = (uint32_t)xx_archive_record_get_meta_u64(rec, XX_META_ID_ATTRIBUTES, 0);
                }
                xx_store_apply_dos_time_and_attrs_w(full_dest_w, mod_date, mod_time, attrs);
            }
            xx_str_free(dest_path_utf8);
        } else {
            xx_str_free(dest_path_utf8);
        }
    }

    xx_str_wfree(full_dest_w);
    return success;
#endif
}

void xx_zip_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    if (self) {
        xx_zip *zip = (xx_zip *)self;
        if (zip->cd_cache) {
            xx_mem_free(zip->cd_cache);
            zip->cd_cache = NULL;
        }
        xx_mem_free(zip->unpack_dir_cache);
        zip->unpack_dir_cache = NULL;
    }
    if (!state) {
        return;
    }
    xx_archive_record_state_free(state);
}

/* ========================================================================= */
/* --- Stream Archive Records Writing / Packing                          --- */
/* ========================================================================= */

#if !defined(XXFC_PROFILE_APK_EMUL) && (!defined(XXFC_ARCHIVE_WRITE_TAR_ONLY) || !XXFC_ARCHIVE_WRITE_TAR_ONLY)
#define XX_ZIP_AES_EXTRA_FIELD_SIZE 11U
#define XX_ZIP_AES_VENDOR_VERSION_AE2 2U

typedef struct xx_zip_grow_sink_s {
    uint8_t *data;
    size_t size;
    size_t capacity;
} xx_zip_grow_sink;

static ssize_t xx_zip_grow_sink_write(xx_io_device *device, const void *buffer, size_t size)
{
    xx_zip_grow_sink *sink;
    size_t required;
    size_t capacity;
    uint8_t *new_data;

    if (!device || !device->priv || (!buffer && size != 0U)) {
        return -1;
    }
    sink = (xx_zip_grow_sink *)device->priv;
    if (size > SIZE_MAX - sink->size) {
        return -1;
    }
    required = sink->size + size;
    if (required > sink->capacity) {
        capacity = sink->capacity ? sink->capacity : 4096U;
        while (capacity < required) {
            if (capacity > SIZE_MAX / 2U) {
                capacity = required;
                break;
            }
            capacity *= 2U;
        }
        new_data = (uint8_t *)xx_mem_realloc(sink->data, capacity);
        if (!new_data) {
            return -1;
        }
        sink->data = new_data;
        sink->capacity = capacity;
    }
    if (size > 0U) {
        xx_mem_copy(sink->data + sink->size, buffer, size);
        sink->size += size;
    }
    return (ssize_t)size;
}

static int64_t xx_zip_grow_sink_size(xx_io_device *device)
{
    const xx_zip_grow_sink *sink;
    if (!device || !device->priv) {
        return -1;
    }
    sink = (const xx_zip_grow_sink *)device->priv;
#if SIZE_MAX > INT64_MAX
    if (sink->size > (size_t)INT64_MAX) {
        return -1;
    }
#endif
    return (int64_t)sink->size;
}

static void xx_zip_grow_sink_init(xx_io_device *device, xx_zip_grow_sink *sink)
{
    xx_mem_zero(device, sizeof(*device));
    xx_mem_zero(sink, sizeof(*sink));
    device->write = xx_zip_grow_sink_write;
    device->total_size = xx_zip_grow_sink_size;
    device->get_total_size = xx_zip_grow_sink_size;
    device->size = xx_zip_grow_sink_size;
    device->priv = sink;
}

static void xx_zip_grow_sink_cleanup(xx_zip_grow_sink *sink)
{
    if (!sink) {
        return;
    }
    if (sink->data) {
        xx_mem_zero(sink->data, sink->capacity);
        xx_mem_free(sink->data);
    }
    xx_mem_zero(sink, sizeof(*sink));
}

/*
 * ZIP method 33 is an XXFCLIB extension. Its entry data consists of this
 * five-byte header followed by a complete raw LZMA2 stream (including its
 * terminating zero control byte):
 *
 *   09 04 01 00 <one-byte LZMA2 property>
 */
static bool xx_zip_pack_lzma2_source_framed(xx_io_device *source, const char *source_path, int64_t *out_uncompressed_size, int64_t *out_compressed_size,
                                            uint32_t *out_crc32, xx_io_device *destination, xx_zip_grow_sink *sink, int level, xx_pd_struct *progress)
{
    uint8_t header[XX_ZIP_LZMA2_HEADER_SIZE] = {0x09U, 0x04U, (uint8_t)XX_LZMA2_PROPS_SIZE, 0x00U, 0x00U};
    uint8_t props2 = 0U;
    int64_t raw_compressed_size = 0;

    if (!out_uncompressed_size || !out_compressed_size || !out_crc32 || !destination || !sink) {
        return false;
    }
    *out_uncompressed_size = 0;
    *out_compressed_size = 0;
    *out_crc32 = 0U;

    if (!xx_zip_write_exact(destination, header, sizeof(header)) ||
        !xx_lzma2_pack_source(source, source_path, out_uncompressed_size, &raw_compressed_size, out_crc32, destination, level, &props2, progress) ||
        raw_compressed_size < 1 || (uint64_t)raw_compressed_size > (uint64_t)(INT64_MAX - (int64_t)sizeof(header)) ||
        (uint64_t)raw_compressed_size > (uint64_t)(SIZE_MAX - sizeof(header)) || props2 > XX_ZIP_LZMA2_MAX_PROP ||
        sink->size != (size_t)raw_compressed_size + sizeof(header) || !sink->data || sink->data[sink->size - 1U] != 0U) {
        return false;
    }

    sink->data[4] = props2;
    *out_compressed_size = raw_compressed_size + (int64_t)sizeof(header);
    return true;
}

static bool xx_zip_pack_lzma_source_framed(xx_io_device *source, const char *source_path, int64_t *out_uncompressed_size, int64_t *out_compressed_size,
                                           uint32_t *out_crc32, xx_io_device *destination, xx_zip_grow_sink *sink, int level, xx_pd_struct *progress)
{
    uint8_t header[4U + XX_LZMA_PROPS_SIZE] = {9U, 4U, XX_LZMA_PROPS_SIZE, 0U};
    uint8_t properties[XX_LZMA_PROPS_SIZE];
    size_t properties_size = sizeof(properties);
    int64_t raw_size = 0;
    if (!xx_zip_write_exact(destination, header, sizeof(header)) ||
        !xx_lzma_pack_source(source, source_path, out_uncompressed_size, &raw_size, out_crc32, destination, level, properties, &properties_size, progress) ||
        properties_size != sizeof(properties) || raw_size < 0 || (uint64_t)raw_size > (uint64_t)(INT64_MAX - sizeof(header)) ||
        (uint64_t)raw_size > (uint64_t)(SIZE_MAX - sizeof(header)) || sink->size != (size_t)raw_size + sizeof(header))
        return false;
    xx_mem_copy(sink->data + 4U, properties, sizeof(properties));
    *out_compressed_size = raw_size + (int64_t)sizeof(header);
    return true;
}

static bool xx_zip_pack_xz_source(xx_io_device *source, const char *source_path, int64_t *out_uncompressed_size, int64_t *out_compressed_size, uint32_t *out_crc32,
                                  xx_io_device *destination, xx_zip_grow_sink *sink, int level, xx_pd_struct *progress)
{
    xx_io_device *owned = NULL;
    bool success = false;
    if (!source) {
        if (!source_path) return false;
        owned = xx_io_file_open(source_path, "rb");
        source = owned;
    }
    if (source && xx_store_prepare_source(source, NULL, out_uncompressed_size, out_crc32, progress) &&
        xx_xz_pack_to_device(source, 0, *out_uncompressed_size, destination, level, progress)) {
        *out_compressed_size = (int64_t)sink->size;
        success = true;
    }
    if (owned) xx_io_close(owned);
    return success;
}

/* The ZIP meta IDs of the DEFLATE packing settings; names, ranges and
 * defaults belong to the deflate code (xx_deflate_pack_option_set). A
 * per-record value overrides the writer's, including an explicit zero. */
static bool xx_zip_pack_deflate_options(Abstractformat *self, const xx_archive_write_state *state, const xx_archive_record *record, xx_deflate_pack_options_ex *options,
                                        xx_pd_struct *pd)
{
    static const struct {
        uint32_t meta;
        xx_deflate_pack_option_id id;
    } map[] = {
        {XX_META_ID_COMPRESSION_CANDIDATES, XX_DEFLATE_OPTION_CANDIDATES},
        {XX_META_ID_COMPRESSION_LAZY_MATCH, XX_DEFLATE_OPTION_LAZY_MATCH},
        {XX_META_ID_COMPRESSION_SHORT_MATCH_FILTER, XX_DEFLATE_OPTION_SHORT_MATCH_FILTER},
        {XX_META_ID_COMPRESSION_NICE_MATCH, XX_DEFLATE_OPTION_NICE_MATCH},
        {XX_META_ID_COMPRESSION_GOOD_MATCH, XX_DEFLATE_OPTION_GOOD_MATCH},
    };
    size_t i;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        const xx_var *value = xx_archive_record_find_meta(record, map[i].meta);
        uint64_t number = 0U;
        bool valid = true;
        if (!value) value = xx_format_resolve_extra_parameter(self, &state->options, map[i].meta);
        if (!value) continue;
        switch ((xx_var_type_t)value->type) {
            case XX_VAR_TYPE_BOOL:
                valid = map[i].id == XX_DEFLATE_OPTION_SHORT_MATCH_FILTER;
                number = xx_var_get_bool(value) ? 1U : 0U;
                break;
            case XX_VAR_TYPE_UINT8:
            case XX_VAR_TYPE_UINT16:
            case XX_VAR_TYPE_UINT32:
            case XX_VAR_TYPE_UINT64:
                valid = map[i].id != XX_DEFLATE_OPTION_SHORT_MATCH_FILTER;
                number = xx_var_get_u64(value);
                break;
            case XX_VAR_TYPE_INT8:
            case XX_VAR_TYPE_INT16:
            case XX_VAR_TYPE_INT32:
            case XX_VAR_TYPE_INT64:
                valid = map[i].id != XX_DEFLATE_OPTION_SHORT_MATCH_FILTER && xx_var_get_i64(value) >= 0;
                if (valid) number = (uint64_t)xx_var_get_i64(value);
                break;
            default: valid = false; break;
        }
        if (!valid || !xx_deflate_pack_option_set(options, map[i].id, number)) {
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG,
                            map[i].id == XX_DEFLATE_OPTION_SHORT_MATCH_FILTER ? "DEFLATE short-match filter must be boolean"
                                                                              : "DEFLATE packing settings must be nonnegative size_t integers");
            return false;
        }
    }
    return true;
}

static bool xx_zip_pack_source_staged(xx_io_device *source, const char *source_path, uint16_t method, int64_t *out_uncompressed_size, int64_t *out_compressed_size,
                                      uint32_t *out_crc32, xx_io_device *destination, xx_zip_grow_sink *sink, int level,
                                      const xx_deflate_pack_options_ex *deflate_options, xx_pd_struct *progress)
{
    bool success = false;
    if (progress && xx_pd_is_stopped(progress)) return false;
    switch (method) {
        case 0:
            success = xx_store_prepare_source(source, source_path, out_uncompressed_size, out_crc32, progress) &&
                      xx_store_pack_source(source, source_path, *out_uncompressed_size, destination, progress);
            *out_compressed_size = (int64_t)sink->size;
            break;
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
        case 10:
            success = xx_zip_legacy_pack_source(source, source_path, method, level, out_uncompressed_size, out_compressed_size, out_crc32, destination, progress);
            break;
        case 8:
        case 9:
            success = xx_deflate_pack_source_with_options_ex(source, source_path, out_uncompressed_size, out_compressed_size, out_crc32, destination, level, method == 9U,
                                                             deflate_options, progress);
            if (success && *out_uncompressed_size == 0 && *out_compressed_size == 0) {
                /* Both Deflate variants need a final block for an empty file.
                 * The standalone codec's zero-length API emits no bytes. */
                static const uint8_t empty_stream[2] = {0x03U, 0x00U};
                success = xx_zip_write_exact_progress(destination, empty_stream, sizeof(empty_stream), progress);
                if (success) *out_compressed_size = (int64_t)sizeof(empty_stream);
            }
            break;
        case 12:
            success = xx_bzip2_pack_source(source, source_path, out_uncompressed_size, out_compressed_size, out_crc32, destination, level, progress);
            if (success && *out_uncompressed_size == 0 && *out_compressed_size == 0) {
                /* The standalone codec omits an empty stream. ZIP readers
                 * including 7-Zip expect BZh + EOS + combined CRC here. */
                uint8_t empty_stream[14] = {'B', 'Z', 'h', '6', 0x17U, 0x72U, 0x45U, 0x38U, 0x50U, 0x90U, 0U, 0U, 0U, 0U};
                int block_level = level < 1 ? 1 : level > 9 ? 9 : level;
                empty_stream[3] = (uint8_t)('0' + block_level);
                success = xx_zip_write_exact_progress(destination, empty_stream, sizeof(empty_stream), progress);
                *out_compressed_size = (int64_t)sizeof(empty_stream);
            }
            break;
        case 14:
            success = xx_zip_pack_lzma_source_framed(source, source_path, out_uncompressed_size, out_compressed_size, out_crc32, destination, sink, level, progress);
            break;
        case 16: {
            xx_io_device *owned = NULL;
            uint8_t *input = NULL, *output = NULL;
            int64_t total;
            size_t at = 0U, bound, written = 0U;
            uint32_t crc32 = 0U;
            if (!source && source_path) {
                owned = xx_io_file_open(source_path, "rb");
                source = owned;
            }
            if (!source || source == destination) goto cmpsc_cleanup;
            total = xx_io_size(source);
            if (total < 0 || (uint64_t)total > XX_ZIP_MEMORY_CODEC_LIMIT || xx_io_seek64(source, 0, SEEK_SET) != 0) goto cmpsc_cleanup;
            bound = xx_cmpsc_zip_encode_bound((size_t)total);
            if (!bound) goto cmpsc_cleanup;
            input = (uint8_t *)xx_mem_alloc(total ? (size_t)total : 1U);
            output = (uint8_t *)xx_mem_alloc(bound);
            if (!input || !output) goto cmpsc_cleanup;
            while (at < (size_t)total) {
                size_t request = (size_t)total - at;
                ssize_t count;
                if (request > 32768U) request = 32768U;
                if (xx_pd_is_stopped(progress)) goto cmpsc_cleanup;
                count = xx_io_read(source, input + at, request);
                if (count <= 0 || (size_t)count > request) goto cmpsc_cleanup;
                crc32 = xx_crc32_calc(crc32, input + at, (size_t)count);
                at += (size_t)count;
            }
            if (!xx_cmpsc_zip_encode_memory(input, (size_t)total, output, bound, &written, progress) || written > XX_ZIP_MEMORY_CODEC_LIMIT ||
                !xx_zip_write_exact_progress(destination, output, written, progress))
                goto cmpsc_cleanup;
            *out_uncompressed_size = total;
            *out_compressed_size = (int64_t)written;
            *out_crc32 = crc32;
            success = true;
        cmpsc_cleanup:
            xx_mem_free(input);
            xx_mem_free(output);
            if (owned) xx_io_close(owned);
            break;
        }
        case 33:
            success = xx_zip_pack_lzma2_source_framed(source, source_path, out_uncompressed_size, out_compressed_size, out_crc32, destination, sink, level, progress);
            break;
        case 93: success = xx_zstd_pack_source(source, source_path, out_uncompressed_size, out_compressed_size, out_crc32, destination, level, progress); break;
        case 95: success = xx_zip_pack_xz_source(source, source_path, out_uncompressed_size, out_compressed_size, out_crc32, destination, sink, level, progress); break;
        case 98: {
            int order = level;
            if (order < XX_PPMD8_MIN_ORDER) order = XX_PPMD8_MIN_ORDER;
            if (order > XX_PPMD8_MAX_ORDER) order = XX_PPMD8_MAX_ORDER;
            success = xx_ppmd8_pack_source(source, source_path, out_uncompressed_size, out_compressed_size, out_crc32, destination, order, XX_PPMD8_DEFAULT_MEM_MB,
                                           XX_PPMD8_RESTORE_METHOD_RESTART, true, progress);
            break;
        }
        default: return false;
    }
    return success && *out_uncompressed_size >= 0 && *out_compressed_size >= 0 && (uint64_t)*out_compressed_size == (uint64_t)sink->size &&
           (!progress || !xx_pd_is_stopped(progress));
}

/* Encryption headers and AES salts must not use the C library PRNG. */
static bool xx_zip_secure_random(uint8_t *output, size_t size)
{
    return xx_io_platform_secure_random(output, size);
}

static uint8_t xx_zip_encryption_aes_strength(uint32_t encryption_method)
{
    switch (encryption_method) {
        case XX_ZIP_ENCRYPTION_AES_128: return XX_WINZIP_AES_STRENGTH_128;
        case XX_ZIP_ENCRYPTION_AES_192: return XX_WINZIP_AES_STRENGTH_192;
        case XX_ZIP_ENCRYPTION_AES_256: return XX_WINZIP_AES_STRENGTH_256;
        default: return 0U;
    }
}

static void xx_zip_build_aes_extra(uint8_t extra[XX_ZIP_AES_EXTRA_FIELD_SIZE], uint8_t strength, uint16_t compression_method)
{
    extra[0] = 0x01U;
    extra[1] = 0x99U;
    extra[2] = 0x07U;
    extra[3] = 0x00U;
    extra[4] = (uint8_t)XX_ZIP_AES_VENDOR_VERSION_AE2;
    extra[5] = 0x00U;
    extra[6] = (uint8_t)'A';
    extra[7] = (uint8_t)'E';
    extra[8] = strength;
    extra[9] = (uint8_t)compression_method;
    extra[10] = (uint8_t)(compression_method >> 8U);
}

typedef struct xx_zip_cd_entry_record {
    char *filename;
    uint16_t filename_length;
    uint32_t crc32;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint32_t local_header_offset;
    uint16_t compression_method;
    uint16_t flags;
    uint16_t version_needed;
    uint16_t extra_field_length;
    uint8_t extra_field[XX_ZIP_AES_EXTRA_FIELD_SIZE];
    uint16_t last_mod_time;
    uint16_t last_mod_date;
    uint32_t external_attrs;
    uint8_t host_system; /* The high byte of "version made by": 0 MS-DOS, 3 Unix. */
} xx_zip_cd_entry_record;

typedef struct xx_zip_write_internal_state {
    xx_zip_cd_entry_record *entries;
    size_t count;
    size_t capacity;
    int64_t current_offset;
    char comment[256];
} xx_zip_write_internal_state;

static void xx_zip_write_internal_state_free(void *ptr)
{
    xx_zip_write_internal_state *wstate = (xx_zip_write_internal_state *)ptr;
    if (!wstate) return;
    if (wstate->entries) {
        for (size_t i = 0; i < wstate->count; ++i) {
            if (wstate->entries[i].filename) {
                xx_str_free(wstate->entries[i].filename);
            }
        }
        xx_mem_free(wstate->entries);
    }
    xx_mem_free(wstate);
}

xx_archive_write_state *xx_zip_create_archive_records_writing(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)pd;
    if (!self || !self->device) {
        return NULL;
    }
    xx_archive_write_state *state = (xx_archive_write_state *)xx_mem_alloc(sizeof(xx_archive_write_state));
    if (!state) {
        return NULL;
    }
    xx_archive_write_state_init(state, self);

    if (options) {
        for (size_t i = 0; i < xx_list_size(options); ++i) {
            const xx_meta *m = (const xx_meta *)xx_list_at(options, i);
            if (m) {
                xx_meta copy;
                xx_meta_init(&copy, m->meta_id);
                xx_var_copy(&copy.var, &m->var);
                xx_list_append(&state->options, &copy);
            }
        }
    }

    xx_zip_write_internal_state *wstate = (xx_zip_write_internal_state *)xx_mem_alloc(sizeof(xx_zip_write_internal_state));
    if (!wstate) {
        xx_archive_write_state_free(state);
        return NULL;
    }
    xx_mem_zero(wstate, sizeof(xx_zip_write_internal_state));
    wstate->current_offset = 0;

    const xx_var *comment_var = xx_format_find_option(&state->options, XX_META_ID_COMMENT);
    if (comment_var) {
        const char *c_str = xx_var_get_str(comment_var);
        if (c_str) {
            xx_rt_strncpy(wstate->comment, c_str, sizeof(wstate->comment) - 1);
        }
    }

    state->internal_state = wstate;
    state->free_internal = xx_zip_write_internal_state_free;
    state->current_index = 0;
    state->total_records = 0;
    return state;
}

bool xx_zip_pack_archive_record(Abstractformat *self, xx_archive_write_state *state, const xx_archive_record *record, xx_io_device *source_dev, xx_pd_struct *pd)
{
    if (!self || !self->device || !state || !state->internal_state || !record) {
        return false;
    }
    xx_zip_write_internal_state *wstate = (xx_zip_write_internal_state *)state->internal_state;

    const char *orig_name = xx_archive_record_get_original_name(record);
    const wchar_t *orig_name_w = xx_archive_record_get_original_name_w(record);
    char *name_utf8 = NULL;
    if (orig_name && orig_name[0]) {
        name_utf8 = xx_str_dup(orig_name);
    } else if (orig_name_w && orig_name_w[0]) {
        name_utf8 = xx_str_unicode_to_utf8(orig_name_w);
    } else {
        name_utf8 = xx_str_dup("unnamed_file");
    }
    if (!name_utf8) {
        return false;
    }

    for (size_t i = 0; name_utf8[i]; ++i) {
        if (name_utf8[i] == '\\') {
            name_utf8[i] = '/';
        }
    }

    bool is_folder = xx_archive_record_get_meta_bool(record, XX_META_ID_IS_FOLDER, false);
    size_t name_len = xx_rt_strlen(name_utf8);
    if (name_len > 0 && name_utf8[name_len - 1] == '/') {
        is_folder = true;
    } else if (is_folder) {
        char *with_slash = xx_str_concat(name_utf8, "/");
        xx_str_free(name_utf8);
        name_utf8 = with_slash;
        if (!name_utf8) {
            return false;
        }
        name_len = xx_rt_strlen(name_utf8);
    }

    if (name_len > UINT16_MAX || wstate->current_offset < 0 || (uint64_t)wstate->current_offset > UINT32_MAX) {
        xx_str_free(name_utf8);
        return false;
    }

    uint16_t mod_time = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_LAST_MOD_TIME, 0x6000);
    uint16_t mod_date = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_LAST_MOD_DATE, 0x5D32);
    uint32_t ext_attrs = (uint32_t)xx_archive_record_get_meta_u64(record, XX_META_ID_EXTERNAL_ATTRS, 0);
    /* Only the host byte of a given "version made by" is used: the version
     * itself is the one this writer needs. A Unix host (3) makes readers
     * apply the mode in the high half of the external attributes. */
    uint8_t host_system = (uint8_t)(xx_archive_record_get_meta_u64(record, XX_META_ID_VERSION_MADE_BY, 0) >> 8);
    if (ext_attrs == 0) {
        ext_attrs = (uint32_t)xx_archive_record_get_meta_u64(record, XX_META_ID_ATTRIBUTES, is_folder ? 0x10 : 0x20);
    }

    uint16_t method = 8; /* Default for files is Deflate */
    const xx_var *opt_m = xx_format_find_option(&state->options, XX_META_ID_COMPRESSION_METHOD);
    if (opt_m) {
        method = (uint16_t)xx_var_get_u64(opt_m);
    }
    const xx_var *rec_m = xx_archive_record_find_meta(record, XX_META_ID_COMPRESSION_METHOD);
    if (rec_m) {
        method = (uint16_t)xx_var_get_u64(rec_m);
    }
    if (is_folder) {
        method = 0;
    }

    int level = method == 93U                                       ? XX_ZSTD_LEVEL_DEFAULT
                : method == 12U                                     ? XX_BZIP2_LEVEL_DEFAULT
                : method == 98U                                     ? XX_PPMD8_DEFAULT_ORDER
                : (method == 14U || method == 33U || method == 95U) ? XX_LZMA_LEVEL_DEFAULT
                                                                    : XX_DEFLATE_LEVEL_DEFAULT;
    const xx_var *opt_lvl = xx_format_find_option(&state->options, XX_META_ID_COMPRESSION_LEVEL);
    if (opt_lvl) {
        level = (int)xx_var_get_i64(opt_lvl);
    }
    const xx_var *rec_lvl = xx_archive_record_find_meta(record, XX_META_ID_COMPRESSION_LEVEL);
    if (rec_lvl) {
        level = (int)xx_var_get_i64(rec_lvl);
    }

    xx_deflate_pack_options_ex deflate_options = {0};
    if (method == 8U || method == 9U) {
        if (!xx_zip_pack_deflate_options(self, state, record, &deflate_options, pd)) {
            xx_str_free(name_utf8);
            return false;
        }
    }

    uint32_t encryption_method = XX_ZIP_ENCRYPTION_NONE;
    bool has_encryption_selector = false;
    const xx_var *opt_enc = xx_format_find_option(&state->options, XX_META_ID_ENCRYPTION_METHOD);
    if (opt_enc) {
        encryption_method = (uint32_t)xx_var_get_u64(opt_enc);
        has_encryption_selector = true;
    }
    const xx_var *rec_enc = xx_archive_record_find_meta(record, XX_META_ID_ENCRYPTION_METHOD);
    if (rec_enc) {
        encryption_method = (uint32_t)xx_var_get_u64(rec_enc);
        has_encryption_selector = true;
    }
    if (!has_encryption_selector && xx_archive_record_get_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false)) {
        encryption_method = XX_ZIP_ENCRYPTION_ZIPCRYPTO;
    }
    if (is_folder) {
        encryption_method = XX_ZIP_ENCRYPTION_NONE;
    }
    if (encryption_method > XX_ZIP_ENCRYPTION_AES_256) {
        xx_str_free(name_utf8);
        return false;
    }

    uint32_t crc = 0;
    uint32_t uncomp_size = 0;
    uint32_t comp_size = 0;
    uint32_t local_header_offset = (uint32_t)wstate->current_offset;
    uint16_t stored_method = method;
    uint16_t stored_flags = 0x0800U; /* UTF-8 */
    uint16_t version_needed = (method == 14U || method == 16U || method == 33U || method == 93U || method == 95U || method == 98U) ? 63U
                              : method == 12U                                                                                      ? 46U
                              : method == 10U                                                                                      ? 25U
                              : method == 9U                                                                                       ? 21U
                              : method >= 1U && method <= 6U                                                                       ? 10U
                                                                                                                                   : 20U;
    if (method == 6U || method == 14U) stored_flags |= 0x0002U;
    if (encryption_method != XX_ZIP_ENCRYPTION_NONE && version_needed < 20U) version_needed = 20U;
    if (encryption_method >= XX_ZIP_ENCRYPTION_AES_128 && version_needed < 51U) version_needed = 51U;
    uint8_t stored_extra[XX_ZIP_AES_EXTRA_FIELD_SIZE];
    uint16_t stored_extra_size = 0U;
    xx_mem_zero(stored_extra, sizeof(stored_extra));

    if (encryption_method != XX_ZIP_ENCRYPTION_NONE) {
        xx_zip_password password;
        xx_zip_grow_sink compressed;
        xx_io_device compressed_device;
        uint8_t random_data[16];
        uint8_t *envelope = NULL;
        size_t envelope_capacity = 0U;
        size_t envelope_size = 0U;
        int64_t staged_uncomp_size = 0;
        int64_t staged_comp_size = 0;
        uint32_t staged_crc = 0U;
        uint8_t aes_strength = xx_zip_encryption_aes_strength(encryption_method);
        bool packed = false;

        xx_mem_zero(&password, sizeof(password));
        xx_mem_zero(random_data, sizeof(random_data));
        xx_zip_grow_sink_init(&compressed_device, &compressed);

        if (!xx_zip_get_password(self, &state->options, &password)) {
            goto encrypted_cleanup;
        }
        if (!xx_zip_pack_source_staged(source_dev, name_utf8, method, &staged_uncomp_size, &staged_comp_size, &staged_crc, &compressed_device, &compressed, level,
                                       &deflate_options, pd)) {
            goto encrypted_cleanup;
        }

        if (staged_uncomp_size < 0 || (uint64_t)staged_uncomp_size > UINT32_MAX || compressed.size > UINT32_MAX) {
            goto encrypted_cleanup;
        }
        crc = staged_crc;
        uncomp_size = (uint32_t)staged_uncomp_size;

        if (encryption_method == XX_ZIP_ENCRYPTION_ZIPCRYPTO) {
            if (compressed.size > SIZE_MAX - XX_ZIPCRYPTO_HEADER_SIZE) {
                goto encrypted_cleanup;
            }
            envelope_capacity = compressed.size + XX_ZIPCRYPTO_HEADER_SIZE;
            envelope = (uint8_t *)xx_mem_alloc(envelope_capacity ? envelope_capacity : 1U);
            if (!envelope || !xx_zip_secure_random(random_data, XX_ZIPCRYPTO_RANDOM_HEADER_SIZE) ||
                !xx_zipcrypto_encrypt_envelope_progress(compressed.data, compressed.size, password.bytes, password.size, crc, mod_time, false, random_data, envelope,
                                                        envelope_capacity, &envelope_size, pd)) {
                goto encrypted_cleanup;
            }
        } else {
            size_t salt_size = xx_winzip_aes_salt_size(aes_strength);
            size_t overhead = salt_size + XX_WINZIP_AES_PASSWORD_VERIFIER_SIZE + XX_WINZIP_AES_AUTH_CODE_SIZE;
            if (salt_size == 0U || compressed.size > SIZE_MAX - overhead) {
                goto encrypted_cleanup;
            }
            envelope_capacity = compressed.size + overhead;
            envelope = (uint8_t *)xx_mem_alloc(envelope_capacity ? envelope_capacity : 1U);
            if (!envelope || !xx_zip_secure_random(random_data, salt_size) ||
                !xx_winzip_aes_encrypt_envelope_progress(compressed.data, compressed.size, password.bytes, password.size, aes_strength, random_data, salt_size, envelope,
                                                         envelope_capacity, &envelope_size, pd)) {
                goto encrypted_cleanup;
            }
            stored_method = 99U;
            stored_extra_size = XX_ZIP_AES_EXTRA_FIELD_SIZE;
            xx_zip_build_aes_extra(stored_extra, aes_strength, method);
        }

        if (envelope_size != envelope_capacity || envelope_size > UINT32_MAX || name_len > UINT16_MAX || wstate->current_offset < 0 ||
            (uint64_t)wstate->current_offset > UINT32_MAX) {
            goto encrypted_cleanup;
        }
        comp_size = (uint32_t)envelope_size;
        stored_flags |= 0x0001U;

        {
            xx_zip_local_header_t lh;
            uint64_t record_size = (uint64_t)sizeof(lh) + name_len + stored_extra_size + envelope_size;
            xx_mem_zero(&lh, sizeof(lh));
            if (record_size > UINT32_MAX - (uint64_t)local_header_offset) {
                goto encrypted_cleanup;
            }
            lh.signature = XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE;
            lh.version_needed = version_needed;
            lh.flags = stored_flags;
            lh.compression_method = stored_method;
            lh.last_mod_time = mod_time;
            lh.last_mod_date = mod_date;
            /* AE-2 deliberately stores zero instead of the plaintext CRC. */
            lh.crc32 = aes_strength ? 0U : crc;
            lh.compressed_size = comp_size;
            lh.uncompressed_size = uncomp_size;
            lh.filename_length = (uint16_t)name_len;
            lh.extra_field_length = stored_extra_size;

            if (xx_io_seek64(self->device, local_header_offset, SEEK_SET) != 0 || !xx_zip_write_exact(self->device, &lh, sizeof(lh)) ||
                !xx_zip_write_exact(self->device, name_utf8, name_len) || !xx_zip_write_exact(self->device, stored_extra, stored_extra_size) ||
                !xx_zip_write_exact(self->device, envelope, envelope_size)) {
                goto encrypted_cleanup;
            }
            wstate->current_offset += (int64_t)record_size;
        }

        if (aes_strength) {
            crc = 0U;
        }
        packed = true;

    encrypted_cleanup:
        if (envelope) {
            xx_mem_free(envelope);
        }
        xx_mem_zero(random_data, sizeof(random_data));
        xx_zip_grow_sink_cleanup(&compressed);
        xx_zip_cleanup_password(&password);
        if (!packed) {
            xx_str_free(name_utf8);
            return false;
        }
    } else if (method == 0) {
        if (!is_folder) {
            int64_t src_size = 0;
            if (xx_store_prepare_source(source_dev, name_utf8, &src_size, &crc, pd)) {
                uncomp_size = (uint32_t)src_size;
                comp_size = (uint32_t)src_size;
            }
        }

        xx_zip_local_header_t lh;
        xx_mem_zero(&lh, sizeof(lh));
        lh.signature = XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE;
        lh.version_needed = 20;
        lh.flags = 0x0800;         /* UTF-8 */
        lh.compression_method = 0; /* STORE */
        lh.last_mod_time = mod_time;
        lh.last_mod_date = mod_date;
        lh.crc32 = crc;
        lh.compressed_size = comp_size;
        lh.uncompressed_size = uncomp_size;
        lh.filename_length = (uint16_t)name_len;
        lh.extra_field_length = 0;

        xx_io_seek64(self->device, local_header_offset, SEEK_SET);
        xx_io_write(self->device, &lh, sizeof(lh));
        xx_io_write(self->device, name_utf8, name_len);

        if (!is_folder && comp_size > 0) {
            if (!xx_store_pack_source(source_dev, name_utf8, (int64_t)comp_size, self->device, pd)) {
                xx_str_free(name_utf8);
                return false;
            }
        }

        wstate->current_offset += sizeof(lh) + name_len + comp_size;
    } else if ((method >= 1U && method <= 6U) || method == 10U || method == 12U || method == 14U || method == 16U || method == 33U || method == 93U || method == 95U ||
               method == 98U) {
        xx_zip_grow_sink compressed;
        xx_io_device compressed_device;
        int64_t staged_uncomp_size = 0;
        int64_t staged_comp_size = 0;
        uint32_t staged_crc = 0U;
        bool packed = false;

        xx_zip_grow_sink_init(&compressed_device, &compressed);
        do {
            xx_zip_local_header_t lh;
            uint64_t record_size;
            uint64_t record_end;

            bool compression_ok = xx_zip_pack_source_staged(source_dev, name_utf8, method, &staged_uncomp_size, &staged_comp_size, &staged_crc, &compressed_device,
                                                            &compressed, level, &deflate_options, pd);
            if (!compression_ok || staged_uncomp_size < 0 || staged_comp_size < 0 || (uint64_t)staged_uncomp_size > UINT32_MAX || compressed.size > UINT32_MAX ||
                (uint64_t)staged_comp_size != (uint64_t)compressed.size) {
                break;
            }

            record_size = (uint64_t)sizeof(lh) + (uint64_t)name_len + (uint64_t)compressed.size;
            if (record_size > (uint64_t)UINT32_MAX - (uint64_t)local_header_offset) {
                break;
            }
            record_end = (uint64_t)local_header_offset + record_size;

            crc = staged_crc;
            uncomp_size = (uint32_t)staged_uncomp_size;
            comp_size = (uint32_t)compressed.size;

            xx_mem_zero(&lh, sizeof(lh));
            lh.signature = XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE;
            lh.version_needed = version_needed;
            lh.flags = stored_flags;
            lh.compression_method = stored_method;
            lh.last_mod_time = mod_time;
            lh.last_mod_date = mod_date;
            lh.crc32 = crc;
            lh.compressed_size = comp_size;
            lh.uncompressed_size = uncomp_size;
            lh.filename_length = (uint16_t)name_len;
            lh.extra_field_length = 0U;

            if (xx_io_seek64(self->device, local_header_offset, SEEK_SET) != 0 || !xx_zip_write_exact(self->device, &lh, sizeof(lh)) ||
                !xx_zip_write_exact(self->device, name_utf8, name_len) || !xx_zip_write_exact(self->device, compressed.data, compressed.size)) {
                break;
            }

            wstate->current_offset = (int64_t)record_end;
            packed = true;
        } while (false);

        xx_zip_grow_sink_cleanup(&compressed);
        if (!packed) {
            xx_str_free(name_utf8);
            return false;
        }
    } else if (method == 8 || method == 9) {
        xx_zip_local_header_t lh;
        xx_mem_zero(&lh, sizeof(lh));
        lh.signature = XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE;
        lh.version_needed = version_needed;
        lh.flags = 0x0800; /* UTF-8 */
        lh.compression_method = method;
        lh.last_mod_time = mod_time;
        lh.last_mod_date = mod_date;
        lh.crc32 = 0;
        lh.compressed_size = 0;
        lh.uncompressed_size = 0;
        lh.filename_length = (uint16_t)name_len;
        lh.extra_field_length = 0;

        xx_io_seek64(self->device, local_header_offset, SEEK_SET);
        xx_io_write(self->device, &lh, sizeof(lh));
        xx_io_write(self->device, name_utf8, name_len);

        int64_t data_start = (int64_t)(local_header_offset + sizeof(lh) + name_len);
        int64_t out_uncomp = 0;
        int64_t out_comp = 0;
        uint32_t comp_crc = 0;

        if (!is_folder) {
            bool compression_ok =
                xx_deflate_pack_source_with_options_ex(source_dev, name_utf8, &out_uncomp, &out_comp, &comp_crc, self->device, level, method == 9U, &deflate_options, pd);
            if (compression_ok && out_uncomp == 0 && out_comp == 0) {
                static const uint8_t empty_stream[2] = {0x03U, 0x00U};
                compression_ok = xx_zip_write_exact_progress(self->device, empty_stream, sizeof(empty_stream), pd);
                if (compression_ok) out_comp = (int64_t)sizeof(empty_stream);
            }
            if (!compression_ok || out_uncomp < 0 || out_comp < 0 || (uint64_t)out_uncomp > UINT32_MAX || (uint64_t)out_comp > UINT32_MAX) {
                xx_str_free(name_utf8);
                return false;
            }
        }

        crc = comp_crc;
        uncomp_size = (uint32_t)out_uncomp;
        comp_size = (uint32_t)out_comp;

        /* Rewrite local header with final CRC and sizes */
        lh.crc32 = crc;
        lh.compressed_size = comp_size;
        lh.uncompressed_size = uncomp_size;

        xx_io_seek64(self->device, local_header_offset, SEEK_SET);
        xx_io_write(self->device, &lh, sizeof(lh));

        int64_t data_end = data_start + comp_size;
        xx_io_seek64(self->device, data_end, SEEK_SET);
        wstate->current_offset = data_end;
    } else {
        xx_str_free(name_utf8);
        return false;
    }

    if (wstate->count >= wstate->capacity) {
        size_t new_cap = wstate->capacity == 0 ? 8 : wstate->capacity * 2;
        xx_zip_cd_entry_record *new_entries = (xx_zip_cd_entry_record *)xx_mem_realloc(wstate->entries, new_cap * sizeof(xx_zip_cd_entry_record));
        if (!new_entries) {
            xx_str_free(name_utf8);
            return false;
        }
        wstate->entries = new_entries;
        wstate->capacity = new_cap;
    }

    xx_zip_cd_entry_record *entry = &wstate->entries[wstate->count];
    entry->filename = name_utf8;
    entry->filename_length = (uint16_t)name_len;
    entry->crc32 = crc;
    entry->compressed_size = comp_size;
    entry->uncompressed_size = uncomp_size;
    entry->local_header_offset = local_header_offset;
    entry->compression_method = stored_method;
    entry->flags = stored_flags;
    entry->version_needed = version_needed;
    entry->extra_field_length = stored_extra_size;
    xx_mem_copy(entry->extra_field, stored_extra, stored_extra_size);
    entry->last_mod_time = mod_time;
    entry->last_mod_date = mod_date;
    entry->external_attrs = ext_attrs;
    entry->host_system = host_system;

    wstate->count++;
    state->current_index = (int64_t)wstate->count;
    state->total_records = (int64_t)wstate->count;
    return true;
}

bool xx_zip_finalize_archive_records_writing(Abstractformat *self, xx_archive_write_state *state, xx_pd_struct *pd)
{
    (void)pd;
    if (!self || !self->device || !state || !state->internal_state) {
        return false;
    }
    xx_zip_write_internal_state *wstate = (xx_zip_write_internal_state *)state->internal_state;

    uint32_t cd_offset = (uint32_t)wstate->current_offset;
    xx_io_seek64(self->device, cd_offset, SEEK_SET);

    for (size_t i = 0; i < wstate->count; ++i) {
        const xx_zip_cd_entry_record *e = &wstate->entries[i];

        xx_zip_central_directory_header_t cdh;
        xx_mem_zero(&cdh, sizeof(cdh));
        cdh.signature = XX_ZIP_CENTRAL_DIRECTORY_HEADER_SIGNATURE;
        cdh.version_made_by = (uint16_t)(((uint16_t)e->host_system << 8) | (e->version_needed & 0xFFU));
        cdh.version_needed = e->version_needed;
        cdh.flags = e->flags;
        cdh.compression_method = e->compression_method;
        cdh.last_mod_time = e->last_mod_time;
        cdh.last_mod_date = e->last_mod_date;
        cdh.crc32 = e->crc32;
        cdh.compressed_size = e->compressed_size;
        cdh.uncompressed_size = e->uncompressed_size;
        cdh.filename_length = e->filename_length;
        cdh.extra_field_length = e->extra_field_length;
        cdh.comment_length = 0;
        cdh.disk_number_start = 0;
        cdh.internal_attrs = 0;
        cdh.external_attrs = e->external_attrs;
        cdh.relative_offset_local_header = e->local_header_offset;

        if (!xx_zip_write_exact(self->device, &cdh, sizeof(cdh)) || !xx_zip_write_exact(self->device, e->filename, e->filename_length) ||
            !xx_zip_write_exact(self->device, e->extra_field, e->extra_field_length)) {
            return false;
        }

        wstate->current_offset += sizeof(cdh) + e->filename_length + e->extra_field_length;
    }

    uint32_t cd_size = (uint32_t)(wstate->current_offset - cd_offset);

    uint16_t comment_len = (uint16_t)xx_rt_strlen(wstate->comment);
    xx_zip_eocd_t eocd;
    xx_mem_zero(&eocd, sizeof(eocd));
    eocd.signature = XX_ZIP_EOCD_SIGNATURE;
    eocd.disk_number = 0;
    eocd.cd_start_disk = 0;
    eocd.records_on_disk = (uint16_t)wstate->count;
    eocd.total_records = (uint16_t)wstate->count;
    eocd.cd_size = cd_size;
    eocd.cd_offset = cd_offset;
    eocd.comment_length = comment_len;

    xx_io_write(self->device, &eocd, sizeof(eocd));
    if (comment_len > 0) {
        xx_io_write(self->device, wstate->comment, comment_len);
    }
    wstate->current_offset += sizeof(eocd) + comment_len;

    self->format_size = wstate->current_offset;
    self->number_of_archive_records = wstate->count;
    self->is_valid = true;
    self->base_info_handled = true;

    return true;
}

void xx_zip_free_archive_records_writing(Abstractformat *self, xx_archive_write_state *state)
{
    (void)self;
    if (!state) {
        return;
    }
    xx_archive_write_state_free(state);
}

#else
xx_archive_write_state *xx_zip_create_archive_records_writing(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    (void)options;
    (void)pd;
    return NULL;
}
bool xx_zip_pack_archive_record(Abstractformat *self, xx_archive_write_state *state, const xx_archive_record *record, xx_io_device *source, xx_pd_struct *pd)
{
    (void)self;
    (void)state;
    (void)record;
    (void)source;
    (void)pd;
    return false;
}
bool xx_zip_finalize_archive_records_writing(Abstractformat *self, xx_archive_write_state *state, xx_pd_struct *pd)
{
    (void)self;
    (void)state;
    (void)pd;
    return false;
}
void xx_zip_free_archive_records_writing(Abstractformat *self, xx_archive_write_state *state)
{
    (void)self;
    (void)state;
}
#endif

bool xx_zip_is_zip64(const xx_zip *zip)
{
    return zip ? zip->is_zip64 : false;
}

uint64_t xx_zip_get_number_of_records(const xx_zip *zip)
{
    return zip ? zip->number_of_records : 0;
}

int64_t xx_zip_get_cd_offset(const xx_zip *zip)
{
    return zip ? zip->cd_offset : -1;
}

int64_t xx_zip_get_cd_size(const xx_zip *zip)
{
    return zip ? zip->cd_size : 0;
}

int64_t xx_zip_get_eocd_offset(const xx_zip *zip)
{
    return zip ? zip->eocd_offset : -1;
}

const char *xx_zip_get_comment(const xx_zip *zip)
{
    return zip ? zip->comment : "";
}

/* ========================================================================= */
/* --- Data Struct Id <-> String Conversion                              --- */
/* ========================================================================= */

static bool xx_zip_record_name_equals(const xx_archive_record *record, const char *name)
{
    const char *original = xx_archive_record_get_original_name(record);
    char *owned_name = NULL;
    bool matches;
    if (!original) {
        const wchar_t *wide_name = xx_archive_record_get_original_name_w(record);
        if (wide_name) owned_name = xx_str_unicode_to_utf8(wide_name);
        original = owned_name;
    }
    matches = original && !xx_rt_strcmp(original, name);
    xx_str_free(owned_name);
    return matches;
}

static bool xx_zip_read_bounded_record(xx_zip *zip, const xx_archive_record *record, size_t max_output, size_t max_input, bool prefix, uint8_t **data,
                                       size_t *size, xx_pd_struct *pd)
{
    uint8_t local[30];
    uint64_t packed_size, declared_size;
    uint16_t flags, method;
    /* Member data ends where the central directory starts, or at the end of
     * a local run, which has no central directory. */
    int64_t data_offset, cd_offset = xx_zip_is_local_run(zip) ? zip->format.format_size : zip->cd_offset;
    size_t input_size, output_limit, written = 0;
    uint8_t *input, *output;
    bool ok;

    if (!record || record->header_offset < 0 || record->compressed_size < 0 || cd_offset < (int64_t)sizeof(local) ||
        record->header_offset > cd_offset - (int64_t)sizeof(local)) return false;
    packed_size = (uint64_t)record->compressed_size;
    declared_size = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, UINT64_MAX);
    flags = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_FLAGS, UINT64_MAX);
    method = (uint16_t)xx_archive_record_get_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, UINT64_MAX);
    if ((flags & 0x41U) || (method != 0U && method != 8U) || declared_size == UINT64_MAX ||
        (!prefix && (packed_size > max_input || declared_size > max_output || (method == 0U && packed_size > max_output))) ||
        (prefix && (!packed_size || !declared_size))) return false;

    /* Read just the fixed header. The ordinary extraction resolver may fetch
     * a local-header cache window that extends past the requested input cap. */
    if (!xx_io_read_at(zip->format.device, record->header_offset, local, sizeof(local)) ||
        xx_data_get_u32(local, sizeof(local), 0, false) != XX_ZIP_LOCAL_FILE_HEADER_SIGNATURE || (xx_zip_read_le16_bytes(local + 6) & 0x41U) ||
        xx_zip_read_le16_bytes(local + 8) != method) return false;
    data_offset = record->header_offset + (int64_t)sizeof(local);
    if ((int64_t)xx_zip_read_le16_bytes(local + 26) + xx_zip_read_le16_bytes(local + 28) > cd_offset - data_offset) return false;
    data_offset += (int64_t)xx_zip_read_le16_bytes(local + 26) + xx_zip_read_le16_bytes(local + 28);
    if (packed_size > (uint64_t)(cd_offset - data_offset) || xx_pd_is_stopped(pd)) return false;

    input_size = packed_size < max_input ? (size_t)packed_size : max_input;
    output_limit = prefix && declared_size < max_output ? (size_t)declared_size : max_output;
    if (method == 0U && input_size > output_limit) input_size = output_limit;
    input = (uint8_t *)xx_mem_alloc(input_size ? input_size : 1U);
    if (!input) return false;
    if (input_size && !xx_io_read_at(zip->format.device, data_offset, input, input_size)) {
        xx_mem_free(input);
        return false;
    }
    if (method == 0U || (prefix && !input_size)) {
        *data = input;
        *size = input_size;
        return true;
    }
    output = (uint8_t *)xx_mem_alloc(output_limit ? output_limit : 1U);
    ok = output && input_size && xx_deflate_decompress_memory_flags(input, input_size, output, output_limit, &written, false,
                                                                   prefix ? XX_DEFLATE_UNPACK_PREFIX : 0U);
    xx_mem_free(input);
    if (!ok) {
        xx_mem_free(output);
        return false;
    }
    *data = output;
    *size = written;
    return true;
}

bool xx_zip_read_file_bounded(xx_zip *zip, const char *name, size_t max_output, size_t max_input, bool prefix, uint8_t **data, size_t *size,
                              xx_pd_struct *pd)
{
    xx_archive_record_state *state;
    uint64_t visited = 0;
    bool ok = false;
    if (data) *data = NULL;
    if (size) *size = 0;
    if (!zip || !name || !*name || !data || !size || !zip->format.device || zip->is_split || zip->is_zip64 || xx_pd_is_stopped(pd)) return false;
    /* A signature lookup is metadata-only until it finds the named record. */
    state = xx_zip_create_archive_records_reading_impl(&zip->format, NULL, pd, false);
    while (state && state->has_record && visited++ < 100000U && !xx_pd_is_stopped(pd)) {
        const xx_archive_record *record = xx_zip_get_current_archive_record(&zip->format, state);
        if (record && xx_zip_record_name_equals(record, name)) {
            ok = xx_zip_read_bounded_record(zip, record, max_output, max_input, prefix, data, size, pd);
            break;
        }
        if (!xx_zip_archive_record_move_to_next(&zip->format, state, NULL)) break;
    }
    if (state) xx_zip_free_archive_records_reading(&zip->format, state);
    return ok;
}

bool xx_zip_read_file(xx_zip *zip, const char *name, size_t limit, uint8_t **data, size_t *size, xx_pd_struct *pd)
{
    xx_zip probe;
    xx_archive_record_state *state = NULL;
    uint8_t *decoded = NULL;
    uint64_t visited = 0;
    bool ok = false;
    if (data) *data = NULL;
    if (size) *size = 0;
    if (!zip || !data || !size || !name || !zip->format.device || xx_pd_is_stopped(pd)) return false;
    /* A plain ZIP view prevents derived APK/JAR identity callbacks from
     * recursively requesting their own required member. */
    xx_zip_init(&probe, zip->format.device, zip->format.base_address);
    if (!xx_zip_handle_base_info(&probe.format, pd)) goto done;
    state = xx_zip_create_archive_records_reading(&probe.format, NULL, NULL);
    while (state && state->has_record && visited++ < 100000U && !xx_pd_is_stopped(pd)) {
        const xx_archive_record *record = xx_zip_get_current_archive_record(&probe.format, state);
        if (xx_zip_record_name_equals(record, name)) {
            uint64_t expected = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, UINT64_MAX);
            xx_zip_buffer_sink sink;
            xx_io_device destination;
            if (expected > limit || expected >= SIZE_MAX || record->compressed_size < 0 || (uint64_t)record->compressed_size > limit ||
                xx_archive_record_get_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false))
                break;
            decoded = (uint8_t *)xx_mem_alloc((size_t)expected + 1U);
            if (!decoded) break;
            xx_zip_init_buffer_sink(&destination, &sink, decoded, (size_t)expected);
            if (xx_zip_unpack_current_archive_record_to_device(&probe.format, state, &destination, pd) && sink.position == (size_t)expected && !xx_pd_is_stopped(pd)) {
                decoded[(size_t)expected] = 0;
                *data = decoded;
                *size = (size_t)expected;
                decoded = NULL;
                ok = true;
            }
            break;
        }
        if (!xx_zip_archive_record_move_to_next(&probe.format, state, NULL)) break;
    }
done:
    xx_mem_free(decoded);
    if (state) xx_zip_free_archive_records_reading(&probe.format, state);
    xx_zip_destroy(&probe);
    return ok;
}
