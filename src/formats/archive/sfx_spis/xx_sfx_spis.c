/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: ../XArchive/sfx/xspissfx.cpp
 * Independent bounded parser; borrowed source device; safe numbered outputs.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/archive/sfx_spis/xx_sfx_spis.h"
#include "xxfclib/formats/archive/spis/xx_spis.h"
#include "../../common/xx_carrier_helpers.h"
#include "xxfclib/algo/lzh/xx_lzh.h"

/* GP-Install also puts a type-0 SPIS stream in a PE resource named
 * TCOMPRESS/SIDE.  The resource directory supplies the exact compressed
 * extent; scanning for SPIS inside .rsrc would include unrelated resources. */
#define SP_RESOURCE_MAX_SIZE (16U * 1024U * 1024U)
#define SP_RESOURCE_MAX_PLAIN (64U * 1024U * 1024U)

typedef struct sp_resource_root {
    int64_t file_offset;
    uint32_t byte_count;
} sp_resource_root;

static bool sp_resource_span(const sp_resource_root *root, uint32_t offset, uint32_t size)
{
    return offset <= root->byte_count && size <= root->byte_count - offset;
}

static bool sp_resource_name(Abstractformat *f, const sp_resource_root *root, uint32_t offset, const char *wanted)
{
    uint8_t header[2], data[64];
    size_t i, length = xx_rt_strlen(wanted);
    if (length > sizeof(data) / 2U || !sp_resource_span(root, offset, 2U) || !pm_read(f, root->file_offset + offset, header, sizeof(header)) ||
        xx_data_get_u16(header, 2, 0, false) != length || !sp_resource_span(root, offset + 2U, (uint32_t)(length * 2U)) ||
        !pm_read(f, root->file_offset + offset + 2U, data, length * 2U))
        return false;
    for (i = 0U; i < length; ++i)
        if (data[i * 2U] != (uint8_t)wanted[i] || data[i * 2U + 1U] != 0U) return false;
    return true;
}

static bool sp_resource_child(Abstractformat *f, const sp_resource_root *root, uint32_t directory, const char *wanted, bool require_directory, uint32_t *child)
{
    uint8_t header[16], entry[8];
    uint32_t count, i;
    bool found = false;
    if (!sp_resource_span(root, directory, sizeof(header)) || !pm_read(f, root->file_offset + directory, header, sizeof(header))) return false;
    count = (uint32_t)xx_data_get_u16(header + 12, 2, 0, false) + xx_data_get_u16(header + 14, 2, 0, false);
    if (count == 0U || count > 256U || !sp_resource_span(root, directory + 16U, count * 8U)) return false;
    for (i = 0U; i < count; ++i) {
        uint32_t name, value;
        if (!pm_read(f, root->file_offset + directory + 16U + i * 8U, entry, sizeof(entry))) return false;
        name = xx_data_get_u32(entry, 4, 0, false);
        value = xx_data_get_u32(entry + 4, 4, 0, false);
        if (!(name & UINT32_C(0x80000000)) || !sp_resource_name(f, root, name & UINT32_C(0x7fffffff), wanted)) continue;
        if (found || !!(value & UINT32_C(0x80000000)) != require_directory) return false;
        *child = value & UINT32_C(0x7fffffff);
        found = true;
    }
    return found;
}

static bool sp_resource_leaf(Abstractformat *f, const sp_resource_root *root, uint32_t directory, uint32_t section_rva, int64_t section_file, uint32_t section_size,
                             int64_t *at, uint32_t *size)
{
    uint8_t header[16], entry[8], leaf[16];
    uint32_t count, i;
    bool found = false;
    if (!sp_resource_span(root, directory, sizeof(header)) || !pm_read(f, root->file_offset + directory, header, sizeof(header))) return false;
    count = (uint32_t)xx_data_get_u16(header + 12, 2, 0, false) + xx_data_get_u16(header + 14, 2, 0, false);
    if (count == 0U || count > 64U || !sp_resource_span(root, directory + 16U, count * 8U)) return false;
    for (i = 0U; i < count; ++i) {
        uint32_t value, rva, bytes;
        if (!pm_read(f, root->file_offset + directory + 16U + i * 8U, entry, sizeof(entry))) return false;
        value = xx_data_get_u32(entry + 4, 4, 0, false);
        if (value & UINT32_C(0x80000000) || !sp_resource_span(root, value, sizeof(leaf)) || !pm_read(f, root->file_offset + value, leaf, sizeof(leaf))) return false;
        rva = xx_data_get_u32(leaf, 4, 0, false);
        bytes = xx_data_get_u32(leaf + 4, 4, 0, false);
        if (found || rva < section_rva || bytes < 21U || bytes > SP_RESOURCE_MAX_SIZE || rva - section_rva > section_size || bytes > section_size - (rva - section_rva))
            return false;
        *at = section_file + (rva - section_rva);
        *size = bytes;
        found = true;
    }
    return found;
}

static bool sp_pe_resource(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t header[64], entry[40], blob[21];
    uint32_t pe, resource_rva, resource_size, section_rva = 0U;
    uint32_t section_size = 0U, type, name, leaf_size;
    uint16_t sections, optional_size, optional_magic;
    int64_t section_file = -1, leaf_at, limit = pm_available(f);
    sp_resource_root root;
    uint8_t *packed = NULL, *plain = NULL;
    uint32_t raw_size, sum = 0U;
    size_t in = 0U, out = 0U, i, packed_size;
    uint8_t last = 0U;
    bool ok = false;

    if (carrier_stop(pd) || limit < 512 || !pm_read(f, 0, header, 64) || xx_rt_memcmp(header, "MZ", 2)) return false;
    pe = xx_data_get_u32(header + 60, 4, 0, false);
    if (pe < 64U || pe > 1048576U || !carrier_range(limit, pe, 24U) || !pm_read(f, pe, header, 24) || xx_rt_memcmp(header, "PE\0\0", 4)) return false;
    sections = xx_data_get_u16(header + 6, 2, 0, false);
    optional_size = xx_data_get_u16(header + 20, 2, 0, false);
    if (!sections || sections > 96U || optional_size < 128U || optional_size > 4096U || !carrier_range(limit, (uint64_t)pe + 24U, optional_size) ||
        !pm_read(f, (int64_t)pe + 24, header, 64))
        return false;
    optional_magic = xx_data_get_u16(header, 2, 0, false);
    if (optional_magic != 0x10bU && optional_magic != 0x20bU) return false;
    if (optional_size < (optional_magic == 0x10bU ? 120U : 136U)) return false;
    if (!pm_read(f, (int64_t)pe + 24 + (optional_magic == 0x10bU ? 96 : 112) + 16, header, 8)) return false;
    resource_rva = xx_data_get_u32(header, 4, 0, false);
    resource_size = xx_data_get_u32(header + 4, 4, 0, false);
    if (resource_size < 16U || resource_size > SP_RESOURCE_MAX_SIZE || !carrier_range(limit, (uint64_t)pe + 24U + optional_size, (uint64_t)sections * 40U)) return false;
    for (i = 0U; i < sections; ++i) {
        uint32_t rva, raw, bytes;
        if (carrier_stop(pd) || !pm_read(f, (int64_t)pe + 24 + optional_size + (int64_t)i * 40, entry, 40)) return false;
        rva = xx_data_get_u32(entry + 12, 4, 0, false);
        bytes = xx_data_get_u32(entry + 16, 4, 0, false);
        raw = xx_data_get_u32(entry + 20, 4, 0, false);
        if (resource_rva < rva || resource_rva - rva > bytes || resource_size > bytes - (resource_rva - rva)) continue;
        if (section_file >= 0 || !carrier_range(limit, raw, bytes)) return false;
        section_file = raw;
        section_rva = rva;
        section_size = bytes;
    }
    if (section_file < 0) return false;
    root.file_offset = section_file + (resource_rva - section_rva);
    root.byte_count = resource_size;
    if (!sp_resource_child(f, &root, 0U, "TCOMPRESS", true, &type) || !sp_resource_child(f, &root, type, "SIDE", true, &name) ||
        !sp_resource_leaf(f, &root, name, section_rva, section_file, section_size, &leaf_at, &leaf_size))
        return false;
    /* The first resource level is type, the second is name and the third
     * contains language leaves.  The entire selected leaf is the SPIS span. */
    if (!pm_read(f, leaf_at, blob, sizeof(blob)) || xx_rt_memcmp(blob, "SPIS\x1aRLE", 8) || blob[12] != 0U || xx_data_get_u32(blob + 17, 4, 0, false) > 2U) return false;
    raw_size = xx_data_get_u32(blob + 8, 4, 0, false);
    if (raw_size < 2U || raw_size > SP_RESOURCE_MAX_PLAIN) return false;
    packed_size = (size_t)leaf_size - sizeof(blob);
    packed = (uint8_t *)xx_mem_alloc(packed_size);
    plain = (uint8_t *)xx_mem_alloc(raw_size);
    if (!packed || !plain || !pm_read(f, leaf_at + (int64_t)sizeof(blob), packed, packed_size)) goto done;
    while (in < packed_size) {
        uint8_t value = packed[in++];
        if (value == 0x94U) {
            if (in >= packed_size) goto done;
            value = packed[in++];
            if (value >= 2U) {
                size_t repeat = (size_t)value - 1U;
                if (repeat > (size_t)raw_size - out) goto done;
                while (repeat--) plain[out++] = last;
            } else if (value == 0U) {
                if (out == raw_size) goto done;
                plain[out++] = 0x94U;
            }
            last = 0x94U;
        } else {
            if (out == raw_size) goto done;
            plain[out++] = last = value;
        }
    }
    if (out != raw_size || plain[0] != 'B' || plain[1] != 'M' || xx_data_get_u32(plain + 2, 4, 0, false) != raw_size) goto done;
    for (i = 0U; i < out; ++i) sum += plain[i];
    if (sum != xx_data_get_u32(blob + 13, 4, 0, false) || carrier_stop(pd) || !pm_add(f, s, "MAINICON.bmp", leaf_at + 21, packed_size)) goto done;
    s->items[s->count - 1U].memory = plain;
    s->items[s->count - 1U].size = raw_size;
    s->size = limit;
    plain = NULL;
    ok = true;
done:
    xx_mem_free(packed);
    xx_mem_free(plain);
    return ok;
}

