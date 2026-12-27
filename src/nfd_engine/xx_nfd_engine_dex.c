/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Android DEX map, string and type evidence from SpecAbstract/modules/nfd_dex.cpp.
 */

#include "xx_nfd_engine_internal.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/formats/executable/dex/xx_dex.h"
#include "xxfclib/rt/xx_rt.h"

typedef struct dex_evidence {
    bool unsorted, dexguard, dexprotector, proguard, apkprotect, aesobfuscator, jack, r8;
    char jack_version[64], version[64], mode[64];
} dex_evidence;

static void read_value(const char *text, const char *key, char *out, size_t capacity)
{
    size_t i = 0;
    const char *value = xx_rt_strstr(text, key);
    if (!value) return;
    value += xx_rt_strlen(key);
    while (value[i] && value[i] != '"' && i + 1 < capacity) {
        out[i] = value[i];
        ++i;
    }
    out[i] = 0;
}

static void collect_markers(dex_evidence *evidence, const char *text, bool type, bool deep)
{
    if (!type && !evidence->r8 && (!xx_rt_strncmp(text, "~~R8{", 5) || !xx_rt_strncmp(text, "~~D8{", 5))) {
        read_value(text, "\"compilation-mode\":\"", evidence->mode, sizeof(evidence->mode));
        read_value(text, "\"version\":\"", evidence->version, sizeof(evidence->version));
        evidence->r8 = evidence->mode[0] != 0;
    }
    if (!deep) return;
    if (type) {
        evidence->dexguard |= xx_rt_strstr(text, "dexguard/") != NULL;
        evidence->dexprotector |= xx_rt_strstr(text, "/dexprotector/") != NULL;
        evidence->proguard |= xx_rt_strstr(text, "/proguard/") != NULL;
    } else {
        evidence->apkprotect |= xx_rt_strstr(text, "http://www.apkprotect.net/") != NULL;
        evidence->aesobfuscator |= xx_rt_strstr(text, "licensing/AESObfuscator;") != NULL;
        if (!evidence->jack && !xx_rt_strncmp(text, "emitter: jack", 13)) {
            evidence->jack = true;
            read_value(text, "-", evidence->jack_version, sizeof(evidence->jack_version));
        }
    }
}

/* Each pool is streamed once. A type rule only sees an indexed descriptor. */
static bool scan_pool(xx_nfd_binary_state *state, const xx_dex *dex, dex_evidence *evidence, bool types, xx_pd_struct *pd)
{
    const xx_nfd_table *table = xx_nfd_find_table(types ? "g_DEX_type_records" : "g_DEX_string_records", XX_NFD_TABLE_STRING);
    const xx_nfd_string_row *rows;
    uint32_t i, previous = 0, count = types ? dex->header.type_ids_size : dex->header.string_ids_size;
    size_t j;
    bool *matched;
    bool ok = true;
    if (!table || !table->row_count) return false;
    rows = (const xx_nfd_string_row *)table->rows;
    matched = (bool *)xx_rt_calloc(table->row_count, sizeof(*matched));
    if (!matched) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate DEX rule state");
        return false;
    }
    for (i = 0; i < count && !xx_pd_is_stopped(pd); ++i) {
        uint32_t index = i;
        char text[1024];
        xx_dex_string_info info;
        if (types) {
            xx_dex_type_id type;
            if (!xx_dex_read_type_id(dex, i, &type)) continue;
            index = type.descriptor_idx;
        }
        if (!xx_dex_read_string(dex, index, text, sizeof(text), &info, pd)) continue;
        if (!types) {
            if (info.data_off < previous) evidence->unsorted = true;
            previous = info.data_off;
        }
        collect_markers(evidence, text, types, state->options->deep_scan);
        for (j = 0; j < table->row_count; ++j) {
            if (!matched[j] && rows[j].string_size == info.byte_size) matched[j] = xx_nfd_string_match(&rows[j], text, info.byte_size);
        }
    }
    for (j = 0; ok && j < table->row_count && !xx_pd_is_stopped(pd); ++j) {
        const xx_nfd_basic_info *basic = &rows[j].basic;
        xx_nfd_result_group group = XX_NFD_GROUP_PROTECTOR;
        size_t k;
        if (!matched[j]) continue;
        if (!state->options->heuristic_scan && !xx_rt_strcmp(basic->record_name, "AESOBFUSCATOR")) continue;
        for (k = 0; k < j; ++k)
            if (matched[k] && !xx_rt_strcmp(rows[k].basic.record_name, basic->record_name)) break;
        if (k != j) continue;
        if (!xx_rt_strcmp(basic->record_name, "APKTOOLPLUS")) group = XX_NFD_GROUP_TOOL;
        if (!xx_rt_strcmp(basic->record_name, "UNICOMSDK")) group = XX_NFD_GROUP_LIBRARY;
        ok = xx_nfd_put_basic(state, group, basic, NULL, NULL, pd);
    }
    xx_rt_free(matched);
    return ok && !xx_pd_is_stopped(pd);
}

static bool map_matches(const uint16_t *actual, size_t count, const uint16_t *order, size_t length)
{
    size_t i = 0, j;
    if (!count) return false;
    for (j = 0; j < length && i < count; ++j)
        if (order[j] == actual[i]) ++i;
    return i == (count < length ? count : length);
}

