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

static bool bat_resource_ids(Abstractformat *f, const rw_walk *w, char key[33], bat_resources *resources)
{
    static const char roles[] = "BNOP";
    uint8_t row[40], dos[64], coff[24], seed[20], digest[16];
    uint32_t pe;
    int64_t table;
    unsigned i, section = w->count;
    char input[33];
    if (!pm_read(f, 0, dos, sizeof(dos))) return false;
    pe = xx_data_get_le32(dos + 60U);
    if (!pm_read(f, pe, coff, sizeof(coff))) return false;
    table = (int64_t)pe + 24 + xx_data_get_le16(coff + 20U);
    for (i = 0; i < w->count; ++i) {
        if (!pm_read(f, table + (int64_t)i * 40, row, sizeof(row))) return false;
        if (xx_rt_memcmp(row, ".data\0\0", 8U) != 0) continue;
        if (section != w->count) return false;
        section = i;
    }
    if (section == w->count || w->sections[section].raw_size < BAT_SEED_OFFSET + sizeof(seed) ||
        !pm_read(f, (int64_t)w->sections[section].raw + BAT_SEED_OFFSET, seed, sizeof(seed)) ||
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

static bool bat_decode_transport(Abstractformat *f, bat_blob blob, const char key[33], uint8_t *bytes, xx_pd_struct *pd)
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
        bytes[at] = (uint8_t)(0U - bytes[at]) ^ state[(temp + state[a]) & 255U];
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

static bool bat_filename(char *out, uint8_t *bytes, size_t size)
{
    const char *name = (const char *)bytes + 4U;
    const char *leaf = name;
    size_t i, length = size - 4U;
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

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    rw_walk pe;
    bat_resources resources = {0};
    bat_blob script, filename;
    char key[33], name[261];
    uint8_t name_data[265], *script_data;
    uint32_t decoded;
    int64_t available = pm_available(f);
    if (available < 1024 || available > BAT_MAX_FILE || !rw_open(f, &pe, pd) ||
        !bat_resource_ids(f, &pe, key, &resources) || !rw_walk_leaves(f, s, &pe, bat_match_resource, &resources, pd)) return false;
    script = resources.blobs[BAT_BODY];
    filename = resources.blobs[BAT_NAME];
    if (!script.size || filename.size < 9U || filename.size > sizeof(name_data) ||
        resources.blobs[BAT_OPTIONS].size != 6U || resources.blobs[BAT_PASSWORD].size) return false;
    if (!bat_decode_transport(f, filename, key, name_data, pd) || !bat_filename(name, name_data, filename.size)) return false;
    script_data = (uint8_t *)xx_mem_alloc(script.size);
    if (!script_data) return false;
    decoded = script.size;
    if (!bat_decode_transport(f, script, key, script_data, pd) || !bat_unpack(&script_data, &decoded, pd) ||
        !pm_add(f, s, name, script.at, script.size)) {
        xx_mem_free(script_data);
        return false;
    }
    s->items[0].memory = script_data;
    s->items[0].size = decoded;
    s->items[0].display_name = xx_str_dup(name);
    s->size = pe.image_end;
    return s->items[0].display_name != NULL;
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
