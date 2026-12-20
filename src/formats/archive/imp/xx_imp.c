/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IMP archives (Technelysium's IMP archiver).
 *
 * This is not the ZIP "implode" method and not PKWARE DCL "explode"; the
 * coder is a block driver over a solid stream, and a member is a byte range
 * of the decoded stream rather than a range of the file.
 *
 * Archive header, 42 bytes at the start of the format:
 *
 *   0x00  char[4]  "IMP\n"
 *   0x04  u32 LE   offset of the directory, which begins "IMPDE\0"
 *   0x08  u32 LE   number of member records
 *   0x26  u16 LE   archive flags; 0x0001 and 0x0004 are features this reader
 *                  does not implement and are refused
 *   0x28  u16 LE   the low half of the CRC-32 of these 42 bytes computed
 *                  with the two CRC bytes themselves taken as zero
 *
 * The directory is COMPRESSED, with the same LZ77 coder the members use, so
 * nothing can be listed without decoding it first. It is a chain of chunks,
 * each opening with "IMPDE\0" and a block header giving its decoded and
 * packed sizes; a chunk decodes to at most 0x2000 bytes. A member record
 * never straddles a chunk: when the tail of a chunk is too short for one,
 * the walk moves to the next chunk, so the chunk boundaries have to be kept
 * rather than flattened into one buffer.
 *
 * Member record, 0x26 bytes plus three variable-length tails:
 *
 *   0x00  u16 LE   version; the low 12 bits must be below 0x010b
 *   0x04  u32 LE   file offset of the member's solid stream, which begins
 *                  with its own six-byte "IMP.." signature
 *   0x0a  u8       extra length
 *   0x0b  u8       attributes; bits 1..2 select the x86 branch converter
 *                  (2 = 16 bit, 4 = 32 bit)
 *   0x0c  u32 LE   the member's offset inside the DECODED solid stream
 *   0x10  u32 LE   decoded size of the member
 *   0x14  u32 LE   CRC-32 (zlib) of the decoded member, compared after decode
 *   0x18  u16 LE   aux length
 *   0x1a  u16 LE   name length
 *   0x20  u16 LE   time, low half
 *   0x22  u16 LE   time, high half
 *   0x24  u16 LE   the low half of the CRC-32 of the whole record, these two
 *                  bytes taken as zero
 *   0x26  char[]   name, then the extra bytes, then the aux bytes
 *
 * At the member's offset inside the decoded stream sits an 11-byte in-stream
 * header (u32 size, u16 name length, u16 version, u16 crc16, u8 attributes)
 * and that many name bytes; the payload follows. The codec skips it.
 *
 * Because the directory records live inside a compressed chunk they have no
 * individual file offset: every member reports the directory's own offset as
 * its header offset, and the record's decoded length as its header size.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/imp/xx_imp.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/imp/xx_imp.h"
#include "xxfclib/algo/crc/xx_crc.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_IMP_COPY_CHUNK (64 * 1024)

typedef struct xx_imp_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_imp_member;

typedef struct xx_imp_stream_s {
    xx_imp_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_imp_stream;

static void xx_imp_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_imp_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_imp_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_imp_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_imp_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_imp_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_imp_add(xx_imp_stream *stream, const xx_imp_member *member)
{
    xx_imp_member *grown = (xx_imp_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_IMP_HEADER_SIZE 0x2a
#define XX_IMP_RECORD_SIZE XX_IMP_DIRECTORY_RECORD_SIZE /* 0x26, from xx_imp.h */
#define XX_IMP_MAX_MEMBERS 100000
#define XX_IMP_MAX_DIRECTORY 0x400000 /* packed directory bytes considered */
#define XX_IMP_MAX_CHUNKS 65536
#define XX_IMP_CHUNK_SLACK 0x2000 /* the codec's per-chunk decode ceiling: the last chunk may overshoot the record total by this much */
#define XX_IMP_UNSUPPORTED_FLAGS 0x0005u
#define XX_IMP_MAX_NAME 4096
#define XX_IMP_MAX_DECODED (256 * 1024 * 1024)
#define XX_IMP_MAX_STREAM (256 * 1024 * 1024) /* a member is a slice of a solid stream, so the whole tail has to be resident */

typedef struct xx_imp_record_s {
    int64_t stream_base;   /* file offset of the solid stream, base-relative */
    int64_t stream_offset; /* offset inside that stream once decoded */
    int64_t decoded_size;
    uint32_t crc32; /* record +0x14 */
    uint8_t attributes;
} xx_imp_record;

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static uint16_t xx_imp_check16(const uint8_t *data, size_t size, size_t hole);
static bool xx_imp_name_byte_ok(uint8_t byte);
static bool xx_imp_record_add(xx_imp_record **records, size_t *count, const xx_imp_record *entry);
static bool xx_imp_walk(Abstractformat *self, xx_pd_struct *pd, xx_imp_stream *stream, xx_imp_record **records, size_t *record_count);
static xx_imp_stream *xx_imp_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_imp_same_member(const xx_imp_member *left, const xx_imp_member *right);
static bool xx_imp_decode(Abstractformat *self, const xx_imp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The per-member facts the directory carries that the generator's member
 * struct has nowhere to put: a member's position inside the DECODED solid
 * stream, and the attribute byte that selects the branch converter. Built in
 * the same order as the members, one to one. */

/* CRC-32 of @p data with the two bytes at @p hole taken as zero, which is how
 * both the archive header and every record store their own checksum. Computed
 * in three runs rather than by editing the buffer, so the check has no side
 * effect on the decoded directory. */
static uint16_t xx_imp_check16(const uint8_t *data, size_t size, size_t hole)
{
    static const uint8_t zeros[2] = {0U, 0U};
    uint32_t crc;

    if (size < hole + 2U) return 0xFFFFU; /* cannot match a stored value */
    crc = xx_crc32_calc(0U, data, hole);
    crc = xx_crc32_calc(crc, zeros, 2U);
    crc = xx_crc32_calc(crc, data + hole + 2U, size - hole - 2U);
    return (uint16_t)(crc & 0xFFFFU);
}

/* IMP names come from DOS and early Windows and are raw bytes in the
 * writer's code page, so high bytes are passed through; a control byte is
 * not a name. */
static bool xx_imp_name_byte_ok(uint8_t byte)
{
    return byte >= 0x20U && byte != 0x7FU;
}

static bool xx_imp_record_add(xx_imp_record **records, size_t *count, const xx_imp_record *entry)
{
    xx_imp_record *grown = (xx_imp_record *)xx_mem_realloc(*records, sizeof(*grown) * (*count + 1U));

    if (!grown) return false;
    *records = grown;
    (*records)[(*count)++] = *entry;
    return true;
}

/* The single walk of the archive, shared by the parse and the decode. The
 * directory has to be decoded before anything can be listed, and the decode
 * needs facts the member struct cannot carry, so both callers run this and
 * the two views are built side by side in the same pass. */
static bool xx_imp_walk(Abstractformat *self, xx_pd_struct *pd, xx_imp_stream *stream, xx_imp_record **records, size_t *record_count)
{
    uint8_t header[XX_IMP_HEADER_SIZE];
    uint8_t tag[6];
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    uint32_t *chunk_sizes = NULL;
    char *name = NULL;
    int64_t total;
    int64_t span;
    int64_t directory_offset;
    int64_t packed_size;
    int64_t plain_capacity;
    size_t chunk_capacity;
    size_t chunk_count = 0U;
    size_t written = 0U;
    size_t chunk = 0U;
    size_t chunk_base = 0U;
    size_t position = 0U;
    uint32_t records_declared;
    uint32_t record_index;
    bool result = false;

    if (!self || !self->device || !stream || self->base_address < 0) {
        return false;
    }
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return false;
    span = total - self->base_address;
    if (span < XX_IMP_HEADER_SIZE) return false;
    /* The codec refuses anything past 2 GiB, and every offset below is a
     * 32-bit field, so a larger span could never be addressed anyway. */
    if (span > 0x7FFFFFFF) return false;
    if (!xx_imp_read_at(self, self->base_address, header, sizeof(header))) {
        return false;
    }
    if (header[0] != (uint8_t)'I' || header[1] != (uint8_t)'M' || header[2] != (uint8_t)'P' || header[3] != (uint8_t)'\n') {
        return false;
    }
    /* Four magic bytes are not enough on their own -- "IMP\n" occurs in text.
     * The header's own CRC-16 is what makes this format identifiable, and it
     * is the check a later reader must not turn advisory. */
    if (xx_imp_check16(header, sizeof(header), 0x28U) != xx_data_get_u16(header + 0x28, 2, 0, false)) {
        return false;
    }

    directory_offset = (int64_t)xx_data_get_u32(header + 4, 4, 0, false);
    records_declared = xx_data_get_u32(header + 8, 4, 0, false);
    /* Flags 0x0001 and 0x0004 turn on container features with no support
     * here; listing under them would describe members that are not laid out
     * the way this walk assumes. */
    if (xx_data_get_u16(header + 0x26, 2, 0, false) & XX_IMP_UNSUPPORTED_FLAGS) return false;
    if (records_declared > (uint32_t)XX_IMP_MAX_MEMBERS) return false;

    if (records_declared == 0U) {
        /* A valid, empty archive: the header CRC already vouched for it. */
        stream->archive_size = span;
        return true;
    }

    if (!xx_imp_range_within(span, directory_offset, 6)) return false;
    if (!xx_imp_read_at(self, self->base_address + directory_offset, tag, sizeof(tag))) {
        return false;
    }
    if (tag[0] != (uint8_t)'I' || tag[1] != (uint8_t)'M' || tag[2] != (uint8_t)'P' || tag[3] != (uint8_t)'D' || tag[4] != (uint8_t)'E' || tag[5] != 0U) {
        return false;
    }

    packed_size = span - directory_offset;
    if (packed_size > XX_IMP_MAX_DIRECTORY) packed_size = XX_IMP_MAX_DIRECTORY;
    /* The chunk walk stops once the decoded total reaches records * 0x26, and
     * one more chunk can overshoot by its own ceiling, so this bound is exact
     * rather than a guess. */
    plain_capacity = (int64_t)records_declared * XX_IMP_RECORD_SIZE + XX_IMP_CHUNK_SLACK;
    /* Every chunk consumes at least its six-byte tag plus a packed count. */
    chunk_capacity = (size_t)(packed_size / 7) + 2U;
    if (chunk_capacity > (size_t)XX_IMP_MAX_CHUNKS) {
        chunk_capacity = (size_t)XX_IMP_MAX_CHUNKS;
    }

    packed = (uint8_t *)xx_mem_alloc((size_t)packed_size);
    plain = (uint8_t *)xx_mem_alloc((size_t)plain_capacity);
    chunk_sizes = (uint32_t *)xx_mem_alloc(sizeof(uint32_t) * chunk_capacity);
    name = (char *)xx_mem_alloc((size_t)XX_IMP_MAX_NAME + 1U);
    if (!packed || !plain || !chunk_sizes || !name) goto done;
    if (!xx_imp_read_at(self, self->base_address + directory_offset, packed, (size_t)packed_size)) {
        goto done;
    }
    if (pd && xx_pd_is_stopped(pd)) goto done;
    if (!xx_imp_decode_directory(packed, (size_t)packed_size, records_declared, plain, (size_t)plain_capacity, chunk_sizes, chunk_capacity, &chunk_count, &written)) {
        goto done;
    }
    if (chunk_count == 0U) goto done;

    for (record_index = 0U; record_index < records_declared; ++record_index) {
        xx_imp_member member;
        xx_imp_record entry;
        const uint8_t *record;
        int64_t record_total;
        int64_t stream_base;
        int64_t decoded_size;
        int32_t name_length;
        int32_t index;

        if (pd && xx_pd_is_stopped(pd)) goto done;
        /* A record never straddles a chunk: a tail too short for the fixed
         * part is padding, and the next record starts at the next chunk. */
        while ((chunk_sizes[chunk] - position) < (size_t)XX_IMP_RECORD_SIZE) {
            chunk_base += chunk_sizes[chunk];
            ++chunk;
            if (chunk >= chunk_count) goto done;
            position = 0U;
        }
        record = plain + chunk_base + position;

        /* The version field is the format's own compatibility gate. */
        if ((xx_data_get_u16(record, 2, 0, false) & 0x0FFFU) >= 0x010BU) goto done;
        name_length = (int32_t)xx_data_get_u16(record + 0x1A, 2, 0, false);
        record_total = (int64_t)XX_IMP_RECORD_SIZE + (int64_t)name_length + (int64_t)record[0x0A] + (int64_t)xx_data_get_u16(record + 0x18, 2, 0, false);
        if ((int64_t)(chunk_sizes[chunk] - position) < record_total) goto done;
        /* Each record carries its own CRC-16 as well. With the directory
         * itself decoded from a compressed chunk, this is what tells a
         * correct decode from one that produced plausible bytes. */
        if (xx_imp_check16(record, (size_t)record_total, 0x24U) != xx_data_get_u16(record + 0x24, 2, 0, false)) {
            goto done;
        }

        stream_base = (int64_t)xx_data_get_u32(record + 4, 4, 0, false);
        decoded_size = (int64_t)xx_data_get_u32(record + 0x10, 4, 0, false);
        /* The solid stream must be inside the file and must carry its own
         * signature. The codec skips six bytes there without checking them,
         * so this is the only thing standing between a wrong stream base and
         * a block driver started on arbitrary bytes. Only the three-letter
         * prefix is required: the exact six-byte spelling is the codec's
         * documented contract rather than something any writer confirms. */
        if (!xx_imp_range_within(span, stream_base, 6)) goto done;
        if (!xx_imp_read_at(self, self->base_address + stream_base, tag, 6)) {
            goto done;
        }
        if (tag[0] != (uint8_t)'I' || tag[1] != (uint8_t)'M' || tag[2] != (uint8_t)'P') {
            goto done;
        }
        if (decoded_size > XX_IMP_MAX_DECODED) goto done;

        if (name_length > XX_IMP_MAX_NAME) goto done;
        for (index = 0; index < name_length; ++index) {
            uint8_t byte = record[XX_IMP_RECORD_SIZE + index];

            if (byte == 0U) break;
            if (byte == (uint8_t)'\\') byte = (uint8_t)'/';
            if (!xx_imp_name_byte_ok(byte)) goto done;
            name[index] = (char)byte;
        }
        name[index] = '\0';
        /* An unnamed member cannot be listed or written out. */
        if (index == 0) goto done;

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) goto done;
        /* The record has no file offset of its own; see the file comment. */
        member.header_offset = self->base_address + directory_offset;
        member.header_size = record_total;
        member.data_offset = self->base_address + stream_base;
        /* The stream is solid, so a member has no packed size of its own:
         * what it costs to reach it is the whole stream from its base. */
        member.compressed_size = span - stream_base;
        member.uncompressed_size = decoded_size;
        /* IMP has no per-member method number -- the method is chosen per
         * block inside the stream. The attribute byte is the only per-member
         * coder selector the container has (bits 1..2 pick the x86 branch
         * converter), so it is what is published raw here. */
        member.method = (uint32_t)record[0x0B];
        member.timestamp = (uint64_t)xx_data_get_u16(record + 0x20, 2, 0, false) | ((uint64_t)xx_data_get_u16(record + 0x22, 2, 0, false) << 16);
        member.is_folder = false;
        if (!xx_imp_add(stream, &member)) {
            xx_str_free(member.name);
            goto done;
        }

        if (records) {
            xx_mem_zero(&entry, sizeof(entry));
            entry.stream_base = stream_base;
            entry.stream_offset = (int64_t)xx_data_get_u32(record + 0x0C, 4, 0, false);
            entry.decoded_size = decoded_size;
            entry.attributes = record[0x0B];
            entry.crc32 = xx_data_get_u32(record + 0x14, 4, 0, false);
            if (!xx_imp_record_add(records, record_count, &entry)) goto done;
        }

        position += (size_t)record_total;
    }

    stream->archive_size = span;
    result = true;

done:
    xx_mem_free(packed);
    xx_mem_free(plain);
    xx_mem_free(chunk_sizes);
    xx_str_free(name);
    return result;
}

static xx_imp_stream *xx_imp_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_imp_stream *stream = (xx_imp_stream *)xx_mem_alloc(sizeof(*stream));

    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));
    if (!xx_imp_walk(self, pd, stream, NULL, NULL)) goto fail;
    return stream;

fail:
    xx_imp_stream_free(stream);
    return NULL;
}

/* Compare a published member against one the walk just rebuilt. The two come
 * from the same pass over the same bytes, so equality across every published
 * field is equality of the record -- and where it is not (two records alike
 * in all of them but pointing at different places in the solid stream) the
 * decode refuses rather than guessing, because picking the wrong one would
 * hand back a plausible slice of some other file. */
static bool xx_imp_same_member(const xx_imp_member *left, const xx_imp_member *right)
{
    size_t length;

    if (left->data_offset != right->data_offset) return false;
    if (left->uncompressed_size != right->uncompressed_size) return false;
    if (left->compressed_size != right->compressed_size) return false;
    if (left->header_size != right->header_size) return false;
    if (left->method != right->method) return false;
    if (left->timestamp != right->timestamp) return false;
    if (!left->name || !right->name) return false;
    length = xx_rt_strlen(left->name);
    if (length != xx_rt_strlen(right->name)) return false;
    return xx_rt_memcmp(left->name, right->name, length) == 0;
}

static bool xx_imp_decode(Abstractformat *self, const xx_imp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    xx_imp_stream *rebuilt = NULL;
    xx_imp_record *records = NULL;
    size_t record_count = 0U;
    size_t target = 0U;
    size_t matches = 0U;
    size_t index;
    size_t written = 0U;
    size_t plain_size;
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    int64_t total;
    int64_t span;
    int64_t stream_size;

    *out = NULL;
    *out_size = 0U;
    if (!self || !self->device || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->uncompressed_size < 0) return false;
    /* The stored decoded size is attacker-controlled, so it is capped before
     * it becomes an allocation. */
    if (member->uncompressed_size > XX_IMP_MAX_DECODED) return false;
    plain_size = (size_t)member->uncompressed_size;

    if (plain_size == 0U) {
        /* An empty member has no slice to take. xx_mem_alloc(0) returns
         * NULL, which the caller cannot tell from a failure, so it still
         * gets one byte. */
        plain = (uint8_t *)xx_mem_alloc((size_t)1);
        if (!plain) return false;
        *out = plain;
        *out_size = 0U;
        return true;
    }

    total = xx_io_total_size(self->device);
    if (total < self->base_address) return false;
    span = total - self->base_address;

    /* The directory is compressed and the generator hands the decode one
     * member with no way back to the member list, so the record facts the
     * member struct cannot carry -- the offset inside the decoded solid
     * stream above all -- are recovered by re-running the walk. */
    rebuilt = (xx_imp_stream *)xx_mem_alloc(sizeof(*rebuilt));
    if (!rebuilt) return false;
    xx_mem_zero(rebuilt, sizeof(*rebuilt));
    if (!xx_imp_walk(self, pd, rebuilt, &records, &record_count)) goto fail;
    if (record_count != rebuilt->count) goto fail;

    for (index = 0U; index < rebuilt->count; ++index) {
        if (xx_imp_same_member(member, &rebuilt->items[index])) {
            target = index;
            ++matches;
        }
    }
    if (matches != 1U) goto fail;
    if (records[target].decoded_size != (int64_t)plain_size) goto fail;
    /* The attribute byte is published as the method, so a member whose two
     * copies disagree has been tampered with between listing and extraction
     * -- and that byte chooses whether an x86 branch converter is undone. */
    if ((uint32_t)records[target].attributes != member->method) goto fail;

    stream_size = span - records[target].stream_base;
    if (stream_size < 6) goto fail;
    if (stream_size > XX_IMP_MAX_STREAM) goto fail;
    packed = (uint8_t *)xx_mem_alloc((size_t)stream_size);
    if (!packed) goto fail;
    if (!xx_imp_read_at(self, self->base_address + records[target].stream_base, packed, (size_t)stream_size)) {
        goto fail;
    }
    if (pd && xx_pd_is_stopped(pd)) goto fail;

    plain = (uint8_t *)xx_mem_alloc(plain_size);
    if (!plain) goto fail;
    /* The codec drives the whole block chain from the stream's signature up
     * to the wanted offset; there is no per-member entry point, and no
     * method switch here, because IMP chooses its method per block. A block
     * whose method this codec does not implement fails inside it. */
    if (!xx_imp_decode_memory(packed, (size_t)stream_size, (uint64_t)records[target].stream_offset, records[target].attributes, plain, plain_size, &written)) {
        goto fail;
    }
    /* Never true with fewer bytes than the record promised: a solid slice
     * that stopped early looks like ordinary file data. */
    if (written != plain_size) goto fail;
    /* The record's CRC-32 at +0x14: zlib CRC-32 (start 0) of the member as
     * it is handed out, i.e. after the x86 branch converter has been undone.
     * Measured: every member of the corpus matches. The stream is solid, so
     * damage anywhere before a member's slice shows up here even when the
     * block chain still decodes. */
    if (xx_crc32_calc(0U, plain, plain_size) != records[target].crc32) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "IMP member CRC-32 mismatch");
        goto fail;
    }

    xx_mem_free(packed);
    xx_mem_free(records);
    xx_imp_stream_free(rebuilt);
    *out = plain;
    *out_size = written;
    return true;

