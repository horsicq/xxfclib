/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Native f2ko Bat To Exe format with seed-derived resource identifiers.
 * https://github.com/bahlaivlad/bat2exe-unpack/blob/master/docs/format.md
 */
#include "xxfclib/formats/executable/bat_to_exe/xx_bat_to_exe.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../common/xx_pe_resource_walk.h"
#include "xxfclib/algo/md5/xx_md5.h"

#define BAT_MAX_FILE (64U * 1024U * 1024U)
#define BAT_SEED_OFFSET 0x30eU
#define BAT_LEGACY_MAX_DATA (1024U * 1024U)

typedef struct bat_blob {
    int64_t at;
    uint32_t size;
} bat_blob;

enum {BAT_BODY, BAT_NAME, BAT_OPTIONS, BAT_PASSWORD, BAT_RESOURCES};

typedef struct bat_resources {
    char hashes[BAT_RESOURCES][33];
    bat_blob blobs[BAT_RESOURCES];
} bat_resources;

static bool bat_match_resource(Abstractformat *f, pm_stream *s, const rw_leaf_info *leaf, void *context, xx_pd_struct *pd)
{
    bat_resources *resources = (bat_resources *)context;
    unsigned i;
    (void)f;
    (void)s;
    (void)pd;
    if (leaf->type_id != 10U || !leaf->name) return true;
    for (i = 0; i < BAT_RESOURCES; ++i) {
        if (xx_rt_strcmp(resources->hashes[i], leaf->name) != 0) continue;
        if (resources->blobs[i].size) return false;
        resources->blobs[i].at = leaf->at;
        resources->blobs[i].size = leaf->bytes;
        break;
    }
    return true;
}

static void bat_hex(const uint8_t digest[16], char hex[33], const char *alphabet)
{
    unsigned i;
    for (i = 0; i < 16U; ++i) {
        hex[2U * i] = alphabet[digest[i] >> 4U];
        hex[2U * i + 1U] = alphabet[digest[i] & 15U];
    }
    hex[32] = 0;
}

static const xx_sfx_resource_section *bat_find_data(Abstractformat *f, const rw_walk *w, uint32_t *pe_at, uint16_t *machine)
{
    uint8_t row[40], dos[64], coff[24];
    uint32_t pe;
    int64_t table;
    unsigned i, section = w->count;
    if (!pm_read(f, 0, dos, sizeof(dos))) return NULL;
    pe = xx_data_get_le32(dos + 60U);
    if (!pm_read(f, pe, coff, sizeof(coff))) return NULL;
    table = (int64_t)pe + 24 + xx_data_get_le16(coff + 20U);
    for (i = 0; i < w->count; ++i) {
        if (!pm_read(f, table + (int64_t)i * 40, row, sizeof(row))) return NULL;
        if (xx_rt_memcmp(row, ".data\0\0", 8U) != 0) continue;
        if (section != w->count) return NULL;
        section = i;
    }
    *pe_at = pe;
    *machine = xx_data_get_le16(coff + 4U);
    return section == w->count ? NULL : &w->sections[section];
}

static bool bat_resource_ids(Abstractformat *f, const xx_sfx_resource_section *data, char key[33], bat_resources *resources)
{
    static const char roles[] = "BNOP";
    uint8_t seed[20], digest[16];
    char input[33];
    unsigned i;
    if (data->raw_size < BAT_SEED_OFFSET + sizeof(seed) || !pm_read(f, (int64_t)data->raw + BAT_SEED_OFFSET, seed, sizeof(seed)) ||
        !xx_md5_memory(seed, sizeof(seed), digest)) return false;
    bat_hex(digest, key, "0123456789abcdef");
    xx_rt_memcpy(input, key, 32U);
    for (i = 0; i < BAT_RESOURCES; ++i) {
        input[32] = roles[i];
        if (!xx_md5_memory(input, sizeof(input), digest)) return false;
        bat_hex(digest, resources->hashes[i], "0123456789ABCDEF");
    }
    return true;
}