/* The Win16 InstallUs bootstrap stores two precisely sized SPIS blobs.
 * Each stored or LZH record is self-contained; later SPIS headers start new
 * segments and close the previous segment's declared decoded-size sum. */
static bool sp_installus_members(Abstractformat *f, pm_stream *s, int64_t begin, int64_t end, xx_pd_struct *pd)
{
    uint8_t header[25], name_bytes[96];
    int64_t at = begin;
    uint64_t declared = 0U, summed = 0U;
    unsigned segment_count = 0U;
    while (at < end) {
        uint16_t name_size;
        uint32_t raw_size, packed_size, checksum, flags, sum = 0U;
        uint8_t method;
        uint8_t *packed = NULL, *plain = NULL;
        size_t written = 0U, i;
        bool okay;
        if (carrier_stop(pd)) return false;
        if (end - at >= 21 && pm_read(f, at, header, 21) && !xx_rt_memcmp(header, "SPIS\x1a", 5)) {
            if (segment_count && summed != declared) return false;
            if (xx_rt_memcmp(header + 5, "LZH", 3) || header[12] != 1U || xx_data_get_u32(header + 17, 4, 0, false) != 0U) return false;
            declared = xx_data_get_u32(header + 8, 4, 0, false);
            summed = 0U;
            ++segment_count;
            at += 21;
            continue;
        }
        if (!segment_count || s->count >= 128U || end - at < 25 || !pm_read(f, at, header, sizeof(header))) return false;
        name_size = xx_data_get_u16(header, 2, 0, false);
        raw_size = xx_data_get_u32(header + 8, 4, 0, false);
        packed_size = xx_data_get_u32(header + 12, 4, 0, false);
        method = header[16];
        checksum = xx_data_get_u32(header + 17, 4, 0, false);
        flags = xx_data_get_u32(header + 21, 4, 0, false);
        if (name_size == 0U || name_size >= sizeof(name_bytes) || (method != 0U && method != 2U) || flags != 0U || raw_size > SP_RESOURCE_MAX_PLAIN ||
            packed_size > SP_RESOURCE_MAX_SIZE || (method == 0U && raw_size != packed_size) || (!!raw_size != !!packed_size) ||
            !carrier_range(end, (uint64_t)at + 25U, (uint64_t)name_size + packed_size) || raw_size > declared - summed)
            return false;
        if (!pm_read(f, at + 25, name_bytes, name_size)) return false;
        for (i = 0U; i < name_size; ++i) {
            uint8_t c = name_bytes[i];
            if (c < 0x20U || c > 0x7eU || c == '/' || c == '\\' || c == ':' || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*') return false;
        }
        if (name_bytes[0] == '.' || name_bytes[0] == ' ' || name_bytes[name_size - 1U] == '.' || name_bytes[name_size - 1U] == ' ') return false;
        name_bytes[name_size] = 0U;
        plain = (uint8_t *)xx_mem_alloc(raw_size ? raw_size : 1U);
        if (!plain) return false;
        if (raw_size) {
            if (method == 0U) {
                okay = pm_read(f, at + 25 + name_size, plain, raw_size);
            } else {
                packed = (uint8_t *)xx_mem_alloc(packed_size);
                okay = packed && pm_read(f, at + 25 + name_size, packed, packed_size) && xx_lzh1_decode_memory(packed, packed_size, plain, raw_size, &written) &&
                       written == raw_size;
            }
            if (okay)
                for (i = 0U; i < raw_size; ++i) sum += plain[i];
            xx_mem_free(packed);
            /* Stored members may omit the additive checksum (zero field).
             * Compressed members carry it, as do stored members that set it. */
            if (!okay || ((method != 0U || checksum != 0U) && sum != checksum)) {
                xx_mem_free(plain);
                return false;
            }
        } else if (checksum != 0U) {
            xx_mem_free(plain);
            return false;
        }
        if (carrier_stop(pd) || !pm_add(f, s, (const char *)name_bytes, at + 25 + name_size, packed_size)) {
            xx_mem_free(plain);
            return false;
        }
        xx_rt_snprintf(s->items[s->count - 1U].name, sizeof(s->items[s->count - 1U].name), "%s", (const char *)name_bytes);
        s->items[s->count - 1U].memory = plain;
        s->items[s->count - 1U].size = raw_size;
        summed += raw_size;
        at += 25 + name_size + packed_size;
    }
    return segment_count != 0U && summed == declared && at == end;
}

static bool sp_name_equal(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        char x = (*a >= 'a' && *a <= 'z') ? (char)(*a - 'a' + 'A') : *a;
        char y = (*b >= 'a' && *b <= 'z') ? (char)(*b - 'a' + 'A') : *b;
        if (x != y) return false;
        if (!x) return true;
    }
}

static bool sp_name_used(const pm_stream *s, size_t before, const char *name)
{
    size_t i;
    for (i = 0U; i < before; ++i)
        if (sp_name_equal(s->items[i].name, name)) return true;
    return false;
}

/* InstallUs sets may store one file name twice (Topics.exe: MVIEWER2.EXE).
 * As in the reference reader, the first keeps its name and each later one
 * becomes "<stem>_<n><.ext>" with the smallest n >= 2 that no earlier member
 * uses, names compared case-insensitively.  The names are printable ASCII
 * without separators (checked when read), at most 128 members. */
static bool sp_installus_dedupe(pm_stream *s, xx_pd_struct *pd)
{
    size_t i;
    for (i = 1U; i < s->count; ++i) {
        char original[sizeof(s->items[0].name)], candidate[sizeof(s->items[0].name)];
        size_t length, dot, k;
        unsigned n;
        bool found = false;
        if (carrier_stop(pd)) return false;
        if (!sp_name_used(s, i, s->items[i].name)) continue;
        xx_rt_snprintf(original, sizeof(original), "%s", s->items[i].name);
        length = xx_rt_strlen(original);
        dot = length;
        for (k = length; k > 1U; --k)
            if (original[k - 1U] == '.') {
                dot = k - 1U;
                break;
            }
        for (n = 2U; !found && n < (unsigned)s->count + 2U; ++n) {
            char suffix[16];
            size_t suffix_length = (size_t)xx_rt_snprintf(suffix, sizeof(suffix), "_%u", n), stem = dot;
            if (suffix_length >= sizeof(suffix)) return false;
            /* Shorten the stem rather than the extension if the field is full. */
            if (stem + suffix_length + (length - dot) >= sizeof(candidate)) {
                /* No room for a suffix even with a one-byte stem: the member
                 * keeps its stored name, as before this rule. */
                if (suffix_length + (length - dot) + 1U >= sizeof(candidate)) break;
                stem = sizeof(candidate) - 1U - suffix_length - (length - dot);
            }
            xx_rt_memcpy(candidate, original, stem);
            xx_rt_memcpy(candidate + stem, suffix, suffix_length);
            xx_rt_memcpy(candidate + stem + suffix_length, original + dot, length - dot);
            candidate[stem + suffix_length + (length - dot)] = 0;
            found = !sp_name_used(s, i, candidate);
        }
        if (!found) continue;
        xx_rt_memcpy(s->items[i].name, candidate, xx_rt_strlen(candidate) + 1U);
    }
    return true;
}

