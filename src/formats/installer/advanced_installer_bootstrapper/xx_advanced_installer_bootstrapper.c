/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Advanced Installer (Caphyon) EXE bootstrapper.  The trailer layout is in
 * xx_advanced_installer_bootstrapper.h.
 *
 * Written from the container layout as observed in a complete bootstrapper
 * and as described by XArchive's installers/xadvancedinstaller.cpp (MIT,
 * same author): the footer fields, the 24-byte file records, the
 * "first 0x200 bytes XOR 0xFF" rule for xor_flag 2 and the Authenticode
 * placement of the trailer come from there.  No code was taken from it; in
 * particular XArchive only accepts .msi/.cab/.ini tables and hands the MSI
 * on to its MSI reader, while this reader lists every stored file of any
 * type, which real bootstrappers need (language DLLs, decoder.dll,
 * FILES.7z, an MSI packed in a 7z, ...).
 *
 * What is checked, so that a trailer string alone never detects:
 *   - "MZ" and a PE signature in front (the PE32 or PE32+ optional header
 *     tells where the security directory is; nothing else of the image is
 *     read);
 *   - the marker at the logical end of the file: EOF, or the start of a
 *     well-formed certificate table that ends at EOF, each allowing up to
 *     fifteen zero bytes of alignment after the marker (the footer's own
 *     trailing u16 plus 8-byte alignment: eight on Hex Workshop 6.7);
 *   - 0..4096 external names, version 100, 1..4096 files, metadata_end equal to the
 *     footer's own offset, 32 hex digits, data_offset <= info_offset <
 *     footer, data_offset behind the PE headers;
 *   - every record: xor_flag 0 or 2, a name of 1..2048 UTF-16 units without
 *     NUL, data inside [data_offset, info_offset); the table ends exactly at
 *     the footer (mode 0) or at exactly `mode` external name blocks;
 *   - no two non-empty data regions overlap, so the output can never be
 *     larger than the input, whatever the table says.
 *
 * Member names use '\' as separator and are turned into '/' paths.  A name
 * that could escape the destination or alias a device is listed but not
 * extracted; duplicate names (compared ASCII case-insensitively) get a
 * "_<record number>" suffix, and without the overwrite option an existing
 * file is never replaced.
 *
 * Companion files (an "EXE with the MSI outside" build: mode > 0).  The
 * bootstrapper then carries only its .ini; the packages it launches are
 * named in the external name block and lie beside it.  XArchive opens the
 * first one (mode 1, a bare *.msi name, found beside the input) and lists
 * the MSI's files; here each package stays one member, for the MSI reader
 * to open in a second step:
 *   - only for an input file read from offset 0 (xx_io_source_path), from
 *     the input's own folder, resolved to an absolute path once when the
 *     members are listed (xx_advanced_installer_bootstrapper_folder.h);
 *   - only external names that are one bare base name ending in .msi or
 *     .msp, that pass the member-name rules above, are at most 255 bytes,
 *     and are not the input's own name; a name with a folder part
 *     (AutoForm's "MSI_Packages\...") is not opened, so no directory link
 *     can lead the open out of the input's folder;
 *   - for every such .msi found beside the input (also one whose name a
 *     table member already has) the cabinets Advanced Installer writes
 *     beside it, "<msi name without .msi><n>.cab" for n = 1, 2, ... up to
 *     the first one that is missing (at most AIB_MAX_COMPANION_CABS), so
 *     that the extracted package finds them in the second step as it does
 *     beside the bootstrapper; a cabinet whose name a member already has is
 *     not listed again, and the search goes on past it;
 *   - each file through xx_io_file_open_regular_ro() (one no-follow open of
 *     a regular file), its size taken there and checked again when it is
 *     extracted; a file that cannot be opened is simply not listed;
 *   - the search honours a stop of pd like the table read: it ends the
 *     parse.
 * At most AIB_MAX_COMPANIONS companions are listed, after the table's own
 * members; a companion never takes a name a member already has.
 */

/* realpath() for the companion folder (xx_advanced_installer_bootstrapper_
 * folder.h); feature-test macros must precede every system header. */
#if !defined(_WIN32)
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif
#endif

#include "../../xx_archive_reader_common.h"
#include "../../xx_extract_names.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/installer/advanced_installer_bootstrapper/xx_advanced_installer_bootstrapper.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"
#include "../../../io/xx_io_policy.h"
#include "xx_advanced_installer_bootstrapper_folder.h"

/* Registration placeholder: xxfc_defs.h is shared and not edited from here,
 * so the alias macro that sits next to the enumerator is tested instead. */
#ifdef ADVANCED_INSTALLER_BOOTSTRAPPER
#define XX_ADVANCED_INSTALLER_BOOTSTRAPPER_FILE_TYPE XX_FILE_TYPE_ADVANCED_INSTALLER_BOOTSTRAPPER
#else
#define XX_ADVANCED_INSTALLER_BOOTSTRAPPER_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define AIB_MARKER XX_ADVANCED_INSTALLER_BOOTSTRAPPER_MARKER
#define AIB_MARKER_SIZE XX_ADVANCED_INSTALLER_BOOTSTRAPPER_MARKER_SIZE
#define AIB_FOOTER_SIZE XX_ADVANCED_INSTALLER_BOOTSTRAPPER_FOOTER_SIZE
#define AIB_TRAILER_SIZE (AIB_FOOTER_SIZE + AIB_MARKER_SIZE)
#define AIB_PAD_MAX 15U /* the footer's trailing u16 and 8-byte alignment before the signature: 8 zero bytes on Hex Workshop 6.7 */
#define AIB_TAIL_READ (AIB_TRAILER_SIZE + AIB_PAD_MAX)
#define AIB_CUT_CERT_SCAN ((int64_t)256 * 1024)
#define AIB_VERSION XX_ADVANCED_INSTALLER_BOOTSTRAPPER_VERSION
#define AIB_RECORD_SIZE XX_ADVANCED_INSTALLER_BOOTSTRAPPER_RECORD_SIZE
#define AIB_MAX_FILES XX_ADVANCED_INSTALLER_BOOTSTRAPPER_MAX_FILES
#define AIB_MAX_NAME XX_ADVANCED_INSTALLER_BOOTSTRAPPER_MAX_NAME
#define AIB_XOR_SIZE XX_ADVANCED_INSTALLER_BOOTSTRAPPER_XOR_SIZE
#define AIB_HEX_OFFSET 28U
#define AIB_HEX_SIZE 32U
#define AIB_CERT_MAX_ENTRIES 64U
#define AIB_RENAME_PASSES 4U
#define AIB_PE_MAGIC32 0x10BU
#define AIB_PE_MAGIC64 0x20BU
#define AIB_MAX_COMPANIONS 4096U
#define AIB_MAX_COMPANION_CABS 255U
#define AIB_MAX_COMPANION_NAME 255U
#define AIB_MAX_SOURCE_PATH 4094U

typedef struct aib_member_s {
    char *name;            /* UTF-8, '/'-separated, after renaming */
    char *companion;       /* absolute path of a file beside the input, or NULL for a stored member */
    int64_t header_offset; /* absolute */
    int64_t header_size;
    int64_t data_offset; /* absolute */
    int64_t size;
    uint32_t type;
    uint32_t index;
    uint32_t xor_flag;
    size_t slot; /* position in the table */
    bool extractable;
    bool cabinets_probed; /* a .msi name whose "<stem><n>.cab" were looked for */
} aib_member;

typedef struct aib_stream_s {
    aib_member *items;
    size_t count;
    size_t current;
    int64_t archive_end;   /* absolute */
    int64_t footer_offset; /* absolute */
    uint32_t mode;
    uint32_t info_offset;
    uint32_t data_offset;
    bool is_signed;
    bool is_pe64;
    char guid[AIB_HEX_SIZE + 1U];
    char *external_name;
    char **externals; /* every external name (UTF-8, '/'-separated), NULL where unsafe */
    uint32_t external_count;
    size_t capacity; /* of items */
} aib_stream;

typedef struct aib_pe_s {
    int64_t headers_end; /* relative to the executable start */
    bool pe64;
    bool has_cert;
    int64_t cert_offset; /* relative */
} aib_pe;

static void aib_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool aib_read_at(xx_io_device *device, int64_t offset, void *data, size_t size)
{
    uint8_t *out = (uint8_t *)data;
    size_t done = 0U;
    if (!device || offset < 0 || (!data && size != 0U) || xx_io_seek64(device, offset, SEEK_SET) != 0) {
        return false;
    }
    while (done < size) {
        ssize_t got = xx_io_read(device, out + done, size - done);
        if (got <= 0 || (size_t)got > size - done) return false;
        done += (size_t)got;
    }
    return true;
}

static bool aib_is_hex(uint8_t c)
{
    return (c >= (uint8_t)'0' && c <= (uint8_t)'9') || (c >= (uint8_t)'A' && c <= (uint8_t)'F') || (c >= (uint8_t)'a' && c <= (uint8_t)'f');
}

#include "xx_sort_advanced_installer_bootstrapper_advanced_installer_bootstrapper_01.inc"

/* Everything the stream owns; the stream itself stays. */
static void aib_stream_release(aib_stream *stream)
{
    size_t index;
    if (stream->items) {
        for (index = 0U; index < stream->count; ++index) {
            if (stream->items[index].name) {
                xx_str_free(stream->items[index].name);
            }
            if (stream->items[index].companion) {
                xx_str_free(stream->items[index].companion);
            }
        }
        xx_mem_free(stream->items);
    }
    if (stream->externals) {
        for (index = 0U; index < stream->external_count; ++index) {
            if (stream->externals[index]) xx_str_free(stream->externals[index]);
        }
        xx_mem_free(stream->externals);
    }
    if (stream->external_name) xx_str_free(stream->external_name);
}

static void aib_stream_free(void *pointer)
{
    aib_stream *stream = (aib_stream *)pointer;
    if (!stream) return;
    aib_stream_release(stream);
    xx_mem_free(stream);
}

/* ------------------------------------------------------------------ PE -- */

/* The WIN_CERTIFICATE chain that must fill [offset, avail) exactly. */
static bool aib_cert_table_ok(xx_io_device *device, int64_t base, int64_t offset, int64_t size, int64_t avail)
{
    int64_t position = offset;
    int64_t remaining = size;
    unsigned entries = 0U;
    if (size < 8 || offset < 0 || (offset & 7) != 0 || offset > avail || size != avail - offset) {
        return false;
    }
    while (remaining > 0) {
        uint8_t header[8];
        uint32_t length;
        uint16_t revision;
        uint16_t type;
        int64_t aligned;
        if (remaining < 8 || ++entries > AIB_CERT_MAX_ENTRIES || !aib_read_at(device, base + position, header, sizeof(header))) {
            return false;
        }
        length = xx_data_get_u32(header, 4, 0, false);
        revision = xx_data_get_u16(header + 4, 2, 0, false);
        type = xx_data_get_u16(header + 6, 2, 0, false);
        if (length < 8U || (int64_t)length > remaining || (revision != 0x0100U && revision != 0x0200U) || type < 1U || type > 4U) {
            return false;
        }
        aligned = ((int64_t)length + 7) & ~(int64_t)7;
        /* The last entry may stop short of its alignment padding. */
        if (aligned > remaining) aligned = remaining;
        position += aligned;
        remaining -= aligned;
    }
    return true;
}

static bool aib_parse_pe(xx_io_device *device, int64_t base, int64_t avail, aib_pe *pe)
{
    uint8_t dos[64];
    uint8_t nt[26];
    uint8_t dirs[44];
    uint32_t e_lfanew;
    uint16_t optional_size;
    uint16_t magic;
    uint32_t directory_offset;
    xx_mem_zero(pe, sizeof(*pe));
    if (avail < (int64_t)(sizeof(dos) + AIB_TRAILER_SIZE) || !aib_read_at(device, base, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') {
        return false;
    }
    e_lfanew = xx_data_get_u32(dos + 0x3C, 4, 0, false);
    if (e_lfanew < 4U || (int64_t)e_lfanew > avail - (int64_t)sizeof(nt) || !aib_read_at(device, base + e_lfanew, nt, sizeof(nt)) || nt[0] != 'P' || nt[1] != 'E' ||
        nt[2] != 0U || nt[3] != 0U) {
        return false;
    }
    optional_size = xx_data_get_u16(nt + 20, 2, 0, false);
    magic = xx_data_get_u16(nt + 24, 2, 0, false);
    if (magic == AIB_PE_MAGIC32) {
        directory_offset = 96U;
    } else if (magic == AIB_PE_MAGIC64) {
        directory_offset = 112U;
        pe->pe64 = true;
    } else {
        return false;
    }
    pe->headers_end = (int64_t)e_lfanew + 24 + optional_size;
    /* NumberOfRvaAndSizes sits right before the directories; entry 4 is the
     * security directory, whose "RVA" is a file offset. */
    if (optional_size >= directory_offset + 5U * 8U && (int64_t)e_lfanew + 24 + directory_offset + 40 <= avail &&
        aib_read_at(device, base + e_lfanew + 24 + directory_offset - 4U, dirs, sizeof(dirs)) && xx_data_get_u32(dirs, 4, 0, false) >= 5U) {
        uint32_t cert_offset = xx_data_get_u32(dirs + 4 + 32, 4, 0, false);
        uint32_t cert_size = xx_data_get_u32(dirs + 4 + 36, 4, 0, false);
        if (cert_size != 0U && (int64_t)cert_offset >= pe->headers_end && aib_cert_table_ok(device, base, cert_offset, cert_size, avail)) {
            pe->has_cert = true;
            pe->cert_offset = cert_offset;
        }
    }
    return true;
}

/* The marker immediately before `end` (relative), allowing up to AIB_PAD_MAX
 * zero bytes behind it.  Returns the marker's relative offset, or -1. */
static int64_t aib_find_marker(xx_io_device *device, int64_t base, int64_t end)
{
    uint8_t tail[AIB_TAIL_READ];
    size_t have;
    unsigned pad;
    if (end < (int64_t)AIB_TRAILER_SIZE) return -1;
    have = end < (int64_t)AIB_TAIL_READ ? (size_t)end : AIB_TAIL_READ;
    if (!aib_read_at(device, base + end - (int64_t)have, tail, have)) {
        return -1;
    }
    for (pad = 0U; pad <= AIB_PAD_MAX; ++pad) {
        size_t at;
        size_t index;
        bool zero = true;
        if (have < AIB_TRAILER_SIZE + pad) break;
        at = have - pad - AIB_MARKER_SIZE;
        for (index = at + AIB_MARKER_SIZE; index < have; ++index) {
            if (tail[index] != 0U) zero = false;
        }
        if (zero && xx_rt_memcmp(tail + at, AIB_MARKER, AIB_MARKER_SIZE) == 0) {
            return end - (int64_t)pad - (int64_t)AIB_MARKER_SIZE;
        }
    }
    return -1;
}

/* ---------------------------------------------------------------- names -- */

/* UTF-16LE units to UTF-8 with '\' turned into '/'.  An unpaired surrogate
 * becomes U+FFFD and marks the name unsafe. */
static char *aib_name_to_utf8(const uint8_t *units, size_t count, bool *unsafe)
{
    char *out = xx_str_create_len(count * 3U);
    size_t index = 0U;
    size_t length = 0U;
    if (!out) return NULL;
    while (index < count) {
        uint32_t code = xx_data_get_u16(units + index * 2U, 2, 0, false);
        ++index;
        if (code >= 0xD800U && code <= 0xDBFFU && index < count) {
            uint32_t low = xx_data_get_u16(units + index * 2U, 2, 0, false);
            if (low >= 0xDC00U && low <= 0xDFFFU) {
                code = 0x10000U + ((code - 0xD800U) << 10) + (low - 0xDC00U);
                ++index;
            }
        }
        if (code >= 0xD800U && code <= 0xDFFFU) {
            code = 0xFFFDU;
            *unsafe = true;
        }
        if (code == 0x5CU) code = 0x2FU;
        if (code < 0x80U) {
            out[length++] = (char)code;
        } else if (code < 0x800U) {
            out[length++] = (char)(0xC0U | (code >> 6));
            out[length++] = (char)(0x80U | (code & 0x3FU));
        } else if (code < 0x10000U) {
            out[length++] = (char)(0xE0U | (code >> 12));
            out[length++] = (char)(0x80U | ((code >> 6) & 0x3FU));
            out[length++] = (char)(0x80U | (code & 0x3FU));
        } else {
            /* Four bytes from two units: still within count * 3. */
            out[length++] = (char)(0xF0U | (code >> 18));
            out[length++] = (char)(0x80U | ((code >> 12) & 0x3FU));
            out[length++] = (char)(0x80U | ((code >> 6) & 0x3FU));
            out[length++] = (char)(0x80U | (code & 0x3FU));
        }
    }
    out[length] = '\0';
    return out;
}

static bool aib_is_word(const uint8_t *text, size_t length, const char *word)
{
    size_t index;
    for (index = 0U; index < length; ++index) {
        if (word[index] == '\0' || aib_fold(text[index]) != (uint8_t)word[index]) {
            return false;
        }
    }
    return word[length] == '\0';
}

/* A component Windows resolves to a device, with or without extension. */
static bool aib_is_device(const uint8_t *component, size_t length)
{
    static const char *const devices[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", "CLOCK$"};
    size_t stem = 0U;
    size_t index;
    while (stem < length && component[stem] != (uint8_t)'.') ++stem;
    while (stem > 0U && component[stem - 1U] == (uint8_t)' ') --stem;
    for (index = 0U; index < sizeof(devices) / sizeof(devices[0]); ++index) {
        if (aib_is_word(component, stem, devices[index])) return true;
    }
    if (stem >= 4U && (aib_is_word(component, 3U, "COM") || aib_is_word(component, 3U, "LPT"))) {
        if (stem == 4U && component[3] >= (uint8_t)'0' && component[3] <= (uint8_t)'9') {
            return true;
        }
        /* Superscript one, two and three (U+00B9, U+00B2, U+00B3). */
        if (stem == 5U && component[3] == 0xC2U && (component[4] == 0xB9U || component[4] == 0xB2U || component[4] == 0xB3U)) {
            return true;
        }
    }
    return false;
}

/* Refused: empty, absolute, empty / "." / ".." components, a component
 * ending in '.' or ' ', control characters, the characters Windows reserves
 * (':' covers drive letters and streams) and device names. */
static bool aib_name_safe(const char *name)
{
    const uint8_t *raw = (const uint8_t *)name;
    size_t start = 0U;
    if (!raw || raw[0] == 0U || raw[0] == (uint8_t)'/') return false;
    for (;;) {
        size_t end = start;
        size_t index;
        while (raw[end] != 0U && raw[end] != (uint8_t)'/') ++end;
        if (end == start) return false;
        if (raw[end - 1U] == (uint8_t)'.' || raw[end - 1U] == (uint8_t)' ') {
            return false;
        }
        for (index = start; index < end; ++index) {
            uint8_t c = raw[index];
            if (c == 0x7FU ||
                (!xx_extract_maps_names() && (c < 0x20U || c == (uint8_t)':' || c == (uint8_t)'<' || c == (uint8_t)'>' || c == (uint8_t)'"' || c == (uint8_t)'|' ||
                                                   c == (uint8_t)'?' || c == (uint8_t)'*'))) {
                return false;
            }
        }
        if (aib_is_device(raw + start, end - start)) return false;
        if (raw[end] == 0U) return true;
        start = end + 1U;
    }
}

#include "xx_sort_advanced_installer_bootstrapper_advanced_installer_bootstrapper_02.inc"

static size_t aib_put_decimal(char *out, uint64_t value)
{
    char digits[24];
    size_t count = 0U;
    size_t index;
    do {
        digits[count++] = (char)('0' + (int)(value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    for (index = 0U; index < count; ++index) out[index] = digits[count - 1U - index];
    return count;
}

/* "<stem>_<number>[_<pass>]<extension>" in the last path component. */
static char *aib_renamed(const char *name, size_t number, unsigned pass)
{
    size_t length = xx_str_len(name);
    size_t component = 0U;
    size_t insert = length;
    size_t index;
    size_t at;
    char suffix[56];
    size_t suffix_length = 0U;
    char *out;
    for (index = 0U; index < length; ++index) {
        if (name[index] == '/') component = index + 1U;
    }
    for (index = length; index > component + 1U; --index) {
        if (name[index - 1U] == '.') {
            insert = index - 1U;
            break;
        }
    }
    suffix[suffix_length++] = '_';
    suffix_length += aib_put_decimal(suffix + suffix_length, number);
    if (pass > 1U) {
        suffix[suffix_length++] = '_';
        suffix_length += aib_put_decimal(suffix + suffix_length, pass);
    }
    out = xx_str_create_len(length + suffix_length);
    if (!out) return NULL;
    at = 0U;
    xx_rt_memcpy(out, name, insert);
    at += insert;
    xx_rt_memcpy(out + at, suffix, suffix_length);
    at += suffix_length;
    xx_rt_memcpy(out + at, name + insert, length - insert);
    out[length + suffix_length] = '\0';
    return out;
}

/* Give each member a name no other member shares (ASCII case folded).  The
 * earliest record keeps its name; a later one is renamed with its record
 * number; whatever still collides after the last pass is not extracted. */
static bool aib_make_unique(aib_stream *stream)
{
    size_t *order;
    unsigned pass;
    size_t index;
    if (stream->count < 2U) return true;
    order = (size_t *)xx_mem_alloc(stream->count * sizeof(*order));
    if (!order) return false;
    for (pass = 1U; pass <= AIB_RENAME_PASSES + 1U; ++pass) {
        bool changed = false;
        size_t anchor;
        aib_sort(order, stream->count, stream->items, aib_compare_by_name);
        /* `anchor` is the earliest record of a run of equal names; it keeps
         * its name and every later record of the run is renamed. */
        anchor = order[0];
        for (index = 1U; index < stream->count; ++index) {
            aib_member *later = &stream->items[order[index]];
            char *renamed;
            if (aib_name_compare(stream->items[anchor].name, later->name) != 0) {
                anchor = order[index];
                continue;
            }
            if (pass > AIB_RENAME_PASSES) {
                later->extractable = false;
                continue;
            }
            renamed = aib_renamed(later->name, later->slot + 1U, pass);
            if (!renamed) {
                xx_mem_free(order);
                return false;
            }
            xx_str_free(later->name);
            later->name = renamed;
            changed = true;
        }
        if (!changed) break;
    }
    xx_mem_free(order);
    return true;
}

/* --------------------------------------------------------------- parse -- */

typedef struct aib_footer_s {
    uint32_t mode;
    uint32_t external;
    uint32_t count;
    uint32_t info;
    uint32_t data;
    int64_t table_end; /* relative */
    char guid[AIB_HEX_SIZE + 1U];
} aib_footer;

static bool aib_check_footer(const uint8_t *raw, int64_t footer, const aib_pe *pe, aib_footer *out)
{
    unsigned index;
    uint32_t metadata_end;
    if (footer < 0 || footer > (int64_t)UINT32_MAX) return false;
    out->mode = xx_data_get_u32(raw + 0, 4, 0, false);
    out->external = xx_data_get_u32(raw + 4, 4, 0, false);
    out->count = xx_data_get_u32(raw + 8, 4, 0, false);
    metadata_end = xx_data_get_u32(raw + 16, 4, 0, false);
    out->info = xx_data_get_u32(raw + 20, 4, 0, false);
    out->data = xx_data_get_u32(raw + 24, 4, 0, false);
    if (out->mode > AIB_MAX_FILES || xx_data_get_u32(raw + 12, 4, 0, false) != AIB_VERSION || out->count == 0U || out->count > AIB_MAX_FILES || (int64_t)metadata_end != footer ||
        (int64_t)out->info >= footer || out->data > out->info || (int64_t)out->data < pe->headers_end) {
        return false;
    }
    for (index = 0U; index < AIB_HEX_SIZE; ++index) {
        uint8_t c = raw[AIB_HEX_OFFSET + index];
        if (!aib_is_hex(c)) return false;
        out->guid[index] = (char)c;
    }
    out->guid[AIB_HEX_SIZE] = '\0';
    if (out->mode == 0U) {
        if ((int64_t)out->external != footer) return false;
        out->table_end = footer;
    } else {
        if (out->external < out->info || (int64_t)out->external + (int64_t)out->mode * 10 > footer) {
            return false;
        }
        out->table_end = out->external;
    }
    return out->table_end - (int64_t)out->info >= (int64_t)out->count * (int64_t)AIB_RECORD_SIZE;
}

/* `mode` is the external file count, not a 0/1 enum.  Each entry is
 * {u32 type, u32 n, UTF-16LE name[n]}; the primary has type 0 and the
 * additional MSI/MSP entries observed on AutoForm have type 4.  Keep the
 * primary name for the existing getter and every name for the companion
 * members (a name with an unpaired surrogate is kept as NULL); nothing is
 * opened here. */
static bool aib_read_external(xx_io_device *device, int64_t base, const aib_footer *footer, int64_t footer_offset, aib_stream *stream)
{
    uint8_t header[8];
    uint8_t *units = (uint8_t *)xx_mem_alloc((size_t)AIB_MAX_NAME * 2U);
    uint32_t entry;
    int64_t position = footer->external;
    bool result = false;
    if (!units) return false;
    stream->externals = (char **)xx_mem_calloc(footer->mode, sizeof(*stream->externals));
    if (!stream->externals) {
        xx_mem_free(units);
        return false;
    }
    stream->external_count = footer->mode;
    for (entry = 0U; entry < footer->mode; ++entry) {
        uint32_t count;
        size_t index;
        bool unsafe = false;
        if (position > footer_offset - 8 || !aib_read_at(device, base + position, header, sizeof(header)) ||
            xx_data_get_u32(header, 4, 0, false) != (entry == 0U ? 0U : 4U)) {
            goto done;
        }
        count = xx_data_get_u32(header + 4, 4, 0, false);
        if (count == 0U || count > AIB_MAX_NAME || position + 8 + (int64_t)count * 2 > footer_offset ||
            !aib_read_at(device, base + position + 8, units, (size_t)count * 2U)) {
            goto done;
        }
        for (index = 0U; index < count; ++index) {
            if (xx_data_get_u16(units + index * 2U, 2, 0, false) == 0U) goto done;
        }
        if (entry == 0U) {
            stream->external_name = aib_name_to_utf8(units, count, &unsafe);
            if (!stream->external_name) goto done;
            unsafe = false;
        }
        stream->externals[entry] = aib_name_to_utf8(units, count, &unsafe);
        if (!stream->externals[entry]) goto done;
        if (unsafe) {
            xx_str_free(stream->externals[entry]);
            stream->externals[entry] = NULL;
        }
        position += 8 + (int64_t)count * 2;
    }
    result = position == footer_offset;
done:
    xx_mem_free(units);
    return result;
}

static bool aib_read_table(xx_io_device *device, int64_t base, const aib_footer *footer, aib_stream *stream, xx_pd_struct *pd)
{
    uint8_t record[AIB_RECORD_SIZE];
    uint8_t *units;
    int64_t position = footer->info;
    size_t *order;
    size_t index;
    int64_t previous_end;
    stream->items = (aib_member *)xx_mem_calloc(footer->count, sizeof(*stream->items));
    units = (uint8_t *)xx_mem_alloc((size_t)AIB_MAX_NAME * 2U);
    if (!stream->items || !units) {
        if (units) xx_mem_free(units);
        return false;
    }
    stream->capacity = footer->count;
    for (index = 0U; index < footer->count; ++index) {
        aib_member *member = &stream->items[index];
        uint32_t name_units;
        uint32_t offset;
        uint32_t size;
        size_t unit;
        bool unsafe = false;
        if ((pd && xx_pd_is_stopped(pd)) || position > footer->table_end - (int64_t)AIB_RECORD_SIZE || !aib_read_at(device, base + position, record, sizeof(record))) {
            xx_mem_free(units);
            return false;
        }
        name_units = xx_data_get_u32(record + 20, 4, 0, false);
        if (name_units == 0U || name_units > AIB_MAX_NAME || position + (int64_t)AIB_RECORD_SIZE + (int64_t)name_units * 2 > footer->table_end ||
            !aib_read_at(device, base + position + AIB_RECORD_SIZE, units, (size_t)name_units * 2U)) {
            xx_mem_free(units);
            return false;
        }
        for (unit = 0U; unit < name_units; ++unit) {
            if (xx_data_get_u16(units + unit * 2U, 2, 0, false) == 0U) {
                xx_mem_free(units);
                return false;
            }
        }
        member->type = xx_data_get_u32(record, 4, 0, false);
        member->index = xx_data_get_u32(record + 4, 4, 0, false);
        member->xor_flag = xx_data_get_u32(record + 8, 4, 0, false);
        size = xx_data_get_u32(record + 12, 4, 0, false);
        offset = xx_data_get_u32(record + 16, 4, 0, false);
        if ((member->xor_flag != 0U && member->xor_flag != 2U) || offset < footer->data || offset > footer->info || size > footer->info - offset) {
            xx_mem_free(units);
            return false;
        }
        member->header_offset = base + position;
        member->header_size = (int64_t)AIB_RECORD_SIZE + (int64_t)name_units * 2;
        member->data_offset = base + offset;
        member->size = size;
        member->slot = index;
        member->name = aib_name_to_utf8(units, name_units, &unsafe);
        ++stream->count;
        if (!member->name) {
            xx_mem_free(units);
            return false;
        }
        member->extractable = !unsafe && aib_name_safe(member->name);
        position += member->header_size;
    }
    xx_mem_free(units);
    if (position != footer->table_end) return false;

    /* Non-empty regions must not overlap. */
    order = (size_t *)xx_mem_alloc(stream->count * sizeof(*order));
    if (!order) return false;
    aib_sort(order, stream->count, stream->items, aib_compare_by_offset);
    previous_end = -1;
    for (index = 0U; index < stream->count; ++index) {
        const aib_member *member = &stream->items[order[index]];
        if (member->size == 0) continue;
        if (member->data_offset < previous_end) {
            xx_mem_free(order);
            return false;
        }
        previous_end = member->data_offset + member->size;
    }
    xx_mem_free(order);
    return true;
}

/* A bootstrapper cut at its data offset: the input is the original overlay
 * alone, so it starts with the first stored file (decoder.dll, itself a PE)
 * and every absolute offset of the footer and table is `data_offset` too
 * large.  Recognised only when metadata_end - footer == data_offset exactly
 * and a table member then starts at the input's first byte; all other
 * checks run unchanged on the shifted offsets. */
static bool aib_try_trailer(xx_io_device *device, int64_t base, const aib_pe *pe, int64_t marker, aib_stream *stream, bool require_shift, xx_pd_struct *pd)
{
    uint8_t raw[AIB_FOOTER_SIZE];
    aib_footer footer;
    int64_t footer_offset = marker - (int64_t)AIB_FOOTER_SIZE, shift = 0;
    xx_mem_zero(&footer, sizeof(footer));
    if (footer_offset < pe->headers_end || !aib_read_at(device, base + footer_offset, raw, sizeof(raw))) return false;
    {
        uint32_t metadata_end = xx_data_get_u32(raw + 16, 4, 0, false), data = xx_data_get_u32(raw + 24, 4, 0, false);
        if ((int64_t)metadata_end > footer_offset && data && (int64_t)metadata_end - footer_offset == (int64_t)data) shift = (int64_t)data;
    }
    if ((require_shift && !shift) || !aib_check_footer(raw, footer_offset + shift, pe, &footer)) return false;
    if (footer.mode != 0U && !aib_read_external(device, base - shift, &footer, footer_offset + shift, stream)) {
        return false;
    }
    if (!aib_read_table(device, base - shift, &footer, stream, pd)) return false;
    if (shift) {
        size_t index;
        bool first = false;
        for (index = 0U; index < stream->count; ++index)
            if (stream->items[index].data_offset == base && stream->items[index].size > 0) first = true;
        if (!first) return false;
    }
    stream->footer_offset = base + footer_offset;
    stream->mode = footer.mode;
    stream->info_offset = footer.info;
    stream->data_offset = footer.data;
    xx_rt_memcpy(stream->guid, footer.guid, sizeof(stream->guid));
    return true;
}

static void aib_stream_reset(aib_stream *stream)
{
    aib_stream_release(stream);
    xx_mem_zero(stream, sizeof(*stream));
}

static aib_stream *aib_parse(Abstractformat *self, xx_pd_struct *pd)
{
    aib_pe pe;
    aib_stream *stream;
    int64_t total;
    int64_t avail;
    int64_t base;
    int64_t marker;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) {
        return NULL;
    }
    base = self->base_address;
    total = xx_io_total_size(self->device);
    if (total < 0 || base > total) return NULL;
    avail = total - base;
    if (!aib_parse_pe(self->device, base, avail, &pe)) return NULL;
    stream = (aib_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!stream) return NULL;
    stream->is_pe64 = pe.pe64;

    /* A signed bootstrapper: the trailer ends where the certificate table
     * starts.  Otherwise it ends the file. */
    if (pe.has_cert) {
        marker = aib_find_marker(self->device, base, pe.cert_offset);
        if (marker >= 0 && aib_try_trailer(self->device, base, &pe, marker, stream, false, pd)) {
            stream->is_signed = true;
            stream->is_pe64 = pe.pe64;
            stream->archive_end = total;
            return stream;
        }
        aib_stream_reset(stream);
        stream->is_pe64 = pe.pe64;
    }
    marker = aib_find_marker(self->device, base, avail);
    if (marker >= 0 && aib_try_trailer(self->device, base, &pe, marker, stream, false, pd)) {
        stream->archive_end = total;
        return stream;
    }
    /* A cut bootstrapper keeps the original certificate table after the
     * trailer, while its leading PE (decoder.dll) has none in its own
     * header.  Find a WIN_CERTIFICATE (length to EOF, revision 0x0200,
     * type PKCS#7) at an 8-byte aligned offset in the last 256 KiB. */
    {
        uint8_t *tail;
        int64_t have = avail < AIB_CUT_CERT_SCAN ? avail : AIB_CUT_CERT_SCAN, from = avail - have, at;
        marker = -1;
        aib_stream_reset(stream);
        stream->is_pe64 = pe.pe64;
        tail = have >= 8 ? (uint8_t *)xx_mem_alloc((size_t)have) : NULL;
        if (tail && aib_read_at(self->device, base + from, tail, (size_t)have)) {
            for (at = (from + 7) & ~(int64_t)7; at + 8 <= avail; at += 8) {
                const uint8_t *c = tail + (size_t)(at - from);
                if ((int64_t)xx_data_get_u32(c, 4, 0, false) == avail - at && xx_data_get_u16(c + 4, 2, 0, false) == 0x0200U &&
                    xx_data_get_u16(c + 6, 2, 0, false) == 0x0002U) {
                    marker = aib_find_marker(self->device, base, at);
                    break;
                }
            }
        }
        if (tail) xx_mem_free(tail);
        if (marker >= 0 && aib_try_trailer(self->device, base, &pe, marker, stream, true, pd)) {
            stream->is_signed = true;
            stream->archive_end = total;
            return stream;
        }
    }
    aib_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- companions -- */

/* ASCII case-insensitive "ends with". */
static bool aib_ends_with(const char *name, const char *suffix)
{
    size_t length = xx_str_len(name);
    size_t tail = xx_str_len(suffix);
    if (length < tail) return false;
    return aib_name_compare(name + length - tail, suffix) == 0;
}

/* One bare base name a companion may have (see the header comment). */
static bool aib_companion_name_ok(const char *name, const char *self)
{
    size_t index;
    if (!name || !aib_name_safe(name) || xx_extract_name_forbidden(name)) return false;
    for (index = 0U; name[index] != '\0'; ++index) {
        if (name[index] == '/' || name[index] == '\\') return false;
    }
    return index <= AIB_MAX_COMPANION_NAME && aib_name_compare(name, self) != 0;
}

/* What aib_add_companion did with one name. */
typedef enum aib_companion_e {
    AIB_COMPANION_LISTED = 0, /* the file was listed as a member */
    AIB_COMPANION_MISSING,    /* no regular file of that name beside the input */
    AIB_COMPANION_TAKEN,      /* the file is there; a table member has the name */
    AIB_COMPANION_REPEATED,   /* an earlier companion has the name: listed already, not opened again */
    AIB_COMPANION_CAP,        /* AIB_MAX_COMPANIONS are listed already */
    AIB_COMPANION_INVALID,    /* not a name a companion may have */
    AIB_COMPANION_STOPPED,    /* pd was stopped: a cancellation */
    AIB_COMPANION_NO_MEMORY
} aib_companion;

/* The two names become the same file (ASCII case folded): on Windows '_' is
 * written for a character that no file name can hold there. */
static bool aib_same_output(const char *left, const char *right)
{
    for (;; ++left, ++right) {
        uint8_t a = aib_fold((uint8_t)*left);
        uint8_t b = aib_fold((uint8_t)*right);
        if (a == 0U || b == 0U) return a == b;
        if (xx_extract_maps_names() && xx_extract_char_forbidden(a)) a = (uint8_t)'_';
        if (xx_extract_maps_names() && xx_extract_char_forbidden(b)) b = (uint8_t)'_';
        if (a != b) return false;
    }
}

/* Lists <folder><name> as a companion member when it opens as a regular
 * file and no member is written to the name yet.  *hit receives
 * the member listed (LISTED) or the one that has the name (TAKEN,
 * REPEATED). */
static aib_companion aib_add_companion(aib_stream *stream, const char *folder, const char *self_name, const char *name, size_t *companions, size_t *hit,
                                       xx_pd_struct *pd)
{
    aib_member *member;
    xx_io_device *device;
    char *path;
    int64_t size;
    size_t index;
    if (pd && xx_pd_is_stopped(pd)) return AIB_COMPANION_STOPPED;
    if (!aib_companion_name_ok(name, self_name)) return AIB_COMPANION_INVALID;
    for (index = 0U; index < stream->count && !aib_same_output(stream->items[index].name, name); ++index) {
    }
    if (index < stream->count && stream->items[index].companion) {
        *hit = index;
        return AIB_COMPANION_REPEATED;
    }
    if (*companions >= AIB_MAX_COMPANIONS) return AIB_COMPANION_CAP;
    path = xx_str_concat(folder, name);
    if (!path) return AIB_COMPANION_NO_MEMORY;
    device = xx_io_file_open_regular_ro(path);
    size = device ? xx_io_total_size(device) : -1;
    if (device) xx_io_close(device);
    if (size < 0) {
        xx_str_free(path);
        return AIB_COMPANION_MISSING;
    }
    if (index < stream->count) {
        xx_str_free(path);
        *hit = index;
        return AIB_COMPANION_TAKEN;
    }
    if (stream->count == stream->capacity) {
        size_t grown = stream->capacity + 16U;
        aib_member *items = (aib_member *)xx_mem_realloc(stream->items, grown * sizeof(*items));
        if (!items) {
            xx_str_free(path);
            return AIB_COMPANION_NO_MEMORY;
        }
        xx_mem_zero(items + stream->capacity, (grown - stream->capacity) * sizeof(*items));
        stream->items = items;
        stream->capacity = grown;
    }
    member = &stream->items[stream->count];
    member->name = xx_str_dup(name);
    if (!member->name) {
        xx_str_free(path);
        return AIB_COMPANION_NO_MEMORY;
    }
    member->companion = path;
    member->header_offset = -1;
    member->header_size = 0;
    member->data_offset = -1;
    member->size = size;
    member->slot = stream->count;
    member->extractable = true;
    *hit = stream->count;
    ++stream->count;
    ++*companions;
    return AIB_COMPANION_LISTED;
}

/* "<stem><n>.cab" for n = 1, 2, ... beside the input, up to the first
 * number whose file is missing (or whose name is not a valid companion
 * name).  A cabinet that is there but whose name a member already has is
 * not listed again, and the search goes on with the next number. */
static aib_companion aib_add_cabinets(aib_stream *stream, const char *folder, const char *self_name, const char *msi, size_t *companions, xx_pd_struct *pd)
{
    size_t stem = xx_str_len(msi) - 4U;
    char *cabinet = xx_str_create_len(stem + 3U + 4U); /* stem, at most three digits, ".cab" */
    aib_companion result = AIB_COMPANION_MISSING;
    unsigned number;
    if (!cabinet) return AIB_COMPANION_NO_MEMORY;
    for (number = 1U; number <= AIB_MAX_COMPANION_CABS; ++number) {
        size_t length = stem;
        size_t hit;
        xx_rt_memcpy(cabinet, msi, stem);
        length += aib_put_decimal(cabinet + length, number);
        xx_rt_memcpy(cabinet + length, ".cab", 5U);
        result = aib_add_companion(stream, folder, self_name, cabinet, companions, &hit, pd);
        if (result != AIB_COMPANION_LISTED && result != AIB_COMPANION_TAKEN && result != AIB_COMPANION_REPEATED) break;
    }
    xx_str_free(cabinet);
    return result;
}

/* The packages of the external name block, and the cabinets beside each
 * .msi, as members after the table's own.  Nothing is added unless the input
 * is a file read from offset 0 whose folder resolves to an absolute path.
 * Returns false when memory runs out while members are added, and when pd is
 * stopped: that is a cancellation, and the caller fails the parse as
 * aib_parse does on a stop. */
static bool aib_add_companions(Abstractformat *self, aib_stream *stream, xx_pd_struct *pd)
{
    const char *source;
    char *folder;
    size_t prefix = 0U;
    size_t companions = 0U;
    uint32_t entry;
    bool result = true;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (stream->external_count == 0U || self->base_address != 0) return true;
    source = xx_io_source_path(self->device);
    if (!source || source[0] == '\0' || xx_str_len(source) > AIB_MAX_SOURCE_PATH) return true;
    /* Resolved once, here: every companion path is absolute, so a later
     * change of the current directory cannot redirect an extraction. */
    folder = aib_input_folder(source, &prefix);
    if (!folder) return true;
    for (entry = 0U; entry < stream->external_count && result; ++entry) {
        const char *name = stream->externals[entry];
        aib_companion outcome;
        size_t hit = 0U;
        if (pd && xx_pd_is_stopped(pd)) {
            result = false;
            break;
        }
        if (!name || !(aib_ends_with(name, ".msi") || aib_ends_with(name, ".msp"))) continue;
        outcome = aib_add_companion(stream, folder, source + prefix, name, &companions, &hit, pd);
        if (outcome == AIB_COMPANION_STOPPED || outcome == AIB_COMPANION_NO_MEMORY) result = false;
        if (outcome == AIB_COMPANION_STOPPED || outcome == AIB_COMPANION_NO_MEMORY || outcome == AIB_COMPANION_CAP) break;
        /* A .msi beside the input brings its cabinets, also when a table
         * member already has its name; each name's cabinets once. */
        if ((outcome != AIB_COMPANION_LISTED && outcome != AIB_COMPANION_TAKEN && outcome != AIB_COMPANION_REPEATED) || !aib_ends_with(name, ".msi") ||
            stream->items[hit].cabinets_probed) {
            continue;
        }
        stream->items[hit].cabinets_probed = true;
        outcome = aib_add_cabinets(stream, folder, source + prefix, name, &companions, pd);
        if (outcome == AIB_COMPANION_STOPPED || outcome == AIB_COMPANION_NO_MEMORY) result = false;
        if (outcome == AIB_COMPANION_CAP) break;
    }
    xx_str_free(folder);
    return result;
}

/* ----------------------------------------------------------- lifecycle -- */

void xx_advanced_installer_bootstrapper_init(xx_advanced_installer_bootstrapper *archive, xx_io_device *device, int64_t base_address)
{
    if (!archive) return;
    xx_mem_zero(archive, sizeof(*archive));
    xx_format_init(&archive->format, device, base_address);
    archive->format.endian = XX_ENDIAN_LITTLE;
    archive->format.file_type = XX_ADVANCED_INSTALLER_BOOTSTRAPPER_FILE_TYPE;
    archive->format.format_type = XX_TYPE_ARCHIVE;
    archive->format.os = XX_OS_WINDOWS;
    archive->format.is_archive = true;
    archive->format.is_executable = true;
    xx_format_set_mime_type(&archive->format, "application/vnd.microsoft.portable-executable");
    xx_format_set_extension(&archive->format, "exe");
    archive->format.check_is_valid = xx_advanced_installer_bootstrapper_check_is_valid;
    archive->format.handle_base_info = xx_advanced_installer_bootstrapper_handle_base_info;
    archive->format.get_format_size = xx_advanced_installer_bootstrapper_get_format_size;
    archive->format.get_number_of_archive_records = xx_advanced_installer_bootstrapper_get_number_of_archive_records;
    archive->format.create_archive_records_reading = xx_advanced_installer_bootstrapper_create_archive_records_reading;
    archive->format.get_current_archive_record = xx_advanced_installer_bootstrapper_get_current_archive_record;
    archive->format.unpack_current_archive_record = xx_advanced_installer_bootstrapper_unpack_current_archive_record;
    archive->format.archive_record_move_to_next = xx_advanced_installer_bootstrapper_archive_record_move_to_next;
    archive->format.free_archive_records_reading = xx_advanced_installer_bootstrapper_free_archive_records_reading;
    archive->format.destroy = aib_vtable_destroy;
    archive->footer_offset = -1;
}

xx_advanced_installer_bootstrapper *xx_advanced_installer_bootstrapper_create(xx_io_device *device, int64_t base_address)
{
    xx_advanced_installer_bootstrapper *archive = (xx_advanced_installer_bootstrapper *)xx_mem_alloc(sizeof(*archive));
    if (archive) {
        xx_advanced_installer_bootstrapper_init(archive, device, base_address);
    }
    return archive;
}

void xx_advanced_installer_bootstrapper_destroy(xx_advanced_installer_bootstrapper *archive)
{
    if (!archive) return;
    /* Not xx_format_destroy: that dispatches through format.destroy, which is
     * the wrapper below, and the two would recurse. */
    if (archive->format.close) archive->format.close(&archive->format);
    xx_format_cleanup_extra_parameters(&archive->format);
    if (archive->external_name) {
        xx_str_free(archive->external_name);
        archive->external_name = NULL;
    }
    archive->number_of_records = 0U;
}

void xx_advanced_installer_bootstrapper_free(xx_advanced_installer_bootstrapper *archive)
{
    if (!archive) return;
    xx_advanced_installer_bootstrapper_destroy(archive);
    xx_mem_free(archive);
}

static void aib_vtable_destroy(Abstractformat *self)
{
    xx_advanced_installer_bootstrapper_destroy((xx_advanced_installer_bootstrapper *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_advanced_installer_bootstrapper_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    aib_stream *stream = aib_parse(self, pd);
    if (!stream) return false;
    aib_stream_free(stream);
    return true;
}

bool xx_advanced_installer_bootstrapper_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_advanced_installer_bootstrapper *archive = (xx_advanced_installer_bootstrapper *)self;
    aib_stream *stream;
    char version[8];
    size_t length;
    if (!self || (pd && xx_pd_is_stopped(pd))) return false;
    self->base_info_handled = true;
    stream = aib_parse(self, pd);
    if (stream && !aib_add_companions(self, stream, pd)) {
        aib_stream_free(stream);
        stream = NULL;
    }
    if (!stream) {
        self->is_valid = false;
        self->format_size = 0;
        return false;
    }
    self->is_valid = true;
    self->format_size = stream->archive_end - self->base_address;
    self->overlay_offset = -1;
    self->overlay_size = 0;
    self->number_of_archive_records = stream->count;
    self->is_signed = stream->is_signed;
    self->arch = stream->is_pe64 ? XX_ARCH_X86_64 : XX_ARCH_X86;
    length = aib_put_decimal(version, AIB_VERSION);
    version[length] = '\0';
    xx_format_set_version(self, version);
    archive->number_of_records = stream->count;
    archive->mode = stream->mode;
    archive->info_offset = stream->info_offset;
    archive->data_offset = stream->data_offset;
    archive->footer_offset = stream->footer_offset;
    archive->is_signed = stream->is_signed;
    archive->is_pe64 = stream->is_pe64;
    xx_rt_memcpy(archive->guid, stream->guid, sizeof(archive->guid));
    if (archive->external_name) xx_str_free(archive->external_name);
    archive->external_name = stream->external_name;
    stream->external_name = NULL;
    aib_stream_free(stream);
    return true;
}

int64_t xx_advanced_installer_bootstrapper_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_advanced_installer_bootstrapper_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_advanced_installer_bootstrapper *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool aib_set_record(xx_archive_record *record, const aib_member *member)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = member->header_offset;
    record->header_size = member->header_size;
    record->data_offset = member->data_offset;
    record->compressed_size = member->size;
    return xx_archive_record_set_original_name(record, member->name) && xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)member->size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, (uint64_t)member->size) &&
           /* Stored; xor_flag 2 only obfuscates the first 0x200 bytes and
            * is undone on extraction. */
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, 0U) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, false) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

xx_archive_record_state *xx_advanced_installer_bootstrapper_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    aib_stream *stream;
    xx_archive_record_state *state;
    if (!self || !self->device) return NULL;
    stream = aib_parse(self, pd);
    if (!stream) return NULL;
    if (stream->count == 0U || !aib_add_companions(self, stream, pd) || !aib_make_unique(stream)) {
        aib_stream_free(stream);
        return NULL;
    }
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) {
        aib_stream_free(stream);
        return NULL;
    }
    xx_archive_record_state_init(state, self);
    state->internal_state = stream;
    state->free_internal = aib_stream_free;
    state->total_records = (int64_t)stream->count;
    if (!xx_format_append_options(&state->options, options) || !aib_set_record(&state->current_record, &stream->items[0])) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = true;
    state->current_index = 0;
    return state;
}

const xx_archive_record *xx_advanced_installer_bootstrapper_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_advanced_installer_bootstrapper_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    aib_stream *stream;
    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    stream = (aib_stream *)state->internal_state;
    if (!stream || stream->current + 1U >= stream->count) {
        xx_archive_record_cleanup(&state->current_record);
        xx_archive_record_init(&state->current_record);
        state->has_record = false;
        return false;
    }
    ++stream->current;
    ++state->current_index;
    state->has_record = aib_set_record(&state->current_record, &stream->items[stream->current]);
    return state->has_record;
}