static bool bat_decode_transport(Abstractformat *f, bat_blob blob, const char key[33], bool negate, uint8_t *bytes, xx_pd_struct *pd)
{
    uint8_t state[256];
    unsigned i, a = 0, b = 0;
    uint32_t at;
    if (!pm_read(f, blob.at, bytes, blob.size)) return false;
    for (i = 0; i < 256U; ++i) state[i] = (uint8_t)i;
    for (i = 0; i < 256U; ++i) {
        uint8_t temp = state[i];
        b = (b + temp + (unsigned char)key[i % 32U]) & 255U;
        state[i] = state[b];
        state[b] = temp;
    }
    b = 0;
    for (at = 0; at < blob.size; ++at) {
        uint8_t temp;
        if (!(at & 0x3fffU) && carrier_stop(pd)) return false;
        a = (a + 1U) & 255U;
        temp = state[a];
        b = (b + temp) & 255U;
        state[a] = state[b];
        state[b] = temp;
        if (negate) bytes[at] = (uint8_t)(0U - bytes[at]);
        bytes[at] ^= state[(temp + state[a]) & 255U];
    }
    return true;
}

typedef struct bat_bits {
    const uint8_t *next, *end;
    uint16_t word;
    unsigned remaining;
} bat_bits;

static int bat_bit(bat_bits *stream)
{
    int bit;
    if (!stream->remaining) {
        if (stream->end - stream->next < 2) return -1;
        stream->word = xx_data_get_le16(stream->next);
        stream->next += 2;
        stream->remaining = 16U;
    }
    bit = stream->word >> 15U;
    stream->word = (uint16_t)(stream->word << 1U);
    --stream->remaining;
    return bit;
}

static bool bat_gamma(bat_bits *stream, uint32_t *value)
{
    uint32_t result = 1U;
    int bit, more;
    do {
        bit = bat_bit(stream);
        more = bat_bit(stream);
        if (bit < 0 || more < 0 || result > BAT_MAX_FILE) return false;
        result = result * 2U + (unsigned)bit;
    } while (more);
    *value = result;
    return true;
}

static bool bat_unpack_chunk(bat_bits *stream, uint8_t *out, size_t size, xx_pd_struct *pd)
{
    size_t pos = 0;
    if (stream->next == stream->end) return false;
    stream->remaining = 0;
    out[pos++] = *stream->next++;
    while (pos < size) {
        int token = bat_bit(stream);
        if (token < 0 || carrier_stop(pd)) return false;
        if (!token) {
            if (stream->next == stream->end) return false;
            out[pos++] = *stream->next++;
        } else {
            uint32_t count, high;
            uint64_t distance;
            if (!bat_gamma(stream, &count) || !bat_gamma(stream, &high) || stream->next == stream->end) return false;
            distance = (uint64_t)(high - 2U) * 256U + *stream->next++ + 1U;
            count += 2U;
            if (distance > pos || count > size - pos) return false;
            while (count--) {
                out[pos] = out[pos - (size_t)distance];
                ++pos;
            }
        }
    }
    return true;
}

static bool bat_unpack(uint8_t **bytes, uint32_t *size, xx_pd_struct *pd)
{
    const uint8_t *begin = *bytes;
    size_t left = *size;
    uint64_t unpacked, chunk;
    uint8_t *output;
    bat_bits stream;
    size_t at;
    if (left >= 8U && xx_rt_memcmp(begin + 4U, "1zlb", 4U) == 0) {
        begin += 4U;
        left -= 4U;
    }
    if (left < 4U || xx_rt_memcmp(begin, "1zlb", 4U) != 0) return true;
    if (left < 24U || xx_data_get_le32(begin + 4U) != 0U) return false;
    unpacked = carrier_u64(begin + 8U);
    chunk = carrier_u64(begin + 16U);
    if (!unpacked || unpacked > BAT_MAX_FILE) return false;
    if (!chunk || chunk > unpacked) chunk = unpacked;
    output = (uint8_t *)xx_mem_alloc((size_t)unpacked);
    if (!output) return false;
    stream.next = begin + 24U;
    stream.end = begin + left;
    for (at = 0; at < unpacked;) {
        size_t count = (size_t)(unpacked - at < chunk ? unpacked - at : chunk);
        if (!bat_unpack_chunk(&stream, output + at, count, pd)) {
            xx_mem_free(output);
            return false;
        }
        at += count;
    }
    xx_mem_free(*bytes);
    *bytes = output;
    *size = (uint32_t)unpacked;
    return true;
}