static bool sp_blob(Abstractformat *f, int64_t at, int64_t end, xx_pd_struct *pd)
{
    uint8_t h[25];
    uint64_t total = 0, declared;
    bool single;
    int64_t p = at + 21;
    if (end - at < 21 || !pm_read(f, at, h, 21) || xx_rt_memcmp(h, "SPIS\x1a", 5) ||
        (xx_rt_memcmp(h + 5, "NON", 3) && xx_rt_memcmp(h + 5, "RLE", 3) && xx_rt_memcmp(h + 5, "LZH", 3) && xx_rt_memcmp(h + 5, "CUS", 3) &&
         xx_rt_memcmp(h + 5, "LH5", 3)) ||
        h[12] > 1 || xx_data_get_u32(h + 17, 4, 0, false) > 2)
        return false;
    declared = xx_data_get_u32(h + 8, 4, 0, false);
    single = h[12] == 0;
    if (single) {
        if (!xx_rt_memcmp(h + 5, "NON", 3) && !xx_data_get_u32(h + 17, 4, 0, false) &&
            (declared != (uint64_t)(end - p) || (xx_data_get_u32(h + 13, 4, 0, false) && !carrier_sum(f, p, end - p, xx_data_get_u32(h + 13, 4, 0, false), pd))))
            return false;
        return p < end || !declared;
    }
    while (p < end) {
        uint16_t name;
        uint32_t packed, raw;
        if (carrier_stop(pd) || end - p < 21 || !pm_read(f, p, h, 21)) return false;
        if (!xx_rt_memcmp(h, "SPIS\x1a", 5)) {
            if (total != declared || h[12] != 1U || xx_data_get_u32(h + 17, 4, 0, false) > 2U ||
                (xx_rt_memcmp(h + 5, "NON", 3) && xx_rt_memcmp(h + 5, "RLE", 3) && xx_rt_memcmp(h + 5, "LZH", 3) && xx_rt_memcmp(h + 5, "CUS", 3) &&
                 xx_rt_memcmp(h + 5, "LH5", 3)))
                return false;
            declared = xx_data_get_u32(h + 8, 4, 0, false);
            total = 0U;
            p += 21;
            continue;
        }
        if (end - p < 25 || !pm_read(f, p, h, 25)) return false;
        name = xx_data_get_u16(h, 2, 0, false);
        raw = xx_data_get_u32(h + 8, 4, 0, false);
        packed = xx_data_get_u32(h + 12, 4, 0, false);
        if (!name || name > 4096 || h[16] > 4 || xx_data_get_u32(h + 21, 4, 0, false) > 2 || (uint64_t)25 + name + packed > (uint64_t)(end - p) ||
            (!h[16] && raw != packed))
            return false;
        if (!h[16] && !xx_data_get_u32(h + 21, 4, 0, false) && xx_data_get_u32(h + 17, 4, 0, false) &&
            !carrier_sum(f, p + 25 + name, packed, xx_data_get_u32(h + 17, 4, 0, false), pd)) {
            return false;
        }
        total += raw;
        if (total > declared) return false;
        p += 25 + name + packed;
    }
    return p == end && total == declared;
}

/* The PE security directory uses a file offset, not an RVA.  A signed
 * GP-Install ends its SPIS chain before the aligned WIN_CERTIFICATE table.
 * Only a complete, precisely framed table at EOF may bound that chain. */