static bool aib_write_all(xx_io_device *output, const uint8_t *data, size_t size)
{
    size_t done = 0U;
    while (done < size) {
        ssize_t sent = xx_io_write(output, data + done, size - done);
        if (sent <= 0 || (size_t)sent > size - done) return false;
        done += (size_t)sent;
    }
    return true;
}

/* A companion: the file beside the input, opened again by its absolute path
 * (no-follow, regular one-link file only) and refused when its size changed
 * since it was listed.  Trust model: the input's folder is trusted (the
 * caller chose it, as it chose the input); only the archive's content is
 * not.  The archive can pick neither the folder nor a name with a folder
 * part, so binding by path is enough; a same-size file put in place between
 * listing and extraction by someone who can write that folder is not
 * detected, and no file-identity check is attempted. */
static bool aib_extract_companion(const aib_member *member, xx_io_device *output, xx_pd_struct *pd)
{
    xx_io_device *input = xx_io_file_open_regular_ro(member->companion);
    bool result;
    if (!input) return false;
    result = xx_io_total_size(input) == member->size && (!output || xx_store_unpack_device(input, 0, member->size, output, pd));
    xx_io_close(input);
    return result;
}

/* Copy one member to `output`, undoing the XOR of its first 0x200 bytes. */
static bool aib_extract(xx_io_device *device, const aib_member *member, xx_io_device *output, xx_pd_struct *pd)
{
    uint8_t head[AIB_XOR_SIZE];
    int64_t head_size = 0;
    int64_t index;
    int64_t total = xx_io_total_size(device);
    if (member->companion) return aib_extract_companion(member, output, pd);
    if (member->data_offset < 0 || member->size < 0 || total < 0 || member->data_offset > total || member->size > total - member->data_offset) {
        return false;
    }
    if (!output) return true;
    if (member->xor_flag == 2U && member->size > 0) {
        head_size = member->size < (int64_t)AIB_XOR_SIZE ? member->size : (int64_t)AIB_XOR_SIZE;
        if (!aib_read_at(device, member->data_offset, head, (size_t)head_size)) {
            return false;
        }
        for (index = 0; index < head_size; ++index) head[index] ^= 0xFFU;
        if (!aib_write_all(output, head, (size_t)head_size)) return false;
    }
    if (member->size > head_size) {
        return xx_store_unpack_device(device, member->data_offset + head_size, member->size - head_size, output, pd);
    }
    return true;
}