static bool bat_filename(char *out, const uint8_t *bytes, size_t length)
{
    const char *name = (const char *)bytes;
    const char *leaf = name;
    size_t i;
    while (length && !name[length - 1U]) --length;
    for (i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20U || c >= 0x7fU) return false;
        if (c == ':' || c == '/' || c == '\\') leaf = name + i + 1U;
    }
    length -= (size_t)(leaf - name);
    if (length < 5U || (xx_str_nicmp(leaf + length - 4U, ".bat", 4U) && xx_str_nicmp(leaf + length - 4U, ".cmd", 4U))) return false;
    xx_rt_memcpy(out, leaf, length);
    out[length] = 0;
    return xx_archive_name_policy_ok(out, XX_NAME_LEGACY_WINDOWS_STEM) && !xx_archive_reserved_component_legacy(out, length);
}

static bool bat_publish(Abstractformat *f, pm_stream *s, const rw_walk *pe, bat_blob script, uint8_t *bytes, uint32_t size, const char *name)
{
    char *copy = xx_str_dup(name);
    if (!copy || !pm_add(f, s, name, script.at, script.size)) {
        xx_str_free(copy);
        return false;
    }
    s->items[0].memory = bytes;
    s->items[0].size = size;
    s->items[0].display_name = copy;
    s->size = pe->image_end;
    return true;
}

static bool bat_parse_modern(Abstractformat *f, pm_stream *s, const rw_walk *pe, const bat_resources *resources,
                             const char key[33], xx_pd_struct *pd)
{
    bat_blob script, filename;
    char name[261];
    uint8_t name_data[265], *script_data;
    uint32_t decoded;
    script = resources->blobs[BAT_BODY];
    filename = resources->blobs[BAT_NAME];
    if (!script.size || filename.size < 9U || filename.size > sizeof(name_data) ||
        resources->blobs[BAT_OPTIONS].size != 6U || resources->blobs[BAT_PASSWORD].size) return false;
    if (!bat_decode_transport(f, filename, key, true, name_data, pd) ||
        !bat_filename(name, name_data + 4U, filename.size - 4U)) return false;
    script_data = (uint8_t *)xx_mem_alloc(script.size);
    if (!script_data) return false;
    decoded = script.size;
    if (!bat_decode_transport(f, script, key, true, script_data, pd) || !bat_unpack(&script_data, &decoded, pd) ||
        !bat_publish(f, s, pe, script, script_data, decoded, name)) {
        xx_mem_free(script_data);
        return false;
    }
    return true;
}

/* This older f2ko layout uses the SanseoLab 3.0.10 seed marker and standard
 * RC4. Restrict it to the simple three-resource stub with the Detect It Easy
 * entry point and empty 512-byte zlib placeholder. The two other resources
 * must resolve to a unique filename and a complete plain-text batch script.
 * https://sanseolab.tistory.com/63
 * https://github.com/horsicq/Detect-It-Easy/blob/master/db/PE/packer_BatToExe.2.sg
 */
static bool bat_legacy_entry(Abstractformat *f, const rw_walk *pe, uint32_t pe_at, uint16_t machine)
{
    /* Zero bytes denote variable addresses, displacements and stack sizes. */
    static const uint8_t x86[] = {
        0x68, 0, 0, 0, 0, 0x68, 0, 0, 0, 0, 0x68, 0, 0, 0, 0, 0xe8, 0, 0, 0, 0, 0x83, 0xc4, 0,
        0x68, 0, 0, 0, 0, 0xe8, 0, 0, 0, 0, 0xa3, 0, 0, 0, 0, 0x68, 0, 0, 0, 0, 0x68, 0, 0, 0, 0,
        0x68, 0, 0, 0, 0, 0xe8, 0, 0, 0, 0, 0xa3
    };
    static const uint8_t x64[] = {
        0x48, 0x83, 0xec, 0, 0x49, 0xc7, 0xc0, 0, 0, 0, 0, 0x48, 0x31, 0xd2, 0x48, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0,
        0xe8, 0, 0, 0, 0, 0x48, 0x31, 0xc9, 0xe8, 0, 0, 0, 0, 0x48, 0x89, 0x05, 0, 0, 0, 0
    };
    uint8_t bytes[sizeof(x86)], header[20];
    bool wide = machine == 0x8664U;
    const uint8_t *pattern = wide ? x64 : x86;
    size_t i, n = wide ? sizeof(x64) : sizeof(x86);
    int64_t at;
    uint32_t ep;
    if ((!wide && machine != 0x14cU) || !pm_read(f, (int64_t)pe_at + 24U, header, sizeof(header)) ||
        xx_data_get_le16(header) != (wide ? 0x20bU : 0x10bU) || !(ep = xx_data_get_le32(header + 16U)) ||
        !xx_sfx_resource_raw(pe->sections, pe->count, pe->total, ep, (uint32_t)n, &at) || !pm_read(f, at, bytes, n)) return false;
    for (i = 0; i < n; ++i)
        if (pattern[i] && bytes[i] != pattern[i]) return false;
    return true;
}