static bool sp_pe_payload_end(Abstractformat *f, int64_t overlay, int64_t *end, bool *certificate, xx_pd_struct *pd)
{
    uint8_t h[24], padding[7];
    uint32_t pe, directory_count, offset, bytes;
    uint16_t optional_size, magic;
    unsigned directory_base, count_offset;
    int64_t at, limit = pm_available(f);
    *end = limit;
    *certificate = false;
    if (!pm_read(f, 60, h, 4)) return false;
    pe = xx_data_get_u32(h, 4, 0, false);
    if (!pm_read(f, pe, h, 24)) return false;
    optional_size = xx_data_get_u16(h + 20, 2, 0, false);
    if (!pm_read(f, (int64_t)pe + 24, h, 2)) return false;
    magic = xx_data_get_u16(h, 2, 0, false);
    directory_base = magic == 0x10bU ? 96U : 112U;
    count_offset = directory_base - 4U;
    if (optional_size < directory_base) return true;
    if (!pm_read(f, (int64_t)pe + 24 + count_offset, h, 4)) return false;
    directory_count = xx_data_get_u32(h, 4, 0, false);
    if (directory_count < 5U) return true;
    if (optional_size < directory_base + 40U || !pm_read(f, (int64_t)pe + 24 + directory_base + 32U, h, 8)) return false;
    offset = xx_data_get_u32(h, 4, 0, false);
    bytes = xx_data_get_u32(h + 4, 4, 0, false);
    if (!offset && !bytes) return true;
    if (!offset || bytes < 8U || (offset & 7U) || offset < overlay || !carrier_range(limit, offset, bytes) || (uint64_t)offset + bytes != (uint64_t)limit) return false;
    at = offset;
    while (at < limit) {
        uint32_t length;
        uint64_t aligned;
        size_t pad;
        if (carrier_stop(pd) || limit - at < 8 || !pm_read(f, at, h, 8)) return false;
        length = xx_data_get_u32(h, 4, 0, false);
        /* The supported signed layout carries PKCS#7, revision 2.0. */
        if (length < 8U || xx_data_get_u16(h + 4, 2, 0, false) != 0x200U || xx_data_get_u16(h + 6, 2, 0, false) != 2U) return false;
        aligned = ((uint64_t)length + 7U) & ~UINT64_C(7);
        if (!carrier_range(limit, (uint64_t)at, aligned)) return false;
        pad = (size_t)(aligned - length);
        if (pad && (!pm_read(f, at + length, padding, pad) || !carrier_zero(padding, pad))) return false;
        at += (int64_t)aligned;
    }
    *end = offset;
    *certificate = true;
    return at == limit;
}
static bool carrier_parse_layouts(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    static const char prologue[] =
        "\x00\x07"
        "Can&cel\x42"
        "PreSetup will prepare the temporary files needed for installation.\x34"
        "Setup needs to run on Win-32. Installation may fail";
    int64_t overlay, cab, cabend, physical = pm_available(f), limit = physical, at = -1;
    uint8_t h[128];
    unsigned count = 0;
    bool certificate = false, installus_pe = false;
    if (sp_pe_resource(f, s, pd)) return true;
    if (carrier_pe(f, &overlay, &cab, &cabend, pd)) {
        if (!sp_pe_payload_end(f, overlay, &limit, &certificate, pd)) return false;
        at = overlay;
        if (carrier_range(limit, (uint64_t)at, sizeof(h)) && pm_read(f, at, h, sizeof(h)) && !xx_rt_memcmp(h, prologue, sizeof(h))) {
            installus_pe = true;
            goto installus;
        }
        /* Some GP-Install stubs declare an unaligned SizeOfRawData for .rsrc;
         * the loader rounds it up to the 512-byte file alignment and the
         * first framed volume starts there, after zero padding. */
        if ((at & 511) && pm_read(f, at, h, 4) && (xx_data_get_u32(h, 4, 0, false) < 21 || !carrier_range(limit, at + 4, xx_data_get_u32(h, 4, 0, false)))) {
            int64_t aligned = (at + 511) & ~(int64_t)511;
            uint8_t gap[512 + 9];
            size_t skip = (size_t)(aligned - at);
            if (carrier_range(limit, (uint64_t)at, (uint64_t)skip + 9U) && pm_read(f, at, gap, skip + 9U) && carrier_zero(gap, skip) &&
                !xx_rt_memcmp(gap + skip + 4, "SPIS\x1a", 5))
                at = aligned;
        }
        while (at < limit) {
            uint32_t bytes;
            char name[48];
            if (certificate && limit - at <= 7 && pm_read(f, at, h, (size_t)(limit - at)) && carrier_zero(h, (size_t)(limit - at))) {
                at = limit;
                break;
            }
            if (carrier_stop(pd) || !carrier_range(limit, (uint64_t)at, 4U) || !pm_read(f, at, h, 4) || (bytes = xx_data_get_u32(h, 4, 0, false)) < 21 ||
                !carrier_range(limit, at + 4, bytes) || !sp_blob(f, at + 4, at + 4 + bytes, pd))
                return false;
            xx_rt_snprintf(name, sizeof(name), "payload-%u.spis", count++);
            if (!pm_add(f, s, name, at + 4, bytes)) return false;
            at += 4 + bytes;
            if (count > 4096) return false;
        }
        if (!count) return false;
        s->size = physical;
        return true;
    }
    if (!pm_read(f, 0, h, 64) || xx_rt_memcmp(h, "MZ", 2) || xx_data_get_u32(h + 60, 4, 0, false) < 64 || !pm_read(f, xx_data_get_u32(h + 60, 4, 0, false), h, 2) ||
        xx_rt_memcmp(h, "NE", 2))
        return false;
    {
        const size_t capacity = xx_get_file_buffer_size();
        const size_t n = limit > 1048576 ? 1048576U : (size_t)limit;
        uint8_t prefix[128]; /* KMP state for the format's complete prologue. */
        uint8_t *buffer = (uint8_t *)xx_mem_alloc(capacity);
        size_t position = 0U, matched = 0U, j, k = 0U;
        bool found = false, ok = buffer != NULL;
        prefix[0] = 0U;
        for (j = 1U; j < sizeof(prefix); ++j) {
            while (k && prologue[j] != prologue[k]) k = prefix[k - 1U];
            if (prologue[j] == prologue[k]) ++k;
            prefix[j] = (uint8_t)k;
        }
        /* Read the full former prefix even after a hit: read errors keep their
         * original meaning, while only actual staging follows capacity. */
        while (ok && position < n) {
            size_t amount = n - position, index;
            if (amount > capacity) amount = capacity;
            if (!pm_read(f, (int64_t)position, buffer, amount)) {
                ok = false;
                break;
            }
            for (index = 0U; index < amount && !found; ++index) {
                size_t absolute = position + index;
                char byte = (char)buffer[index];
                if (absolute < 64U) continue;
                if (carrier_stop(pd)) {
                    ok = false;
                    break;
                }
                while (matched && byte != prologue[matched]) matched = prefix[matched - 1U];
                if (byte == prologue[matched]) ++matched;
                if (matched == sizeof(prefix)) {
                    at = (int64_t)(absolute + 1U - sizeof(prefix));
                    found = true;
                }
            }
            position += amount;
        }
        if (buffer) xx_mem_free(buffer);
        if (!ok || !found) return false;
    }
installus: {
    unsigned i;
    uint64_t sizes[2] = {0, 0};
    unsigned blobs = 1;
    int64_t first;
    for (i = 0; i < 9; ++i) {
        if (!pm_read(f, at, h, 1) || !carrier_range(limit, at + 1, h[0])) return false;
        at += 1 + h[0];
    }
    if (!pm_read(f, at, h, 5)) return false;
    if (xx_rt_memcmp(h, "SPIS\x1a", 5)) {
        blobs = 2;
        for (i = 0; i < 2; ++i) {
            uint8_t digits[10];
            if (!pm_read(f, at, h, 1) || !h[0] || h[0] > 10 || !pm_read(f, at + 1, digits, h[0]) || !carrier_decimal((const char *)digits, h[0], &sizes[i])) return false;
            at += 1 + h[0];
        }
    } else {
        if (limit - at < 25) return false;
        sizes[0] = (uint64_t)(limit - at - 4);
    }
    first = at;
    if (sizes[0] > INT64_MAX - sizes[1] || !carrier_range(limit, first, sizes[0] + sizes[1] + 4) || (uint64_t)(limit - first) != sizes[0] + sizes[1] + 4) return false;
    for (i = 0; i < blobs; ++i) {
        char name[48];
        if (sizes[i] < 21) return false;
        if (blobs == 2 && !installus_pe) {
            if (!sp_installus_members(f, s, at, at + (int64_t)sizes[i], pd)) return false;
        } else {
            if (!sp_blob(f, at, at + (int64_t)sizes[i], pd)) return false;
            xx_rt_snprintf(name, sizeof(name), "payload-%u.spis", i);
            if (!pm_add(f, s, name, at, (int64_t)sizes[i])) return false;
        }
        at += (int64_t)sizes[i];
    }
    if (blobs == 2 && !installus_pe && !sp_installus_dedupe(s, pd)) return false;
}
    s->size = physical;
    return true;
}
/* ------------------------------------------------- additional carriers --- */

/* Members a failed layout attempt left behind are dropped before the next
 * layout is tried. */
static void sp_reset(pm_stream *s)
{
    size_t i;
    for (i = 0U; i < s->count; ++i) {
        if (s->items[i].memory) xx_mem_free(s->items[i].memory);
        if (s->items[i].free_context) s->items[i].free_context(s->items[i].context);
        xx_mem_free(s->items[i].display_name);
        pm_free_password(s->items[i].password);
    }
    s->count = 0U;
    s->index = 0U;
    s->size = 0;
}

/* Every leaf below the PE resource type "TCOMPRESS" is one complete SPIS
 * stream (TCompress's own resource carrier). The names are the resource
 * names; the streams are handed to the SPIS reader unchanged, which also
 * recovers the mask of flag-2 payloads. TCOMPRESS/SIDE keeps its older
 * dedicated path above. */
#define SP_TCOMPRESS_MAX_ENTRIES 64U