static bool compiler(xx_nfd_binary_state *state, const char *name, const char *version, const char *info, xx_pd_struct *pd)
{
    return xx_nfd_pending_put(state, XX_NFD_GROUP_COMPILER, name, "Compiler", xx_nfd_record_name(name), version, info, false, false, false, pd);
}

static bool scan_compilers(xx_nfd_binary_state *state, const xx_dex *dex, const dex_evidence *evidence, xx_pd_struct *pd)
{
    static const uint16_t dx[] = {0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007, 0x0008, 0x1002,
                                  0x1003, 0x2001, 0x2006, 0x1001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2000, 0x1000};
    static const uint16_t dexlib2[] = {0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007, 0x0008, 0x2002, 0x1001,
                                       0x2005, 0x2004, 0x1003, 0x1002, 0x2006, 0x2003, 0x2001, 0x2000, 0xF000, 0x1000};
    static const uint16_t dexlib2heur[] = {0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x2002};
    static const uint16_t r8[] = {0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007, 0x0008, 0x2001,
                                  0x2003, 0x1001, 0x2002, 0x2004, 0x2000, 0x2005, 0x1003, 0x1002, 0x2006, 0x1000};
    static const uint16_t dexmerge[] = {0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x1000, 0x1001,
                                        0x1002, 0x1003, 0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006};
    static const uint16_t fastproxy[] = {0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x2002, 0x1001, 0x2001, 0x2000, 0x1000};
    uint16_t actual[24];
    int64_t offset = dex->header.map_off;
    size_t i, count = offset ? xx_io_get_u32(state->device, offset, dex->is_big_endian) : 0;
    const char *name = NULL;
    bool merge;
    /* xx_dex_analyze checked the complete map. Only a prefix can affect any rule. */
    if (count > sizeof(actual) / sizeof(*actual)) count = sizeof(actual) / sizeof(*actual);
    for (i = 0; i < count; ++i)
        actual[i] = xx_io_get_u16(state->device, offset + 4 + (int64_t)i * 12, dex->is_big_endian);
#define MATCHES(order) map_matches(actual, count, order, sizeof(order) / sizeof(*order))
    merge = MATCHES(dexmerge);
    if (evidence->r8)
        name = "R8";
    else if (evidence->unsorted)
        name = "DEXLIB";
    else if (MATCHES(dx))
        name = "DX";
    else if (MATCHES(dexlib2))
        name = "DEXLIB2";
    else if (MATCHES(r8))
        name = "R8";
    else if (MATCHES(dexlib2heur))
        name = "DEXLIB2";
    else if (MATCHES(fastproxy))
        name = "FASTPROXY";
#undef MATCHES
    if (name && !compiler(state, name, evidence->version, evidence->mode, pd)) return false;
    if (merge && !compiler(state, "DEXMERGE", "", "", pd)) return false;
    if (evidence->jack && !compiler(state, "JACK", evidence->jack_version, "", pd)) return false;
    if (!name && !merge && !evidence->jack) {
        char hash[16];
        xx_rt_snprintf(hash, sizeof(hash), "%u", (unsigned)xx_dex_get_map_hash(dex));
        return compiler(state, "UNKNOWN", hash, "", pd);
    }
    return true;
}

static bool protector(xx_nfd_binary_state *state, const char *token, xx_pd_struct *pd)
{
    size_t i;
    for (i = 0; i < state->record_count; ++i)
        if (!xx_rt_strcmp(state->records[i].name_token, token)) return true;
    return xx_nfd_pending_put(state, XX_NFD_GROUP_PROTECTOR, token, "Protector", xx_nfd_record_name(token), "", "", false, false, false, pd);
}

bool xx_nfd_dex_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    xx_dex dex;
    dex_evidence evidence = {0};
    const char *api;
    bool ok = true;
    xx_dex_init(&dex, state->device, 0);
    if (!xx_dex_analyze(&dex, pd)) goto done;
    switch (xx_dex_get_version_number(&dex)) {
        case 35: api = "API 14"; break;
        case 37: api = "API 24"; break;
        case 38: api = "API 26"; break;
        case 39: api = "API 28"; break;
        case 40: api = "API 29"; break;
        default: api = xx_dex_get_version(&dex); break;
    }
    ok = xx_nfd_pending_put(state, XX_NFD_GROUP_OPERATION_SYSTEM, "ANDROID", "Operation system", "Android", xx_dex_android_version(&dex),
                            "Dalvik, 32-bit, Main module", false, false, false, pd) &&
         xx_nfd_pending_put(state, XX_NFD_GROUP_TOOL, "ANDROIDSDK", "Tool", "Android SDK", api, "", false, false, false, pd) &&
         scan_pool(state, &dex, &evidence, false, pd) && scan_pool(state, &dex, &evidence, true, pd) && scan_compilers(state, &dex, &evidence, pd);
    if (state->region->size > dex.header.file_size) evidence.dexprotector = state->region->size - dex.header.file_size == 0x60;
    if (ok && evidence.dexprotector) ok = protector(state, "DEXPROTECTOR", pd);
    if (ok && evidence.dexguard) ok = protector(state, "DEXGUARD", pd);
    if (ok && evidence.proguard) ok = protector(state, "PROGUARD", pd);
    if (ok && evidence.apkprotect) ok = protector(state, "APKPROTECT", pd);
    if (ok && evidence.aesobfuscator && state->options->heuristic_scan) ok = protector(state, "AESOBFUSCATOR", pd);
done:
    xx_dex_destroy(&dex);
    return ok;
}
