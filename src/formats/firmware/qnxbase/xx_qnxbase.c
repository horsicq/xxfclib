#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * QNX Neutrino boot images (.ifs / .boot / .altboot).
 *
 *   0x00  16 bytes  IPL boot record prefix, constant:
 *                   eb 4c 44 44 44 44 00 00 00 00 00 01 00 00 00 00
 *
 *   struct startup_header, 0x34 bytes, NOT at a fixed offset - QNX 6.1
 *   builds put it at 0x3d0, others at 0x3f8 or 0x400, so it is located the
 *   way the IPL itself does, by scanning 4-byte aligned for the signature
 *   word whose preboot_size points back at its own offset:
 *
 *     0x00  u32 LE   signature, 0x00ff7eeb
 *     0x04  u16 LE   version
 *     0x06  u8       flags1
 *     0x20  u32 LE   startup_size; the compressed chain begins at
 *                    header_offset + startup_size
 *     0x24  u32 LE   stored_size
 *     0x2c  u32 LE   imagefs_size - the plaintext length, and the only
 *                    figure the decoder can be held to
 *     0x30  u32 LE   preboot_size, which equals the header's own offset
 *
 *   the compressed payload is a chain of independent UCL NRV2B streams,
 *   each introduced by a BIG-endian u16 byte length, the chain closed by a
 *   length word of 0. All blocks share one output history.
 *
 *   the decompressed image filesystem:
 *     0x00   7 bytes  "imagefs"
 *     0x07   u8       flags, 0 or 4 in every known build
 *     0x08   u32 LE   image_size, which must equal imagefs_size
 *     0x10   u32 LE   dir_offset, the first directory record
 *
 *   directory record, variable length, chain closed by a record whose size
 *   word is 0:
 *     0x00   u16 LE   record size
 *     0x08   u16 LE   mode; 0x4000 directory and 0xa000 symlink are skipped
 *     0x14   u32 LE   mtime
 *     0x18   u32 LE   file offset within the image
 *     0x1c   u32 LE   file size
 *     0x20   ...      NUL-terminated path, to the end of the record
 *
 * The container is SOLID: a member has no extent of its own in the file, so
 * every member's data_offset and header_offset are offsets into the
 * DECOMPRESSED image filesystem, and compressed_size is the whole block
 * chain that every member shares. Extraction therefore decompresses the
 * whole image and slices it, which is what the reference implementation
 * does too.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/firmware/qnxbase/xx_qnxbase.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/qnxbase/xx_qnxbase.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_QNXBASE_COPY_CHUNK (64 * 1024)

typedef struct xx_qnxbase_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_qnxbase_member;