static bool sp_tcompress_resources(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t header[64], entry[40], raw_name[66];
    uint32_t pe, resource_rva, resource_size, section_rva = 0U, section_size = 0U, type, count, i;
    uint16_t sections, optional_size, optional_magic;
    int64_t section_file = -1, limit = pm_available(f);
    sp_resource_root root;

    if (carrier_stop(pd) || limit < 512 || !pm_read(f, 0, header, 64) || xx_rt_memcmp(header, "MZ", 2)) return false;
    pe = xx_data_get_u32(header + 60, 4, 0, false);
    if (pe < 64U || pe > 1048576U || !carrier_range(limit, pe, 24U) || !pm_read(f, pe, header, 24) || xx_rt_memcmp(header, "PE\0\0", 4)) return false;
    sections = xx_data_get_u16(header + 6, 2, 0, false);
    optional_size = xx_data_get_u16(header + 20, 2, 0, false);
    if (!sections || sections > 96U || optional_size < 128U || optional_size > 4096U || !carrier_range(limit, (uint64_t)pe + 24U, optional_size) ||
        !pm_read(f, (int64_t)pe + 24, header, 64))
        return false;
    optional_magic = xx_data_get_u16(header, 2, 0, false);
    if (optional_magic != 0x10bU && optional_magic != 0x20bU) return false;
    if (optional_size < (optional_magic == 0x10bU ? 120U : 136U)) return false;
    if (!pm_read(f, (int64_t)pe + 24 + (optional_magic == 0x10bU ? 96 : 112) + 16, header, 8)) return false;
    resource_rva = xx_data_get_u32(header, 4, 0, false);
    resource_size = xx_data_get_u32(header + 4, 4, 0, false);
    if (resource_size < 16U || resource_size > SP_RESOURCE_MAX_SIZE || !carrier_range(limit, (uint64_t)pe + 24U + optional_size, (uint64_t)sections * 40U)) return false;
    for (i = 0U; i < sections; ++i) {
        uint32_t rva, raw, bytes;
        if (carrier_stop(pd) || !pm_read(f, (int64_t)pe + 24 + optional_size + (int64_t)i * 40, entry, 40)) return false;
        rva = xx_data_get_u32(entry + 12, 4, 0, false);
        bytes = xx_data_get_u32(entry + 16, 4, 0, false);
        raw = xx_data_get_u32(entry + 20, 4, 0, false);
        if (resource_rva < rva || resource_rva - rva > bytes || resource_size > bytes - (resource_rva - rva)) continue;
        if (section_file >= 0 || !carrier_range(limit, raw, bytes)) return false;
        section_file = raw;
        section_rva = rva;
        section_size = bytes;
    }
    if (section_file < 0) return false;
    root.file_offset = section_file + (resource_rva - section_rva);
    root.byte_count = resource_size;
    if (!sp_resource_child(f, &root, 0U, "TCOMPRESS", true, &type)) return false;
    if (!sp_resource_span(&root, type, 16U) || !pm_read(f, root.file_offset + type, header, 16)) return false;
    count = (uint32_t)xx_data_get_u16(header + 12, 2, 0, false) + xx_data_get_u16(header + 14, 2, 0, false);
    if (count == 0U || count > SP_TCOMPRESS_MAX_ENTRIES || !sp_resource_span(&root, type + 16U, count * 8U)) return false;
    for (i = 0U; i < count; ++i) {
        uint32_t name, value, leaf_size, length, k;
        int64_t leaf_at;
        char label[48];
        if (carrier_stop(pd) || !pm_read(f, root.file_offset + type + 16U + i * 8U, entry, 8)) return false;
        name = xx_data_get_u32(entry, 4, 0, false);
        value = xx_data_get_u32(entry + 4, 4, 0, false);
        if (!(name & UINT32_C(0x80000000)) || !(value & UINT32_C(0x80000000))) return false;
        name &= UINT32_C(0x7fffffff);
        if (!sp_resource_span(&root, name, 2U) || !pm_read(f, root.file_offset + name, raw_name, 2)) return false;
        length = xx_data_get_u16(raw_name, 2, 0, false);
        if (length == 0U || length > 32U || !sp_resource_span(&root, name + 2U, length * 2U) || !pm_read(f, root.file_offset + name + 2U, raw_name, length * 2U)) return false;
        for (k = 0U; k < length; ++k) {
            uint8_t c = raw_name[k * 2U];
            if (raw_name[k * 2U + 1U] != 0U || !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
            label[k] = (char)c;
        }
        xx_rt_memcpy(label + length, ".spis", 6U);
        if (!sp_resource_leaf(f, &root, value & UINT32_C(0x7fffffff), section_rva, section_file, section_size, &leaf_at, &leaf_size) ||
            !sp_blob(f, leaf_at, leaf_at + (int64_t)leaf_size, pd) || !pm_add(f, s, label, leaf_at, (int64_t)leaf_size))
            return false;
    }
    s->size = limit;
    return true;
}

/* A PE whose overlay is exactly one SPIS archive, with no length prefix
 * (seen on a NeoBook CD-creator setup). */
static bool sp_overlay_archive(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t overlay, cab, cabend, physical = pm_available(f), limit = physical;
    bool certificate = false;
    uint8_t magic[13];
    if (!carrier_pe(f, &overlay, &cab, &cabend, pd) || !sp_pe_payload_end(f, overlay, &limit, &certificate, pd)) return false;
    /* Only the directory type: its record chain has to end exactly at the
     * overlay end, which a single-payload stream cannot prove. */
    if (overlay < 64 || limit - overlay < 21 + 25 || !pm_read(f, overlay, magic, 13) || xx_rt_memcmp(magic, "SPIS\x1a", 5) || magic[12] != 1U ||
        !sp_blob(f, overlay, limit, pd))
        return false;
    if (!pm_add(f, s, "payload-0.spis", overlay, limit - overlay)) return false;
    s->size = physical;
    return true;
}

/* NeoBook publication (16- and 32-bit runtimes). The file ends with
 *
 *   u32 directory offset, magic EF 51 2A 01
 *
 * and the directory is: u32 count, then one record per file. Files lie
 * back to back from the first record's offset up to the directory, each
 * either raw or one type-0 SPIS stream.
 *
 *   32-bit: u32 len, name, u32 offset, u32 size, u32 ?, u32 len, title,
 *           u32 len, text, T bytes of flags (T = 2 or 3 by version)
 *   16-bit: u16 len, name, u32 offset, u32 size, G bytes (16), u16 len,
 *           string, u16 len, string
 *
 * Names (32-bit: all three strings) are XORed with a running key
 * 0x7F + (n mod 129), n counting the obfuscated bytes so far. T and G are
 * not stored; the one value for which all records chain exactly from the
 * first offset to the directory offset is used. */
#define SP_NB_MAX_DIRECTORY (8U * 1024U * 1024U)
#define SP_NB_MAX_FILES 4096U
#define SP_NB_MAX_NAME 512U
#define SP_NB_MAX_PACKED (64U * 1024U * 1024U)

typedef struct sp_nb_entry {
    uint32_t name_at, name_size, key_at, offset, size;
} sp_nb_entry;

/* Walks @count records of one layout; fills @entries when not NULL. */
static bool sp_nb_walk(const uint8_t *d, size_t n, uint32_t count, bool wide, unsigned extra, uint32_t directory, sp_nb_entry *entries, xx_pd_struct *pd)
{
    size_t p = 4U;
    uint64_t expected = 0U;
    uint32_t key_at = 0U, r;
    unsigned k;
    for (r = 0U; r < count; ++r) {
        uint32_t length, offset, size;
        if (carrier_stop(pd)) return false;
        if (wide) {
            if (n - p < 4U) return false;
            length = xx_data_get_u32(d + p, 4, 0, false);
            p += 4U;
        } else {
            if (n - p < 2U) return false;
            length = xx_data_get_u16(d + p, 2, 0, false);
            p += 2U;
        }
        if (length == 0U || length > SP_NB_MAX_NAME || n - p < (size_t)length + 8U) return false;
        offset = xx_data_get_u32(d + p + length, 4, 0, false);
        size = xx_data_get_u32(d + p + length + 4U, 4, 0, false);
        if (offset < 64U || offset > directory || size > directory - offset || (r && offset != expected)) return false;
        expected = (uint64_t)offset + size;
        if (entries) {
            entries[r].name_at = (uint32_t)p;
            entries[r].name_size = length;
            entries[r].key_at = key_at;
            entries[r].offset = offset;
            entries[r].size = size;
        }
        key_at += length;
        p += (size_t)length + 8U;
        if (wide) {
            if (n - p < 4U) return false;
            p += 4U;
            for (k = 0U; k < 2U; ++k) {
                if (n - p < 4U) return false;
                length = xx_data_get_u32(d + p, 4, 0, false);
                p += 4U;
                if (length > 65536U || n - p < length) return false;
                key_at += length;
                p += length;
            }
            if (n - p < extra) return false;
            p += extra;
        } else {
            if (n - p < extra) return false;
            p += extra;
            for (k = 0U; k < 2U; ++k) {
                if (n - p < 2U) return false;
                length = xx_data_get_u16(d + p, 2, 0, false);
                p += 2U;
                if (n - p < length) return false;
                p += length;
            }
        }
    }
    return expected == directory;
}

static bool sp_rle_decode(const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *written)
{
    size_t at = 0U, o = 0U;
    uint8_t last = 0U;
    while (at < n) {
        uint8_t value = in[at++];
        if (value == 0x94U) {
            if (at >= n) return false;
            value = in[at++];
            if (value >= 2U) {
                size_t repeat = (size_t)value - 1U;
                if (repeat > cap - o) return false;
                while (repeat--) out[o++] = last;
            } else if (value == 0U) {
                if (o == cap) return false;
                out[o++] = 0x94U;
            }
            last = 0x94U;
        } else {
            if (o == cap) return false;
            out[o++] = last = value;
        }
    }
    *written = o;
    return true;
}

/* 1..4 = NON, RLE, LZH, LH5; 0 = not a type-0 unmasked stream this path decodes. */
static unsigned sp_nb_stream_method(const uint8_t *h, uint32_t size, uint32_t *raw_size)
{
    unsigned method;
    if (size < 21U || xx_rt_memcmp(h, "SPIS\x1a", 5) || h[12] != 0U || xx_data_get_u32(h + 17, 4, 0, false) != 0U) return 0U;
    if (!xx_rt_memcmp(h + 5, "NON", 3)) method = 1U;
    else if (!xx_rt_memcmp(h + 5, "RLE", 3)) method = 2U;
    else if (!xx_rt_memcmp(h + 5, "LZH", 3)) method = 3U;
    else if (!xx_rt_memcmp(h + 5, "LH5", 3)) method = 4U;
    else return 0U;
    *raw_size = xx_data_get_u32(h + 8, 4, 0, false);
    if (*raw_size > SP_RESOURCE_MAX_PLAIN || size > SP_NB_MAX_PACKED || (method == 1U && *raw_size != size - 21U) || (!*raw_size && size != 21U)) return 0U;
    return method;
}

static bool sp_nb_read_all(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    uint8_t *packed = NULL, *plain = NULL;
    const uint8_t *data;
    const xx_var *limit;
    size_t n, got = 0U, at = 0U, i;
    uint32_t raw_size = 0U, stored, sum = 0U;
    unsigned method;
    bool ok = false;
    if (carrier_stop(pd) || m->size < 0 || m->packed_size < 21 || (uint64_t)m->size > SP_RESOURCE_MAX_PLAIN || (uint64_t)m->packed_size > SP_NB_MAX_PACKED) return false;
    limit = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    if (limit && (uint64_t)m->size + (uint64_t)m->packed_size > xx_var_get_u64(limit)) return false;
    packed = (uint8_t *)xx_mem_alloc((size_t)m->packed_size);
    plain = (uint8_t *)xx_mem_alloc(m->size ? (size_t)m->size : 1U);
    if (!packed || !plain || !pm_read(f, m->offset - f->base_address, packed, (size_t)m->packed_size)) goto done;
    method = sp_nb_stream_method(packed, (uint32_t)m->packed_size, &raw_size);
    if (!method || (int64_t)raw_size != m->size) goto done;
    data = packed + 21;
    n = (size_t)m->packed_size - 21U;
    stored = xx_data_get_u32(packed + 13, 4, 0, false);
    if (raw_size) {
        if (method == 1U) {
            xx_rt_memcpy(plain, data, n);
            got = n;
        } else if (method == 2U) {
            if (!sp_rle_decode(data, n, plain, raw_size, &got)) goto done;
        } else if (method == 3U) {
            if (!xx_lzh1_decode_memory(data, n, plain, raw_size, &got)) goto done;
        } else if (!xx_lzh5_decode_memory(data, n, plain, raw_size, 5, &got)) {
            goto done;
        }
    }
    if (got != raw_size || carrier_stop(pd)) goto done;
    for (i = 0U; i < got; ++i) sum += plain[i];
    /* Stored streams may leave the additive checksum zero; every other
     * stream must match it. */
    if (!(method == 1U && stored == 0U) && sum != stored) goto done;
    ok = true;
    while (out && at < got) {
        size_t take = got - at;
        ssize_t amount;
        if (take > 65536U) take = 65536U;
        if (carrier_stop(pd)) {
            ok = false;
            break;
        }
        amount = xx_io_write(out, plain + at, take);
        if (amount <= 0 || (size_t)amount > take) {
            ok = false;
            break;
        }
        at += (size_t)amount;
    }
done:
    xx_mem_free(packed);
    xx_mem_free(plain);
    return ok;
}

static bool sp_nb_same_name(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b) {
        unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
    }
    return !*a && !*b;
}