static bool bat_legacy_key(Abstractformat *f, const xx_sfx_resource_section *data, char key[33], xx_pd_struct *pd)
{
    static const uint8_t marker_start[] = {0xff, 0xff, 0xff, 0xff, 0x7f, 0x3b, 0xd5, 0x06};
    static const uint8_t marker_end[] = {0xbb, 0x8e, 0x8e, 0x91};
    uint8_t *bytes, digest[16];
    size_t at, seed = SIZE_MAX;
    bool result = false;
    if (data->raw_size < 16U || data->raw_size > BAT_LEGACY_MAX_DATA) return false;
    bytes = (uint8_t *)xx_mem_alloc(data->raw_size);
    if (!bytes) return false;
    if (!pm_read(f, data->raw, bytes, data->raw_size)) goto done;
    for (at = 0; at + 16U <= data->raw_size; ++at) {
        if (!(at & 0x3fffU) && carrier_stop(pd)) goto done;
        if (bytes[at] != 0xffU || xx_rt_memcmp(bytes + at, marker_start, sizeof(marker_start)) ||
            xx_rt_memcmp(bytes + at + 12U, marker_end, sizeof(marker_end))) continue;
        if (seed != SIZE_MAX) goto done;
        seed = at + 4U;
    }
    if (seed == SIZE_MAX || !xx_md5_memory(bytes + seed, 8U, digest)) goto done;
    bat_hex(digest, key, "0123456789ABCDEF");
    result = true;
done:
    xx_mem_free(bytes);
    return result;
}

typedef struct bat_legacy_resources {
    char names[3][65];
    bat_blob blobs[3];
} bat_legacy_resources;

static bool bat_legacy_directory(Abstractformat *f, const rw_walk *pe, bat_legacy_resources *r, xx_pd_struct *pd)
{
    uint8_t entry[8];
    uint32_t directory = 0;
    unsigned entries, i;
    if (!xx_sfx_resource_table(f, pe->root, pe->size, 0, &entries)) return false;
    for (i = 0; i < entries; ++i) {
        uint32_t value;
        if (carrier_stop(pd) || !pm_read(f, pe->root + 16 + (int64_t)i * 8, entry, sizeof(entry))) return false;
        if (xx_data_get_le32(entry) != 10U) continue;
        value = xx_data_get_le32(entry + 4U);
        if (directory || !(value & 0x80000000U) || !(directory = value & 0x7fffffffU)) return false;
    }
    if (!directory || !xx_sfx_resource_table(f, pe->root, pe->size, directory, &entries) || entries != 3U) return false;
    for (i = 0; i < entries; ++i) {
        bat_blob *blob = &r->blobs[i];
        char name[RW_MAX_NAME];
        uint32_t link;
        unsigned languages, j;
        size_t n;
        if (carrier_stop(pd) || !pm_read(f, pe->root + directory + 16 + (int64_t)i * 8, entry, sizeof(entry)) ||
            !rw_entry_name(f, pe, xx_data_get_le32(entry), name, &n) || n < 10U || n > 64U) return false;
        for (j = 0; j < n; ++j) {
            char c = name[j];
            if ((c < '0' || c > '9') && (c < 'A' || c > 'F')) return false;
        }
        link = xx_data_get_le32(entry + 4U);
        if (!(link & 0x80000000U) || !xx_sfx_resource_table(f, pe->root, pe->size, link & 0x7fffffffU, &languages) ||
            languages != 1U || !rw_leaf(f, pe, link, &blob->at, &blob->size)) return false;
        for (j = 0; j < i; ++j) {
            if (!xx_rt_strcmp(r->names[j], name) ||
                (blob->at < r->blobs[j].at + r->blobs[j].size && r->blobs[j].at < blob->at + blob->size)) return false;
        }
        xx_rt_memcpy(r->names[i], name, n + 1U);
    }
    return true;
}