fail:
    xx_mem_free(plain);
    xx_mem_free(packed);
    xx_mem_free(records);
    xx_imp_stream_free(rebuilt);
    return false;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_imp_init(xx_imp *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_IMP,
    "application/x-imp", "imp", xx_imp, archive->format.destroy = xx_imp_vtable_destroy;)

xx_imp *xx_imp_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_imp, archive, xx_imp_init, device, base_address)

void xx_imp_destroy(xx_imp *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_imp_free(xx_imp *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_imp_destroy)

static void xx_imp_vtable_destroy(Abstractformat *self)
{
    xx_imp_destroy((xx_imp *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_imp_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_imp_stream, xx_imp_parse, xx_imp_stream_free)
}

bool xx_imp_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_imp, xx_imp_stream, xx_imp_parse, xx_imp_stream_free)
}

int64_t xx_imp_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_imp_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_imp *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_imp_set_record(xx_archive_record *record, const xx_imp_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->compressed_size,
        (uint64_t)member->uncompressed_size,
        member->method,
        member->timestamp, 0U, member->is_folder, false
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_TIMESTAMP | XX_RECORD_DOS_WORDS);
}

xx_archive_record_state *xx_imp_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_imp_stream, xx_imp_parse, xx_imp_stream_free, xx_imp_set_record)
}

const xx_archive_record *xx_imp_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_imp_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_imp_stream, xx_imp_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_imp_unpack, xx_imp_stream, xx_imp_member, xx_imp_decode, xx_imp_path_safe)
bool xx_imp_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_imp_unpack_ops, pd);
}

void xx_imp_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