/* "c:\dir\file.ext" -> "dir/file.ext". false = not a publishable path. */
static bool sp_nb_path(const uint8_t *raw, size_t n, uint32_t key_at, char *out, size_t cap)
{
    size_t i, at = 0U, component = 0U;
    if (n + 1U > cap) return false;
    for (i = 0U; i < n; ++i) {
        uint8_t c = (uint8_t)(raw[i] ^ (uint8_t)(0x7fU + (key_at + i) % 129U));
        if (c == '\\') c = '/';
        if (c < 0x20U || c > 0x7eU || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*') return false;
        out[at++] = (char)c;
    }
    out[at] = 0;
    /* Drop the drive and any leading separators. */
    i = 0U;
    if (at >= 2U && out[1] == ':') i = 2U;
    while (out[i] == '/') ++i;
    if (!out[i]) return false;
    xx_rt_memmove(out, out + i, at - i + 1U);
    at -= i;
    for (i = 0U; i <= at; ++i) {
        if (out[i] == '/' || !out[i]) {
            if (component == 0U || out[i - 1U] == '.' || out[i - 1U] == ' ') return false;
            component = 0U;
        } else {
            if (out[i] == ':') return false;
            ++component;
        }
    }
    return true;
}

static bool sp_neobook(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t limit = pm_available(f);
    uint8_t tail[8], header[21];
    uint8_t *directory = NULL;
    sp_nb_entry *entries = NULL;
    uint32_t at, count, r;
    size_t n;
    unsigned extra = 0U;
    bool wide = false, found = false, ok = false;
    if (carrier_stop(pd) || limit < 128 || limit > (int64_t)UINT32_MAX || !pm_read(f, 0, header, 2) || xx_rt_memcmp(header, "MZ", 2) || !pm_read(f, limit - 8, tail, 8) ||
        xx_rt_memcmp(tail + 4, "\xef\x51\x2a\x01", 4))
        return false;
    at = xx_data_get_u32(tail, 4, 0, false);
    if (at < 64U || (int64_t)at > limit - 12 || (uint64_t)(limit - 8 - (int64_t)at) > SP_NB_MAX_DIRECTORY) return false;
    n = (size_t)(limit - 8 - (int64_t)at);
    directory = (uint8_t *)xx_mem_alloc(n);
    if (!directory || !pm_read(f, at, directory, n)) goto done;
    count = xx_data_get_u32(directory, 4, 0, false);
    if (count == 0U || count > SP_NB_MAX_FILES) goto done;
    for (extra = 0U; extra <= 8U && !found; ++extra) {
        if (sp_nb_walk(directory, n, count, true, extra, at, NULL, pd)) {
            wide = true;
            found = true;
            break;
        }
    }
    for (extra = found ? extra : 0U; extra <= 32U && !found; ++extra) {
        if (sp_nb_walk(directory, n, count, false, extra, at, NULL, pd)) {
            found = true;
            break;
        }
    }
    if (!found || carrier_stop(pd)) goto done;
    entries = (sp_nb_entry *)xx_mem_alloc((size_t)count * sizeof(*entries));
    if (!entries || !sp_nb_walk(directory, n, count, wide, extra, at, entries, pd)) goto done;
    for (r = 0U; r < count; ++r) {
        const sp_nb_entry *e = &entries[r];
        char path[SP_NB_MAX_NAME + 16U], fallback[32];
        const char *leaf;
        pm_member *m;
        uint32_t raw_size = 0U;
        unsigned method = 0U;
        bool named, masked = false;
        size_t i, length;
        if (carrier_stop(pd)) goto done;
        named = sp_nb_path(directory + e->name_at, e->name_size, e->key_at, path, SP_NB_MAX_NAME + 1U);
        for (i = 0U; named && i < s->count; ++i) {
            if (s->items[i].display_name && sp_nb_same_name(s->items[i].display_name, path)) named = false;
        }
        if (!named) {
            xx_rt_snprintf(fallback, sizeof(fallback), "member-%04u.bin", (unsigned)r);
            xx_rt_memcpy(path, fallback, xx_rt_strlen(fallback) + 1U);
        }
        if (e->size >= 21U) {
            if (!pm_read(f, e->offset, header, 21)) goto done;
            method = sp_nb_stream_method(header, e->size, &raw_size);
            masked = !method && !xx_rt_memcmp(header, "SPIS\x1a", 5);
        }
        /* A stream this path does not decode (masked, directory type) is
         * published as it is, named so the SPIS reader can take it. */
        length = xx_rt_strlen(path);
        if (masked) xx_rt_memcpy(path + length, ".spis", 6U);
        leaf = path;
        for (i = 0U; path[i]; ++i) {
            if (path[i] == '/') leaf = path + i + 1U;
        }
        if (!pm_add(f, s, leaf, e->offset, e->size)) goto done;
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup(path);
        if (!m->display_name) goto done;
        if (method) {
            m->size = raw_size;
            m->compression_method = (uint16_t)(method - 1U);
            m->read_all = sp_nb_read_all;
        }
    }
    s->size = limit;
    ok = true;
done:
    xx_mem_free(entries);
    xx_mem_free(directory);
    return ok;
}

static bool carrier_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    if (carrier_parse_layouts(f, s, pd)) return true;
    if (carrier_stop(pd)) return false;
    sp_reset(s);
    if (sp_tcompress_resources(f, s, pd)) return true;
    if (carrier_stop(pd)) return false;
    sp_reset(s);
    if (sp_neobook(f, s, pd)) return true;
    if (carrier_stop(pd)) return false;
    sp_reset(s);
    return sp_overlay_archive(f, s, pd);
}
static bool sp_member_extents(pm_stream *s, xx_pd_struct *pd)
{
    carrier_extent *ranges;
    size_t i, count = 0U;
    bool valid;
    if (s->count < 2U) return true;
    ranges = (carrier_extent *)xx_mem_alloc(s->count * sizeof(*ranges));
    if (!ranges) return false;
    for (i = 0U; i < s->count; ++i) {
        const pm_member *item = &s->items[i];
        if (item->packed_size < 0 || item->offset < 0 || item->offset > INT64_MAX - item->packed_size) {
            xx_mem_free(ranges);
            return false;
        }
        if (item->packed_size) {
            ranges[count].lo = item->offset;
            ranges[count++].hi = item->offset + item->packed_size;
        }
    }
    valid = carrier_extents(ranges, count, pd);
    xx_mem_free(ranges);
    return valid;
}
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    return carrier_parse(f, s, pd) && sp_member_extents(s, pd);
}