bool xx_advanced_installer_bootstrapper_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    aib_stream *stream;
    const aib_member *member;
    const xx_var *option;
    const char *base_path = NULL;
    char *converted = NULL;
    char *target = NULL;
    xx_io_device *output;
    size_t base_length;
    bool overwrite;
    bool result;
    if (!self || !self->device || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    stream = (aib_stream *)state->internal_state;
    if (!stream || stream->current >= stream->count) return false;
    member = &stream->items[stream->current];

    option = xx_format_resolve_extra_parameter(self, &state->options, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    if (option && (uint64_t)member->size > xx_var_get_u64(option)) {
        return false;
    }
    option = xx_format_resolve_extra_parameter(self, &state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!option) {
        /* No destination: report whether the member is addressable. */
        return aib_extract(self->device, member, NULL, pd);
    }
    if (!member->extractable || !aib_name_safe(member->name) || xx_extract_name_refused(member->name)) return false;
    if (option->type == XX_VAR_TYPE_STRING || option->type == XX_VAR_TYPE_STRING_VIEW) {
        base_path = xx_var_get_str(option);
    } else if (option->type == XX_VAR_TYPE_WSTRING || option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        converted = xx_str_unicode_to_utf8(xx_var_get_wstr(option));
        base_path = converted;
    }
    if (!base_path) {
        if (converted) xx_str_free(converted);
        return false;
    }
    base_length = xx_str_len(base_path);
    if (base_length != 0U && base_path[base_length - 1U] != '/' && base_path[base_length - 1U] != '\\') {
        target = xx_str_concat3(base_path, "/", member->name);
    } else {
        target = xx_str_concat(base_path, member->name);
    }
    if (converted) xx_str_free(converted);
    if (!target) return false;
    if (!xx_store_create_dirs_a(target, false)) {
        xx_str_free(target);
        return false;
    }
    option = xx_format_resolve_extra_parameter(self, &state->options, XX_META_ID_OPT_OVERWRITE);
    overwrite = option && xx_var_get_bool(option);
    /* Without the overwrite option an existing file is never replaced. */
    output = xx_io_file_open(target, overwrite ? "wb" : "wbx");
    if (!output) {
        xx_str_free(target);
        return false;
    }
    result = aib_extract(self->device, member, output, pd);
    if (xx_io_close(output) != 0) result = false;
    if (!result) xx_rt_remove(target);
    xx_str_free(target);
    return result;
}

void xx_advanced_installer_bootstrapper_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}

/* ------------------------------------------------------------- getters -- */

uint32_t xx_advanced_installer_bootstrapper_get_mode(const xx_advanced_installer_bootstrapper *archive)
{
    return archive ? archive->mode : 0U;
}

const char *xx_advanced_installer_bootstrapper_get_guid(const xx_advanced_installer_bootstrapper *archive)
{
    return (archive && archive->guid[0] != '\0') ? archive->guid : NULL;
}

const char *xx_advanced_installer_bootstrapper_get_external_name(const xx_advanced_installer_bootstrapper *archive)
{
    return archive ? archive->external_name : NULL;
}
