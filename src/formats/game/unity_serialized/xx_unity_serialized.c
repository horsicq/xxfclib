/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: https://raw.githubusercontent.com/Perfare/AssetStudio/master/AssetStudio/SerializedFile.cs
 * Read SerializedFile versions 17–22, including both byte orders and optional
 * blob type trees. Export supported textures, meshes, fonts, sounds, and text
 * asset payloads. Preserve the original bytes of other objects.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/game/unity_serialized/xx_unity_serialized.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"

static bool span(uint64_t at, uint64_t n, uint64_t total)
{
    return at <= total && n <= total - at;
}
static bool stop(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}
#include "unity_texture_dds.h"
#include "unity_mesh_obj.h"

static bool take(Abstractformat *f, uint64_t *at, uint64_t end, void *p, size_t n, xx_pd_struct *pd)
{
    if (stop(pd) || !span(*at, n, end) || !pm_read(f, (int64_t)*at, p, n)) return false;
    *at += n;
    return true;
}
#include "unity_audio_font.h"

static void unity_text_asset(Abstractformat *f, pm_member *member, bool be, xx_pd_struct *pd)
{
    uint64_t at = (uint64_t)(member->offset - f->base_address), end = at + (uint64_t)member->size;
    uint32_t bytes;
    if (!unity_media_name(f, &at, end, be, pd) || !unity_media_word(f, &at, end, &bytes, be, pd) ||
        !span(at, bytes, end) || end - at - bytes > 3U || !unity_media_rename(member, ".txt")) return;
    member->offset = f->base_address + (int64_t)at;
    member->size = member->packed_size = bytes;
}

static bool emit(Abstractformat *f, pm_stream *s, const char *name, uint64_t at, uint64_t n, uint64_t total)
{
    return pm_add_disjoint(f, s, name, at, n, total, 4096);
}
static bool cstring(Abstractformat *f, uint64_t *at, uint64_t end, unsigned maximum, char *out, bool empty, xx_pd_struct *pd)
{
    uint8_t c;
    unsigned i;
    for (i = 0; i < maximum; ++i) {
        if (!take(f, at, end, &c, 1, pd)) return false;
        if (out) out[i] = (char)c;
        if (!c) return empty || i != 0;
    }
    return false;
}

static void unity_engine_version(const char *text, unsigned *major, unsigned *minor)
{
    unsigned fields[2] = {0, 0}, i;
    for (i = 0; i < 2; ++i) {
        if (*text < '0' || *text > '9') return;
        while (*text >= '0' && *text <= '9') {
            if (fields[i] > 999U) return;
            fields[i] = fields[i] * 10U + (unsigned)(*text++ - '0');
        }
        if (*text++ != '.') return;
    }
    *major = fields[0];
    *minor = fields[1];
}

/* We export the serialized object as bytes, so type tree nodes and their
 * string blob only need to be skipped within the declared metadata span. */
static bool unity_skip_tree(Abstractformat *f, uint64_t *at, uint64_t end, uint32_t version, bool be, bool reference, xx_pd_struct *pd)
{
    uint8_t h[8];
    uint64_t size;
    if (!take(f, at, end, h, sizeof(h), pd)) return false;
    size = (uint64_t)xx_data_get_u32(h, 4, 0, be) * (version >= 19U ? 32U : 24U) + xx_data_get_u32(h + 4U, 4, 0, be);
    if (!span(*at, size, end)) return false;
    *at += size;
    if (version >= 21U) {
        if (reference) {
            unsigned i;
            for (i = 0; i < 3U; ++i)
                if (!cstring(f, at, end, 4096U, NULL, true, pd)) return false;
            return true;
        }
        if (!take(f, at, end, h, 4U, pd)) return false;
        size = (uint64_t)xx_data_get_u32(h, 4, 0, be) * 4U;
        if (!span(*at, size, end)) return false;
        *at += size;
    }
    return true;
}

static bool unity_type(Abstractformat *f, uint64_t *at, uint64_t end, uint32_t version, bool be, bool trees, bool reference,
                       uint32_t *class_id, xx_pd_struct *pd)
{
    uint8_t fields[7], hash[16];
    if (!take(f, at, end, fields, sizeof(fields), pd) || fields[4] > 1U) return false;
    *class_id = xx_data_get_u32(fields, 4U, 0, be);
    /* Managed reference type records can use ClassID -1. Ordinary object
     * types still need a positive ClassID to select a concrete converter. */
    if ((int32_t)*class_id <= 0 && !(reference && *class_id == UINT32_MAX)) return false;
    if ((*class_id == 114U || (reference && (int16_t)xx_data_get_u16(fields, sizeof(fields), 5, be) >= 0)) &&
        !take(f, at, end, hash, sizeof(hash), pd)) return false;
    return take(f, at, end, hash, sizeof(hash), pd) && (!trees || unity_skip_tree(f, at, end, version, be, reference, pd));
}