/* PE GP-Install overlays contain several independently framed SPIS volumes.
 * Each view has its own EOF; the native reader must never see the following
 * volume or the four-byte length prefix between volumes. Views borrow the
 * original device and seek before every read, so interleaved readers cannot
 * accidentally consume one another's cursor. */
#define SP_DIRECT_MAX_VOLUMES 128U
#define SP_DIRECT_MAX_BYTES (256U * 1024U * 1024U)
#define SP_DIRECT_MAX_RECORDS 100000U

typedef struct sp_view {
    xx_io_device device;
    xx_io_device *source;
    int64_t begin;
    int64_t length;
    int64_t position;
} sp_view;

typedef struct sp_inner {
    sp_view view;
    xx_spis archive;
    uint64_t records;
    bool initialized;
} sp_inner;

typedef struct sp_direct {
    sp_inner *volumes;
    size_t count;
    uint64_t records;
    int64_t format_size;
} sp_direct;

typedef struct sp_direct_records {
    xx_archive_record_state base;
    xx_archive_record_state *active;
    size_t volume;
} sp_direct_records;

static ssize_t sp_view_read(xx_io_device *device, void *buffer, size_t size)
{
    sp_view *view = (sp_view *)device->priv;
    ssize_t received;
    if (!view || (!buffer && size) || view->position > view->length) return -1;
    if (size > (size_t)(view->length - view->position)) size = (size_t)(view->length - view->position);
    if (size > 65536U) size = 65536U;
    if (!size) return 0;
    if (xx_io_seek64(view->source, view->begin + view->position, SEEK_SET) != 0) return -1;
    received = xx_io_read(view->source, buffer, size);
    if (received < 0 || (size_t)received > size) return -1;
    view->position += received;
    return received;
}

static int sp_view_seek64(xx_io_device *device, int64_t offset, int whence)
{
    sp_view *view = (sp_view *)device->priv;
    int64_t base;
    if (!view) return -1;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = view->position;
    else if (whence == SEEK_END) base = view->length;
    else return -1;
    if (offset < -base || offset > view->length - base) return -1;
    view->position = base + offset;
    return 0;
}

static int sp_view_seek(xx_io_device *device, long offset, int whence)
{
    return sp_view_seek64(device, (int64_t)offset, whence);
}

static int64_t sp_view_tell(xx_io_device *device)
{
    sp_view *view = (sp_view *)device->priv;
    return view ? view->position : -1;
}

static int64_t sp_view_size(xx_io_device *device)
{
    sp_view *view = (sp_view *)device->priv;
    return view ? view->length : -1;
}

static void sp_view_init(sp_view *view, xx_io_device *source, int64_t begin, int64_t length)
{
    xx_mem_zero(view, sizeof(*view));
    view->source = source;
    view->begin = begin;
    view->length = length;
    view->device.priv = view;
    view->device.read = sp_view_read;
    view->device.seek = sp_view_seek;
    view->device.seek64 = sp_view_seek64;
    view->device.tell = sp_view_tell;
    view->device.total_size = sp_view_size;
}

static void sp_direct_free(sp_direct *direct)
{
    size_t i;
    if (!direct) return;
    for (i = 0; i < direct->count; ++i)
        if (direct->volumes[i].initialized) xx_spis_destroy(&direct->volumes[i].archive);
    xx_mem_free(direct->volumes);
    xx_mem_free(direct);
}

static bool spis_ensure_inner(xx_sfx_spis *reader, xx_pd_struct *pd)
{
    Abstractformat *outer = &reader->format;
    pm_stream *carrier;
    sp_direct *direct = NULL;
    size_t i;
    uint64_t bytes = 0U;
    bool valid = false;

    if (reader->checked_inner) return reader->inner_state != NULL;
    reader->checked_inner = true;
    carrier = pm_open(outer, pd);
    if (!carrier) return false;
    if (!carrier->count || carrier->count > SP_DIRECT_MAX_VOLUMES || carrier->size <= 0 || carrier->size > pm_available(outer)) goto done;
    direct = (sp_direct *)xx_mem_calloc(1, sizeof(*direct));
    if (!direct) goto done;
    direct->volumes = (sp_inner *)xx_mem_calloc(carrier->count, sizeof(*direct->volumes));
    if (!direct->volumes) goto done;
    direct->count = carrier->count;
    direct->format_size = carrier->size;
    for (i = 0; i < carrier->count; ++i) {
        const pm_member *payload = &carrier->items[i];
        sp_inner *inner = &direct->volumes[i];
        xx_archive_record_state *state;
        const xx_archive_record *record;
        uint64_t count = 0U;
        size_t name_length = xx_rt_strlen(payload->name);

        /* Resource BMPs and already-decoded InstallUs members stay in the
         * existing carrier view. Only actual numbered SPIS blobs delegate. */
        if (payload->memory || name_length < 5U || xx_rt_memcmp(payload->name + name_length - 5U, ".spis", 5U) || payload->size < 21 ||
            payload->offset < outer->base_address || payload->offset > INT64_MAX - payload->size || payload->offset + payload->size > xx_io_size(outer->device) ||
            (uint64_t)payload->size > SP_DIRECT_MAX_BYTES - bytes)
            goto done;
        bytes += (uint64_t)payload->size;
        sp_view_init(&inner->view, outer->device, payload->offset, payload->size);
        xx_spis_init(&inner->archive, &inner->view.device, 0);
        inner->initialized = true;
        if (!xx_spis_handle_base_info(&inner->archive.format, pd) || inner->archive.format.format_size != payload->size ||
            !inner->archive.format.number_of_archive_records || inner->archive.format.number_of_archive_records > SP_DIRECT_MAX_RECORDS - direct->records)
            goto done;
        state = xx_spis_create_archive_records_reading(&inner->archive.format, NULL, pd);
        if (!state) goto done;
        valid = true;
        while ((record = xx_spis_get_current_archive_record(&inner->archive.format, state)) != NULL) {
            if (carrier_stop(pd) || ++count > SP_DIRECT_MAX_RECORDS || record->compressed_size < 0 || record->data_offset < 0 || record->data_offset > payload->size ||
                record->compressed_size > payload->size - record->data_offset) {
                valid = false;
                break;
            }
            if (!xx_spis_archive_record_move_to_next(&inner->archive.format, state, pd)) break;
        }
        xx_spis_free_archive_records_reading(&inner->archive.format, state);
        if (!valid || count != inner->archive.format.number_of_archive_records) goto done;
        inner->records = count;
        direct->records += count;
    }
    reader->inner_state = direct;
    direct = NULL;
done:
    sp_direct_free(direct);
    pm_free_stream(carrier);
    return reader->inner_state != NULL;
}

static int64_t spis_size(Abstractformat *f, xx_pd_struct *pd)
{
    return xx_sfx_spis_handle_base_info(f, pd) ? f->format_size : -1;
}