static bool bat_legacy_text(const uint8_t *text, uint32_t size, xx_pd_struct *pd)
{
    uint32_t i;
    bool line_break = false, printable = false;
    for (i = 0; i < size; ++i) {
        uint8_t c = text[i];
        if (!(i & 0x3fffU) && carrier_stop(pd)) return false;
        if (c == '\r' || c == '\n') line_break = true;
        else if (c != ' ' && c != '\t') {
            if (c < 0x21U || c >= 0x7fU) return false;
            printable = true;
        }
    }
    return printable && line_break;
}

static bool bat_parse_legacy(Abstractformat *f, pm_stream *s, const rw_walk *pe, const char key[33], xx_pd_struct *pd)
{
    static const uint8_t placeholder[] = {0x78, 0x9c, 0x63, 0x60, 0x18, 0x05, 0x23, 0x19, 0, 0, 0x02, 0, 0, 0x01};
    bat_legacy_resources resources = {0};
    uint8_t candidate[261], *text;
    char name[261], leaf[261];
    unsigned i, placeholder_i = 3U, name_i = 3U;
    bat_blob script;
    uint32_t decoded;
    if (!bat_legacy_directory(f, pe, &resources, pd)) return false;
    for (i = 0; i < 3U; ++i) {
        bat_blob b = resources.blobs[i];
        if (b.size != sizeof(placeholder)) continue;
        if (!pm_read(f, b.at, candidate, b.size)) return false;
        if (xx_rt_memcmp(placeholder, candidate, b.size)) continue;
        if (placeholder_i != 3U) return false;
        placeholder_i = i;
    }
    if (placeholder_i == 3U) return false;
    for (i = 0; i < 3U; ++i) {
        bat_blob b = resources.blobs[i];
        if (i == placeholder_i || b.size < 6U || b.size > sizeof(candidate)) continue;
        if (!bat_decode_transport(f, b, key, false, candidate, pd)) return false;
        if (candidate[b.size - 1U] || !candidate[b.size - 2U] || !bat_filename(leaf, candidate, b.size - 1U)) continue;
        if (name_i != 3U) return false;
        name_i = i;
        xx_rt_memcpy(name, leaf, xx_rt_strlen(leaf) + 1U);
    }
    if (name_i == 3U) return false;
    script = resources.blobs[3U - placeholder_i - name_i];
    text = (uint8_t *)xx_mem_alloc(script.size);
    if (!text) return false;
    decoded = script.size;
    if (bat_decode_transport(f, script, key, false, text, pd)) {
        if (!text[decoded - 1U]) --decoded;
        if (bat_legacy_text(text, decoded, pd) && bat_publish(f, s, pe, script, text, decoded, name)) return true;
    }
    xx_mem_free(text);
    return false;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    rw_walk pe;
    bat_resources resources = {0};
    const xx_sfx_resource_section *data;
    uint32_t pe_at;
    uint16_t machine;
    char key[33];
    int64_t available = pm_available(f);
    if (available < 1024 || available > BAT_MAX_FILE || !rw_open(f, &pe, pd) ||
        !(data = bat_find_data(f, &pe, &pe_at, &machine))) return false;
    if (bat_resource_ids(f, data, key, &resources)) {
        if (!rw_walk_leaves(f, s, &pe, bat_match_resource, &resources, pd)) return false;
        if (resources.blobs[BAT_BODY].size || resources.blobs[BAT_NAME].size ||
            resources.blobs[BAT_OPTIONS].size || resources.blobs[BAT_PASSWORD].size)
            return bat_parse_modern(f, s, &pe, &resources, key, pd);
    }
    return bat_legacy_entry(f, &pe, pe_at, machine) && bat_legacy_key(f, data, key, pd) && bat_parse_legacy(f, s, &pe, key, pd);
}

void xx_bat_to_exe_init(xx_bat_to_exe *reader, xx_io_device *device, int64_t base)
XX_PAYLOAD_INIT_BODY(reader, device, base, XX_FILE_TYPE_BAT_TO_EXE, "exe")

xx_bat_to_exe *xx_bat_to_exe_create(xx_io_device *device, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_bat_to_exe, reader, xx_bat_to_exe_init, device, base)

void xx_bat_to_exe_destroy(xx_bat_to_exe *reader)
{
    if (reader) xx_format_cleanup_extra_parameters(&reader->format);
}

void xx_bat_to_exe_free(xx_bat_to_exe *reader)
{
    if (reader) {
        xx_bat_to_exe_destroy(reader);
        xx_mem_free(reader);
    }
}

bool xx_bat_to_exe_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    return pm_valid(format, pd);
}

bool xx_bat_to_exe_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    return pm_handle(format, pd);
}