static bool unity_references(Abstractformat *f, uint64_t *at, uint64_t end, uint32_t version, bool be, bool trees, xx_pd_struct *pd)
{
    uint8_t row[20];
    uint32_t count, i;
    if (!take(f, at, end, row, 4U, pd) || (count = xx_data_get_u32(row, 4U, 0, be)) > 65536U) return false;
    for (i = 0; i < count; ++i) {
        if (!take(f, at, end, row, 4U, pd)) return false;
        *at = (*at + 3U) & ~(uint64_t)3U;
        if (!take(f, at, end, row, 8U, pd)) return false;
    }
    if (!take(f, at, end, row, 4U, pd) || (count = xx_data_get_u32(row, 4U, 0, be)) > 65536U) return false;
    for (i = 0; i < count; ++i)
        if (!cstring(f, at, end, 4096U, NULL, true, pd) || !take(f, at, end, row, sizeof(row), pd) ||
            !cstring(f, at, end, 4096U, NULL, false, pd)) return false;
    if (version < 20U) return true;
    if (!take(f, at, end, row, 4U, pd) || (count = xx_data_get_u32(row, 4U, 0, be)) > 65536U) return false;
    for (i = 0; i < count; ++i) {
        uint32_t class_id;
        if (!unity_type(f, at, end, version, be, trees, true, &class_id, pd)) return false;
    }
    return true;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[48], e[24], p[4];
    uint64_t total, data, at = 20U, end, ids[1024], start;
    uint32_t version, meta, types, objects, i, j, n, type;
    uint32_t classes[64], object_types[1024];
    unsigned major = 0, minor = 0;
    bool be, trees;
    size_t object_size, obj_budget = 64U * 1024U * 1024U;
    char label[40], engine[128];
    if (!pm_read(f, 0, h, (size_t)at) || h[16] > 1U || h[17] || h[18] || h[19]) return false;
    version = xx_data_get_u32(h + 8U, 4, 0, true);
    if (version < 17U || version > 22U) return false;
    be = h[16] != 0U;
    meta = xx_data_get_u32(h, 4, 0, true);
    total = xx_data_get_u32(h + 4U, 4, 0, true);
    data = xx_data_get_u32(h + 12U, 4, 0, true);
    if (version == 22U) {
        if (meta || total || data || !pm_read(f, (int64_t)at, h + at, sizeof(h) - (size_t)at) ||
            xx_data_get_u64(h + 40U, 8, 0, true)) return false;
        at = sizeof(h);
        meta = xx_data_get_u32(h + 20U, 4, 0, true);
        total = xx_data_get_u64(h + 24U, 8, 0, true);
        data = xx_data_get_u64(h + 32U, 8, 0, true);
    }
    end = at + meta;
    object_size = version == 22U ? 24U : 20U;
    if (meta < 16 || meta > 16777216 || total > (uint64_t)pm_available(f) || data < end || data > total || (data & 15) ||
        !cstring(f, &at, end, sizeof(engine), engine, false, pd) ||
        !take(f, &at, end, p, 4, pd) || (int32_t)xx_data_get_u32(p, 4, 0, be) < 0 || !take(f, &at, end, e, 1, pd) || e[0] > 1U)
        return false;
    trees = e[0] != 0U;
    if (!take(f, &at, end, p, 4, pd) || !(types = xx_data_get_u32(p, 4, 0, be)) || types > 64) return false;
    for (i = 0; i < types; ++i)
        if (!unity_type(f, &at, end, version, be, trees, false, &classes[i], pd)) return false;
    if (!take(f, &at, end, p, 4, pd) || !(objects = xx_data_get_u32(p, 4, 0, be)) || objects > 1024) return false;
    for (i = 0; i < objects; ++i) {
        uint64_t id;
        at = (at + 3) & ~3ULL;
        if (!take(f, &at, end, e, object_size, pd)) return false;
        id = xx_data_get_u64(e, 8, 0, be);
        start = version == 22U ? xx_data_get_u64(e + 8U, 8, 0, be) : xx_data_get_u32(e + 8U, 4, 0, be);
        n = xx_data_get_u32(e + object_size - 8U, 4, 0, be);
        type = xx_data_get_u32(e + object_size - 4U, 4, 0, be);
        if (!id || !n || type >= types || !span(start, n, total - data)) {
            return false;
        }
        for (j = 0; j < i; ++j)
            if (ids[j] == id) return false;
        ids[i] = id;
        object_types[i] = classes[type];
        xx_rt_snprintf(label, sizeof(label), "object-%u.bin", i);
        if (!emit(f, s, label, data + start, n, total)) return false;
    }
    if (!unity_references(f, &at, end, version, be, trees, pd)) return false;
    if (!cstring(f, &at, end, 4096, NULL, true, pd) || at != end) {
        return false;
    }
    /* Finish validating original object extents before changing output sizes. */
    unity_engine_version(engine, &major, &minor);
    for (i = 0; major && i < objects; ++i) {
        pm_member *member = &s->items[i];
        if (stop(pd)) return false;
        if (object_types[i] == 28U)
            (void)unity_dds_attach(f, member, (uint64_t)(member->offset - f->base_address), (uint64_t)member->size, be, major, minor, pd);
        else if (object_types[i] == 43U && unity_obj_attach(f, member, be, major, minor, obj_budget, pd))
            obj_budget -= (size_t)member->size;
        else if (object_types[i] == 49U)
            unity_text_asset(f, member, be, pd);
        else if (major >= 2019U && major <= 2023U && object_types[i] == 83U)
            unity_audio_attach(f, member, be, pd);
        else if (major >= 2019U && major <= 2023U && object_types[i] == 128U)
            unity_font_attach(f, member, be, pd);
    }
    for (i = 0; i < objects && major >= 2019U && major <= 2023U && obj_budget; ++i) {
        pm_member *member = &s->items[i];
        if (stop(pd)) return false;
        if (object_types[i] == 33U && unity_obj_filter(f, s, ids, object_types, member, be, obj_budget))
            obj_budget -= (size_t)member->size;
    }
    s->size = (int64_t)total;
    return !stop(pd);
}

void xx_unity_serialized_init(xx_unity_serialized *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_UNITY_SERIALIZED, "assets")
xx_unity_serialized *xx_unity_serialized_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_unity_serialized, r, xx_unity_serialized_init, d, b)
void xx_unity_serialized_destroy(xx_unity_serialized *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_unity_serialized_free(xx_unity_serialized *r)
{
    if (r) {
        xx_unity_serialized_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_unity_serialized_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_unity_serialized_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