static uint64_t spis_count(Abstractformat *f, xx_pd_struct *pd)
{
    return xx_sfx_spis_handle_base_info(f, pd) ? f->number_of_archive_records : 0;
}

/* Publish offsets in the original executable's address space even though the
 * decoder itself reads from a bounded zero-based view. */
static bool spis_publish_record(sp_direct_records *records, sp_direct *direct)
{
    sp_inner *inner = &direct->volumes[records->volume];
    const xx_archive_record *source = xx_spis_get_current_archive_record(&inner->archive.format, records->active);
    xx_archive_record *target = &records->base.current_record;
    size_t i;
    if (!source) return false;
    if ((source->header_offset >= 0 && source->header_offset > inner->view.length) || (source->data_offset >= 0 && source->data_offset > inner->view.length))
        return false;
    xx_archive_record_cleanup(target);
    xx_archive_record_init(target);
    target->header_offset = source->header_offset < 0 ? source->header_offset : inner->view.begin + source->header_offset;
    target->header_size = source->header_size;
    target->data_offset = source->data_offset < 0 ? source->data_offset : inner->view.begin + source->data_offset;
    target->compressed_size = source->compressed_size;
    for (i = 0; i < source->list_meta.count; ++i) {
        const xx_meta *item = (const xx_meta *)xx_list_at(&source->list_meta, i);
        xx_meta copy;
        if (!item) continue;
        xx_meta_init(&copy, item->meta_id);
        if (!xx_var_copy(&copy.var, &item->var) || !xx_list_append(&target->list_meta, &copy)) {
            xx_meta_cleanup(&copy);
            xx_archive_record_cleanup(target);
            xx_archive_record_init(target);
            return false;
        }
    }
    return true;
}

static xx_archive_record_state *spis_records(Abstractformat *f, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_sfx_spis *reader = (xx_sfx_spis *)f;
    sp_direct *direct;
    sp_direct_records *records;
    size_t i;
    if (!spis_ensure_inner(reader, pd)) return pm_create_records(f, options, pd);
    direct = (sp_direct *)reader->inner_state;
    records = (sp_direct_records *)xx_mem_alloc(sizeof(*records));
    if (!records) return NULL;
    xx_archive_record_state_init(&records->base, f);
    records->active = NULL;
    records->volume = 0U;
    records->base.total_records = (int64_t)direct->records;
    for (i = 0; options && i < options->count; ++i) {
        const xx_meta *option = (const xx_meta *)xx_list_at(options, i);
        xx_meta copy;
        if (!option) continue;
        xx_meta_init(&copy, option->meta_id);
        if (!xx_var_copy(&copy.var, &option->var) || !xx_list_append(&records->base.options, &copy)) {
            xx_meta_cleanup(&copy);
            xx_archive_record_state_free(&records->base);
            return NULL;
        }
    }
    records->active = xx_spis_create_archive_records_reading(&direct->volumes[0].archive.format, &records->base.options, pd);
    if (!records->active) {
        xx_archive_record_state_free(&records->base);
        return NULL;
    }
    records->base.current_index = 0;
    records->base.has_record = spis_publish_record(records, direct);
    if (!records->base.has_record) {
        xx_spis_free_archive_records_reading(&direct->volumes[0].archive.format, records->active);
        xx_archive_record_state_free(&records->base);
        return NULL;
    }
    return &records->base;
}

static const xx_archive_record *spis_current(Abstractformat *f, xx_archive_record_state *state)
{
    xx_sfx_spis *reader = (xx_sfx_spis *)f;
    sp_direct_records *records = (sp_direct_records *)state;
    sp_direct *direct = (sp_direct *)reader->inner_state;
    if (!direct) return pm_current(f, state);
    if (!state || state->format != f || !state->has_record || !records->active) return NULL;
    return &state->current_record;
}

static bool spis_next(Abstractformat *f, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_sfx_spis *reader = (xx_sfx_spis *)f;
    sp_direct *direct = (sp_direct *)reader->inner_state;
    sp_direct_records *records = (sp_direct_records *)state;
    sp_inner *inner;
    if (!direct) return pm_next(f, state, pd);
    if (!state || state->format != f || !state->has_record || !records->active || carrier_stop(pd)) return false;
    inner = &direct->volumes[records->volume];
    if (xx_spis_archive_record_move_to_next(&inner->archive.format, records->active, pd)) {
        ++state->current_index;
        state->has_record = spis_publish_record(records, direct);
        return state->has_record;
    }
    if ((uint64_t)(records->active->current_index + 1) < inner->records) {
        state->has_record = false;
        return false;
    }
    xx_spis_free_archive_records_reading(&inner->archive.format, records->active);
    records->active = NULL;
    if (++records->volume >= direct->count) {
        state->has_record = false;
        xx_archive_record_cleanup(&state->current_record);
        xx_archive_record_init(&state->current_record);
        return false;
    }
    inner = &direct->volumes[records->volume];
    records->active = xx_spis_create_archive_records_reading(&inner->archive.format, &state->options, pd);
    state->has_record = records->active != NULL && spis_publish_record(records, direct);
    if (state->has_record) ++state->current_index;
    return state->has_record;
}

static bool spis_unpack(Abstractformat *f, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_sfx_spis *reader = (xx_sfx_spis *)f;
    sp_direct *direct = (sp_direct *)reader->inner_state;
    sp_direct_records *records = (sp_direct_records *)state;
    if (!direct) return pm_unpack(f, state, pd);
    if (!state || state->format != f || !state->has_record || !records->active) return false;
    return xx_spis_unpack_current_archive_record(&direct->volumes[records->volume].archive.format, records->active, pd);
}

static void spis_free_records(Abstractformat *f, xx_archive_record_state *state)
{
    xx_sfx_spis *reader = (xx_sfx_spis *)f;
    sp_direct *direct = (sp_direct *)reader->inner_state;
    sp_direct_records *records = (sp_direct_records *)state;
    if (!direct) {
        pm_free_records(f, state);
        return;
    }
    if (!records) return;
    if (records->active) xx_spis_free_archive_records_reading(&direct->volumes[records->volume].archive.format, records->active);
    xx_archive_record_state_free(&records->base);
}

void xx_sfx_spis_init(xx_sfx_spis *r, xx_io_device *d, int64_t b)
{
    Abstractformat *f;
    if (!r) return;
    xx_mem_zero(r, sizeof(*r));
    f = &r->format;
    pm_init(f, d, b, XX_FILE_TYPE_SFX_SPIS, "exe");
    f->check_is_valid = xx_sfx_spis_check_is_valid;
    f->handle_base_info = xx_sfx_spis_handle_base_info;
    f->get_format_size = spis_size;
    f->get_number_of_archive_records = spis_count;
    f->create_archive_records_reading = spis_records;
    f->get_current_archive_record = spis_current;
    f->archive_record_move_to_next = spis_next;
    f->unpack_current_archive_record = spis_unpack;
    f->free_archive_records_reading = spis_free_records;
}
xx_sfx_spis *xx_sfx_spis_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_sfx_spis, r, xx_sfx_spis_init, d, b)
void xx_sfx_spis_destroy(xx_sfx_spis *r)
{
    if (r) {
        sp_direct_free((sp_direct *)r->inner_state);
        xx_format_cleanup_extra_parameters(&r->format);
    }
}
void xx_sfx_spis_free(xx_sfx_spis *r)
XX_ARCHIVE_FREE_BODY(r, xx_sfx_spis_destroy)
bool xx_sfx_spis_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return f && (spis_ensure_inner((xx_sfx_spis *)f, pd) || pm_valid(f, pd));
}
bool xx_sfx_spis_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    xx_sfx_spis *reader = (xx_sfx_spis *)f;
    sp_direct *direct;
    int64_t end;
    if (!f) return false;
    if (!spis_ensure_inner(reader, pd)) return pm_handle(f, pd);
    direct = (sp_direct *)reader->inner_state;
    f->format_size = direct->format_size;
    f->number_of_archive_records = direct->records;
    end = f->base_address + direct->format_size;
    f->overlay_size = xx_io_size(f->device) - end;
    f->overlay_offset = f->overlay_size > 0 ? end : -1;
    f->is_valid = true;
    f->base_info_handled = true;
    return true;
}