typedef struct xx_qnxbase_stream_s {
    xx_qnxbase_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_qnxbase_stream;

static void xx_qnxbase_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_qnxbase_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_qnxbase_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_qnxbase_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_qnxbase_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_qnxbase_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_qnxbase_add(xx_qnxbase_stream *stream, const xx_qnxbase_member *member)
{
    xx_qnxbase_member *grown = (xx_qnxbase_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_QNXBASE_BOOT_PREFIX_SIZE 16
#define XX_QNXBASE_STARTUP_HEADER_SIZE ((int64_t)0x34)
#define XX_QNXBASE_STARTUP_SIGNATURE 0x00ff7eebU
#define XX_QNXBASE_HEADER_SCAN_LIMIT ((int64_t)0x10000)
#define XX_QNXBASE_HEADER_SCAN_STEP 4
#define XX_QNXBASE_MAX_IMAGEFS_SIZE ((int64_t)0x8000000)
#define XX_QNXBASE_MAX_COMPRESSED_SIZE ((int64_t)0x8000000)
#define XX_QNXBASE_MAX_BLOCKS 0x100000
#define XX_QNXBASE_MAX_MEMBERS 100000
#define XX_QNXBASE_MIN_IMAGE_SIZE ((int64_t)0x5c)
#define XX_QNXBASE_DIRENT_MIN_SIZE ((int64_t)0x1c)
#define XX_QNXBASE_DIRENT_FILE_SIZE ((int64_t)0x20)
#define XX_QNXBASE_MODE_TYPE_MASK 0xf000U
#define XX_QNXBASE_MODE_DIR 0x4000U
#define XX_QNXBASE_MODE_LNK 0xa000U
#define XX_QNXBASE_MODE_REG 0x8000U
#define XX_QNXBASE_METHOD_NRV2B 0U

typedef struct xx_qnxbase_header_s {
    int64_t header_offset; /* relative to base_address */
    int64_t startup_size;
    int64_t imagefs_size;
    int64_t chain_offset; /* relative to base_address */
    uint16_t version;
} xx_qnxbase_header;

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_qnxbase_find_header(Abstractformat *self, int64_t span, xx_pd_struct *pd, xx_qnxbase_header *header);
static bool xx_qnxbase_measure_chain(Abstractformat *self, int64_t span, xx_pd_struct *pd, int64_t chain_offset, int64_t *chain_size);
static bool xx_qnxbase_load_image(Abstractformat *self, xx_pd_struct *pd, uint8_t **image, int64_t *image_size, int64_t *chain_offset, int64_t *chain_size);
static xx_qnxbase_stream *xx_qnxbase_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_qnxbase_decode(Abstractformat *self, const xx_qnxbase_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The startup header sits inside the first sectors in every known build, so
 * the scan is bounded rather than open. */

/* The reference's own ceilings: 128 MiB each. imagefs_size is range checked
 * because it drives an allocation; startup_size only has to be positive. */

/* 0x5c is the length of the FIXED part of struct image_header. dir_offset
 * legitimately points exactly AT 0x5c - mkifs puts the first record
 * immediately after the fixed header - so this is a bound the directory may
 * sit on, not one it has to clear. */

/* One codec, no stored method number. */

/* Locate struct startup_header.
 *
 * Both conditions are required, and that is what makes an open scan safe: the
 * odds of a random dword pair carrying the signature AND a preboot_size equal
 * to its own offset are 2^-64. Dropping either one turns this into a
 * match-anything scan of the first 64 KiB of every file on disk. */
static bool xx_qnxbase_find_header(Abstractformat *self, int64_t span, xx_pd_struct *pd, xx_qnxbase_header *header)
{
    static const uint8_t prefix[XX_QNXBASE_BOOT_PREFIX_SIZE] = {0xebU, 0x4cU, 0x44U, 0x44U, 0x44U, 0x44U, 0x00U, 0x00U,
                                                                0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U};
    uint8_t *scan;
    int64_t scan_size;
    int64_t last_candidate;
    int64_t offset;
    bool found = false;

    if (span < (int64_t)XX_QNXBASE_BOOT_PREFIX_SIZE + XX_QNXBASE_STARTUP_HEADER_SIZE) {
        return false;
    }

    scan_size = XX_QNXBASE_HEADER_SCAN_LIMIT + XX_QNXBASE_STARTUP_HEADER_SIZE;
    if (scan_size > span) scan_size = span;

    scan = (uint8_t *)xx_mem_alloc((size_t)scan_size);
    if (!scan) return false;
    if (!xx_qnxbase_read_at(self, self->base_address, scan, (size_t)scan_size)) {
        xx_mem_free(scan);
        return false;
    }

    /* The 16 constant bytes the QNX IPL writes at the very start. Cheap, and
     * the reason the scan below never runs on an unrelated file. */
    if (xx_rt_memcmp(scan, prefix, sizeof(prefix)) != 0) {
        xx_mem_free(scan);
        return false;
    }

    last_candidate = scan_size - XX_QNXBASE_STARTUP_HEADER_SIZE;
    for (offset = 0; offset <= last_candidate; offset += XX_QNXBASE_HEADER_SCAN_STEP) {
        const uint8_t *data = scan + offset;
        int64_t startup_size;
        int64_t imagefs_size;
        int64_t chain_offset;

        if (pd && xx_pd_is_stopped(pd)) break;
        if (xx_data_get_u32(data, 4, 0, false) != XX_QNXBASE_STARTUP_SIGNATURE) continue;
        if ((int64_t)xx_data_get_u32(data + 0x30, 4, 0, false) != offset) continue;

        /* Both fields are written as u32 but read as signed by the reference;
         * a negative one is a rejection, not a four-gigabyte value. */
        startup_size = (int64_t)(int32_t)xx_data_get_u32(data + 0x20, 4, 0, false);
        imagefs_size = (int64_t)(int32_t)xx_data_get_u32(data + 0x2c, 4, 0, false);
        if (startup_size <= 0) continue;
        if ((imagefs_size <= 0) || (imagefs_size > XX_QNXBASE_MAX_IMAGEFS_SIZE)) {
            continue;
        }

        chain_offset = offset + startup_size;
        /* The chain must have room for at least its first length word. */
        if (!xx_qnxbase_range_within(span, chain_offset, 2)) continue;

        header->header_offset = offset;
        header->startup_size = startup_size;
        header->imagefs_size = imagefs_size;
        header->chain_offset = chain_offset;
        header->version = xx_data_get_u16(data + 0x04, 2, 0, false);
        found = true;
        break;
    }

    xx_mem_free(scan);
    return found;
}

/* Walk the block chain without decoding it, to learn how many bytes to read.
 * Every block is a BIG-endian u16 length followed by that many bytes; a zero
 * length closes the chain. */
static bool xx_qnxbase_measure_chain(Abstractformat *self, int64_t span, xx_pd_struct *pd, int64_t chain_offset, int64_t *chain_size)
{
    int64_t offset = chain_offset;
    int32_t blocks = 0;

    for (;;) {
        uint8_t length[2];
        int64_t block_size;

        if (pd && xx_pd_is_stopped(pd)) return false;
        if (!xx_qnxbase_range_within(span, offset, 2)) return false;
        if (!xx_qnxbase_read_at(self, self->base_address + offset, length, 2U)) {
            return false;
        }
        block_size = ((int64_t)length[0] << 8) | (int64_t)length[1];
        offset += 2;
        if (block_size == 0) break;
        if (!xx_qnxbase_range_within(span, offset, block_size)) return false;
        offset += block_size;
        if (++blocks > XX_QNXBASE_MAX_BLOCKS) return false;
    }

    /* A chain with no data block at all is not an image, however well the
     * startup header checked out. */
    if (blocks == 0) return false;

    *chain_size = offset - chain_offset;
    if ((*chain_size <= 0) || (*chain_size > XX_QNXBASE_MAX_COMPRESSED_SIZE)) {
        return false;
    }
    return true;
}

/* Locate, read and decompress the whole image filesystem. Shared by parse and
 * decode; neither caches it, so the two always agree. */
static bool xx_qnxbase_load_image(Abstractformat *self, xx_pd_struct *pd, uint8_t **image, int64_t *image_size, int64_t *chain_offset, int64_t *chain_size)
{
    xx_qnxbase_header header;
    uint8_t *packed;
    uint8_t *plain;
    int64_t total;
    int64_t span;
    int64_t size = 0;
    size_t written = 0U;

    *image = NULL;
    *image_size = 0;
    *chain_offset = 0;
    *chain_size = 0;

    if (!self || !self->device || self->base_address < 0) return false;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return false;
    span = total - self->base_address;

    xx_mem_zero(&header, sizeof(header));
    if (!xx_qnxbase_find_header(self, span, pd, &header)) return false;
    if (!xx_qnxbase_measure_chain(self, span, pd, header.chain_offset, &size)) {
        return false;
    }

    packed = (uint8_t *)xx_mem_alloc((size_t)size);
    if (!packed) return false;
    if (!xx_qnxbase_read_at(self, self->base_address + header.chain_offset, packed, (size_t)size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc((size_t)header.imagefs_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    /* imagefs_size is both the allocation and the requirement: the reference
     * insists the decompressed length is exactly imagefs_size, so a chain that
     * stops short is a failed image and not a short one. */
    if (!xx_qnxbase_decode_memory(packed, (size_t)size, plain, (size_t)header.imagefs_size, &written) || written != (size_t)header.imagefs_size) {
        xx_mem_free(plain);
        xx_mem_free(packed);
        return false;
    }
    xx_mem_free(packed);

    *image = plain;
    *image_size = header.imagefs_size;
    *chain_offset = header.chain_offset;
    *chain_size = size;
    return true;
}

static xx_qnxbase_stream *xx_qnxbase_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_qnxbase_stream *stream = NULL;
    xx_qnxbase_member member;
    uint8_t *image = NULL;
    int64_t image_size = 0;
    int64_t chain_offset = 0;
    int64_t chain_size = 0;
    int64_t dir_offset;
    int64_t offset;
    int64_t remaining;
    bool terminated = false;
    char *name = NULL;

    if (!self) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_qnxbase_load_image(self, pd, &image, &image_size, &chain_offset, &chain_size)) {
        return NULL;
    }
    if (image_size <= XX_QNXBASE_MIN_IMAGE_SIZE) goto fail;

    /* The image header is the second magic, and the one that proves the
     * decompression produced an image filesystem rather than plausible noise.
     * All three parts matter: without the image_size agreement a chain that
     * happens to decode to imagefs_size bytes of anything would be accepted. */
    if (xx_rt_memcmp(image, "imagefs", 7U) != 0) goto fail;
    if ((image[7] != 0U) && (image[7] != 4U)) goto fail;
    if ((int64_t)xx_data_get_u32(image + 8, 4, 0, false) != image_size) goto fail;

    dir_offset = (int64_t)(int32_t)xx_data_get_u32(image + 0x10, 4, 0, false);
    /* ">=" on the lower bound rejected every real image: mkifs puts the first
     * record exactly at 0x5c. */
    if ((dir_offset < XX_QNXBASE_MIN_IMAGE_SIZE) || (dir_offset >= image_size)) {
        goto fail;
    }

    stream = (xx_qnxbase_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) goto fail;
    xx_mem_zero(stream, sizeof(*stream));

    offset = dir_offset;
    remaining = image_size - dir_offset;

    while (remaining > (XX_QNXBASE_DIRENT_MIN_SIZE - 1)) {
        int64_t record_size;
        int64_t file_offset;
        int64_t file_size;
        int64_t name_offset;
        int64_t name_limit;
        int64_t name_end;
        int64_t index;
        uint32_t mode;
        uint32_t type;
        uint32_t mtime;

        if (pd && xx_pd_is_stopped(pd)) goto fail;

        record_size = (int64_t)xx_data_get_u16(image + offset, 2, 0, false);
        if (record_size == 0) {
            terminated = true;
            break;
        }
        if ((record_size > remaining) || (record_size < XX_QNXBASE_DIRENT_MIN_SIZE)) {
            goto fail;
        }

        mode = (uint32_t)xx_data_get_u16(image + offset + 8, 2, 0, false);
        type = mode & XX_QNXBASE_MODE_TYPE_MASK;
        if ((type == XX_QNXBASE_MODE_DIR) || (type == XX_QNXBASE_MODE_LNK)) {
            /* Directories and symlinks carry no offset/size pair; the
             * reference skips them entirely rather than publishing them. */
            offset += record_size;
            remaining -= record_size;
            continue;
        }
        /* Anything that is neither a directory, a symlink nor a plain file
         * still has to be long enough to carry the offset/size pair. */
        if ((type != XX_QNXBASE_MODE_REG) && ((record_size - XX_QNXBASE_DIRENT_MIN_SIZE) < 4)) {
            goto fail;
        }
        if (record_size < XX_QNXBASE_DIRENT_FILE_SIZE) goto fail;

        mtime = xx_data_get_u32(image + offset + 0x14, 4, 0, false);
        file_offset = (int64_t)xx_data_get_u32(image + offset + 0x18, 4, 0, false);
        file_size = (int64_t)xx_data_get_u32(image + offset + 0x1c, 4, 0, false);
        /* Bounded by the IMAGE: a member has no extent in the file at all. */
        if (!xx_qnxbase_range_within(image_size, file_offset, file_size)) {
            goto fail;
        }

        name_offset = offset + XX_QNXBASE_DIRENT_FILE_SIZE;
        name_limit = record_size - XX_QNXBASE_DIRENT_FILE_SIZE;
        name_end = name_offset;
        while ((name_limit > 0) && (image[name_end] != 0U)) {
            ++name_end;
            --name_limit;
        }
        if (name_end == name_offset) goto fail;
        for (index = name_offset; index < name_end; ++index) {
            /* Image filesystem paths are plain POSIX names written by mkifs;
             * nothing outside printable ASCII has ever appeared in one, and a
             * control byte here means the directory walk has desynchronised. */
            if ((image[index] < 0x20U) || (image[index] > 0x7eU)) goto fail;
        }

        if (stream->count >= (size_t)XX_QNXBASE_MAX_MEMBERS) goto fail;

        name = (char *)xx_mem_alloc((size_t)(name_end - name_offset) + 1U);
        if (!name) goto fail;
        xx_rt_memcpy(name, image + name_offset, (size_t)(name_end - name_offset));
        name[name_end - name_offset] = '\0';

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        /* header_offset and data_offset are IMAGE offsets, not file offsets:
         * the archive is solid and the member simply does not exist in the
         * file as a contiguous run of bytes. */
        member.header_offset = offset;
        member.header_size = record_size;
        member.data_offset = file_offset;
        /* Every member reads the same block chain, exactly as the reference
         * reports it. */
        member.compressed_size = chain_size;
        member.uncompressed_size = file_size;
        member.method = XX_QNXBASE_METHOD_NRV2B;
        member.timestamp = (uint64_t)mtime;
        member.is_folder = false;

        if (!xx_qnxbase_add(stream, &member)) goto fail;
        name = NULL;

        /* The reference decrements its counter in three pieces that add up to
         * exactly record_size; written as one step it is the same walk. */
        offset += record_size;
        remaining -= record_size;
    }

    /* Success only on the zero-length record that closes the directory:
     * running off the end of the image is a failure, not a truncated listing.
     * Dropping this turns a corrupt image into a short but plausible one. */
    if (!terminated) goto fail;
    if (stream->count == 0U) goto fail;

    stream->archive_size = chain_offset + chain_size;
    xx_mem_free(image);
    return stream;

fail:
    if (name) xx_str_free(name);
    if (image) xx_mem_free(image);
    xx_qnxbase_stream_free(stream);
    return NULL;
}

/* Slice one member out of the decompressed image filesystem.
 *
 * The image has to be rebuilt from scratch for every member: the archive is
 * solid, the member has no compressed extent of its own, and nothing may be
 * cached on the format object because decode must stay free of side effects.
 * That is O(image) per member, and deliberately so - the alternative is a
 * mutable cache whose staleness the caller cannot see. */
static bool xx_qnxbase_decode(Abstractformat *self, const xx_qnxbase_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *image = NULL;
    uint8_t *output;
    int64_t image_size = 0;
    int64_t chain_offset = 0;
    int64_t chain_size = 0;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* The container carries exactly one codec and no method number; refusing
     * anything else keeps an invented method from being served as stored. */
    if (member->method != XX_QNXBASE_METHOD_NRV2B) return false;
    if (member->uncompressed_size < 0) return false;
    if (member->uncompressed_size > XX_QNXBASE_MAX_IMAGEFS_SIZE) return false;

    if (!xx_qnxbase_load_image(self, pd, &image, &image_size, &chain_offset, &chain_size)) {
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(image);
        return false;
    }

    /* data_offset is an offset into the IMAGE, not into the file, so it is
     * bounded by the image and never by the device span. */
    if (!xx_qnxbase_range_within(image_size, member->data_offset, member->uncompressed_size)) {
        xx_mem_free(image);
        return false;
    }

    /* A zero-length member is legal in an image filesystem, but the decode
     * contract has no way to return a zero-byte success that a caller can
     * tell from a failure, so allocate one byte and report zero length. */
    output = (uint8_t *)xx_mem_alloc((size_t)(member->uncompressed_size > 0 ? member->uncompressed_size : 1));
    if (!output) {
        xx_mem_free(image);
        return false;
    }
    if (member->uncompressed_size > 0) {
        xx_rt_memcpy(output, image + member->data_offset, (size_t)member->uncompressed_size);
    }
    xx_mem_free(image);

    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_qnxbase_init(xx_qnxbase *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_QNXBASE,
    "application/x-qnx-ifs", "ifs", xx_qnxbase, archive->format.destroy = xx_qnxbase_vtable_destroy;)

xx_qnxbase *xx_qnxbase_create(xx_io_device *device, int64_t base_address)
{
    xx_qnxbase *archive = (xx_qnxbase *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_qnxbase_init(archive, device, base_address);
    return archive;
}

void xx_qnxbase_destroy(xx_qnxbase *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_qnxbase_free(xx_qnxbase *archive)
{
    if (!archive) return;
    xx_qnxbase_destroy(archive);
    xx_mem_free(archive);
}

static void xx_qnxbase_vtable_destroy(Abstractformat *self)
{
    xx_qnxbase_destroy((xx_qnxbase *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_qnxbase_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_qnxbase_stream, xx_qnxbase_parse, xx_qnxbase_stream_free)
}

bool xx_qnxbase_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_qnxbase, xx_qnxbase_stream, xx_qnxbase_parse, xx_qnxbase_stream_free)
}

int64_t xx_qnxbase_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_qnxbase_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_qnxbase *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_qnxbase_set_record(xx_archive_record *record, const xx_qnxbase_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->compressed_size,
        (uint64_t)member->uncompressed_size,
        member->method,
        member->timestamp, 0U, member->is_folder, false
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_TIMESTAMP);
}

xx_archive_record_state *xx_qnxbase_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_qnxbase_stream, xx_qnxbase_parse, xx_qnxbase_stream_free, xx_qnxbase_set_record)
}

const xx_archive_record *xx_qnxbase_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_qnxbase_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_qnxbase_stream, xx_qnxbase_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_qnxbase_unpack_current_archive_record_b14, xx_qnxbase_stream, xx_qnxbase_member, xx_qnxbase_decode, xx_qnxbase_path_safe)
bool xx_qnxbase_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_qnxbase_unpack_current_archive_record_b14_ops, pd);
}

void xx_qnxbase_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
