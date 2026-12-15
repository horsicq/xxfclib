/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded XML field inspection for DiE script APIs. */
#include "xx_die_engine_api_internal.h"
#include "xxfclib/xml/xx_xml.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/rt/xx_rt.h"
#include <stdint.h>

#define XML_LIMIT (4U * 1024U * 1024U)
#define XML_DEPTH 128
#define XML_BINDINGS 128
#define XML_FIELDS 32
#define XML_VALUE 4096
#define XML_VALUE_BYTES (3U * XML_VALUE)
#define XML_ATTR_HASH 8192U

typedef struct { char prefix[128]; char uri[513]; int depth; } XmlBinding;
typedef struct { char name[129]; char value[XML_VALUE_BYTES + 1]; size_t units; bool seen; } XmlField;

static bool xml_utf8(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t c = p[i++], v, min;
        unsigned k;
        if (c < 0x80) { if (!c || (c < 0x20 && c != 9 && c != 10 && c != 13)) return false; continue; }
        if (c >= 0xc2 && c <= 0xdf) { v = c & 31U; k = 1; min = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { v = c & 15U; k = 2; min = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { v = c & 7U; k = 3; min = 0x10000; }
        else return false;
        if (n - i < k) return false;
        while (k--) { c = p[i++]; if ((c & 0xc0U) != 0x80U) return false; v = (v << 6) | (c & 63U); }
        if (v < min || v > 0x10ffffU || (v >= 0xd800U && v <= 0xdfffU) || v == 0xfffeU || v == 0xffffU) return false;
    }
    return true;
}

/* XML permits UTF-16LE/BE with a BOM or recognizable initial markup. */
static int xml_utf16_order(const uint8_t *p, size_t n)
{
    if (n >= 2 && p[0] == 0xff && p[1] == 0xfe) return 1;
    if (n >= 2 && p[0] == 0xfe && p[1] == 0xff) return 2;
    if (n >= 4 && p[0] == 0x3c && p[1] == 0 && p[3] == 0) return 1;
    if (n >= 4 && p[0] == 0 && p[1] == 0x3c && p[2] == 0) return 2;
    return 0;
}

static uint8_t *xml_utf16_to_utf8(const uint8_t *data, size_t size, int order, size_t *written)
{
    size_t i = 0, at = 0, cap = size > (XML_LIMIT / 3U) * 2U ? XML_LIMIT : (size / 2U) * 3U;
    uint8_t *out;
    if ((size & 1U) || !size) return NULL;
    if ((data[0] == 0xff && data[1] == 0xfe) || (data[0] == 0xfe && data[1] == 0xff)) i = 2;
    out = (uint8_t *)xx_mem_alloc(cap ? cap : 1U); if (!out) return NULL;
    while (i < size) {
        uint32_t v = order == 1 ? ((uint32_t)data[i] | ((uint32_t)data[i+1] << 8)) : (((uint32_t)data[i] << 8) | data[i+1]);
        size_t need; i += 2;
        if (v >= 0xd800U && v <= 0xdbffU) {
            uint32_t low;
            if (size - i < 2) goto fail;
            low = order == 1 ? ((uint32_t)data[i] | ((uint32_t)data[i+1] << 8)) : (((uint32_t)data[i] << 8) | data[i+1]);
            if (low < 0xdc00U || low > 0xdfffU) goto fail;
            v = 0x10000U + ((v - 0xd800U) << 10) + (low - 0xdc00U); i += 2;
        } else if (v >= 0xdc00U && v <= 0xdfffU) goto fail;
        if (!v || (v < 0x20U && v != 9U && v != 10U && v != 13U) || v == 0xfffeU || v == 0xffffU) goto fail;
        need = v < 0x80U ? 1U : v < 0x800U ? 2U : v < 0x10000U ? 3U : 4U;
        if (need > cap - at) goto fail;
        if (need == 1) out[at++] = (uint8_t)v;
        else if (need == 2) { out[at++] = (uint8_t)(0xc0U | (v >> 6)); out[at++] = (uint8_t)(0x80U | (v & 63U)); }
        else if (need == 3) { out[at++] = (uint8_t)(0xe0U | (v >> 12)); out[at++] = (uint8_t)(0x80U | ((v >> 6) & 63U)); out[at++] = (uint8_t)(0x80U | (v & 63U)); }
        else { out[at++] = (uint8_t)(0xf0U | (v >> 18)); out[at++] = (uint8_t)(0x80U | ((v >> 12) & 63U)); out[at++] = (uint8_t)(0x80U | ((v >> 6) & 63U)); out[at++] = (uint8_t)(0x80U | (v & 63U)); }
    }
    *written = at; return out;
fail:
    xx_mem_free(out); return NULL;
}

static size_t xml_utf16_units(const char *text)
{
    const uint8_t *p = (const uint8_t *)text; size_t units = 0;
    while (*p) {
        if ((*p & 0xc0U) != 0x80U) units += (*p >= 0xf0U) ? 2U : 1U;
        ++p;
    }
    return units;
}

static bool xml_unique_attributes(const xx_xml *x, const char **slots)
{
    size_t count = xx_xml_attribute_count(x), cap = 16, i;
    while (cap < count * 2U) cap *= 2U;
    if (cap > XML_ATTR_HASH) return false;
    xx_rt_memset(slots, 0, cap * sizeof(*slots));
    for (i = 0; i < count; ++i) {
        const char *name = xx_xml_attribute_at(x, i)->name, *c = name; uint32_t hash = 2166136261U; size_t slot;
        while (*c) { hash ^= (uint8_t)*c++; hash *= 16777619U; }
        slot = hash & (cap - 1U);
        while (slots[slot]) { if (!xx_rt_strcmp(slots[slot], name)) return false; slot = (slot + 1U) & (cap - 1U); }
        slots[slot] = name;
    }
    return true;
}

static bool xml_ascii_equal_ci(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
    }
    return !*a && !*b;
}

/* Check the declaration against the actual byte order before parsing. */
static bool xml_encoding_allowed(const uint8_t *data, size_t size, int order, bool bom)
{
    size_t i = 0, end, len; char key[24], value[40], quote; bool seen = false, version = false, standalone = false;
    if (size >= 3 && data[0] == 0xef && data[1] == 0xbb && data[2] == 0xbf) i = 3;
    if (size - i < 5 || xx_rt_memcmp(data + i, "<?xml", 5)) return true;
    if (size - i < 6 || (data[i+5] != ' ' && data[i+5] != '\t' && data[i+5] != '\r' && data[i+5] != '\n')) return false;
    i += 5;
    while (i < size) {
        while (i < size && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) ++i;
        if (size - i >= 2 && data[i] == '?' && data[i+1] == '>') return version;
        end = i; while (end < size && ((data[end] >= 'a' && data[end] <= 'z') || (data[end] >= 'A' && data[end] <= 'Z'))) ++end;
        len = end - i; if (!len || len >= sizeof(key)) return false;
        xx_rt_memcpy(key, data + i, len); key[len] = 0; i = end;
        while (i < size && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) ++i;
        if (i >= size || data[i++] != '=') return false;
        while (i < size && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) ++i;
        if (i >= size || (data[i] != '\'' && data[i] != '"')) return false;
        quote = (char)data[i++]; end = i; while (end < size && data[end] != (uint8_t)quote) ++end;
        len = end - i; if (end >= size || len >= sizeof(value)) return false;
        xx_rt_memcpy(value, data + i, len); value[len] = 0; i = end + 1U;
        if (!xx_rt_strcmp(key, "version")) {
            if (version || seen || standalone || xx_rt_strcmp(value, "1.0")) return false;
            version = true;
        } else if (!xx_rt_strcmp(key, "standalone")) {
            if (!version || standalone || (xx_rt_strcmp(value, "yes") && xx_rt_strcmp(value, "no"))) return false;
            standalone = true;
        } else if (!xx_rt_strcmp(key, "encoding")) {
            if (!version || seen || standalone) return false;
            seen = true;
            if (xml_ascii_equal_ci(value, "UTF-8")) { if (order) return false; }
            else if (xml_ascii_equal_ci(value, "UTF-16LE")) { if (order != 1) return false; }
            else if (xml_ascii_equal_ci(value, "UTF-16BE")) { if (order != 2) return false; }
            else if (xml_ascii_equal_ci(value, "UTF-16")) { if (!order || (order == 2 && !bom)) return false; }
            else return false;
        } else return false;
        if (i < size && data[i] != ' ' && data[i] != '\t' && data[i] != '\r' && data[i] != '\n' && data[i] != '?') return false;
    }
    return false;
}

static bool xml_parts(const char *src, char sep, char out[][129], int max, int *count)
{
    const char *p = src, *start;
    int n = 0;
    size_t len;
    if (!src || !*src) return false;
    while (*p) {
        start = p; while (*p && *p != sep) ++p;
        len = (size_t)(p - start);
        if (!len || len > 128 || n == max) return false;
        xx_rt_memcpy(out[n], start, len); out[n++][len] = 0;
        if (*p) { ++p; if (!*p) return false; }
    }
    *count = n;
    return true;
}

static bool xml_name(const char *name, char prefix[128], const char **local)
{
    const char *colon = xx_rt_strchr(name, ':'); size_t n;
    prefix[0] = 0; *local = name;
    if (!colon) return *name != 0;
    n = (size_t)(colon - name);
    if (!n || n >= 128 || !colon[1] || xx_rt_strchr(colon + 1, ':')) return false;
    xx_rt_memcpy(prefix, name, n); prefix[n] = 0; *local = colon + 1; return true;
}

static const char *xml_uri(const XmlBinding *bindings, int count, const char *prefix)
{
    int i;
    if (!xx_rt_strcmp(prefix, "xml")) return "http://www.w3.org/XML/1998/namespace";
    if (!xx_rt_strcmp(prefix, "xmlns")) return NULL;
    for (i = count - 1; i >= 0; --i) if (!xx_rt_strcmp(bindings[i].prefix, prefix)) return *prefix && !bindings[i].uri[0] ? NULL : bindings[i].uri;
    return *prefix ? NULL : "";
}

static bool json_append(char *out, size_t cap, size_t *at, const char *s, bool quoted)
{
    const unsigned char *p = (const unsigned char *)s;
    static const char hex[] = "0123456789abcdef";
    if (quoted) { if (*at >= cap) return false; out[(*at)++] = '"'; }
    while (*p) {
        unsigned c = *p++; size_t need = (c < 32 ? 6U : (c == '"' || c == '\\' ? 2U : 1U));
        if (need > cap - *at) return false;
        if (c < 32) { out[(*at)++] = '\\'; out[(*at)++] = 'u'; out[(*at)++] = '0'; out[(*at)++] = '0'; out[(*at)++] = hex[c >> 4]; out[(*at)++] = hex[c & 15U]; }
        else { if (need == 2) out[(*at)++] = '\\'; out[(*at)++] = (char)c; }
    }
    if (quoted) { if (*at >= cap) return false; out[(*at)++] = '"'; }
    return true;
}

static char *xml_extract(const uint8_t *data, size_t size, const char *ns, const char *path, const char *field_list, xx_pd_struct *pd)
{
    xx_xml x; XmlBinding *bindings = NULL; XmlField *fields = NULL; const char **attribute_slots = NULL;
    char paths[16][129], field_names[XML_FIELDS][129], prefix[128];
    const char *local, *uri, *text; char *out = NULL;
    int np = 0, nf = 0, nb = 0, roots = 0, parents = 0, active = -1, active_depth = 0, i;
    bool matches[XML_DEPTH + 1] = {false}, nested = false, ok = false; size_t len, at = 0;
    if (!data || !size || size > XML_LIMIT || !ns || xx_rt_strlen(ns) > 512 || !path || xx_rt_strlen(path) > 512 || !field_list || xx_rt_strlen(field_list) > 1024 ||
        !xml_parts(path, '/', paths, 16, &np) || !xml_parts(field_list, ',', field_names, XML_FIELDS, &nf) || !xml_utf8(data, size)) return NULL;
    bindings = (XmlBinding *)xx_mem_calloc(XML_BINDINGS, sizeof(*bindings)); fields = (XmlField *)xx_mem_calloc(XML_FIELDS, sizeof(*fields));
    attribute_slots = (const char **)xx_mem_alloc(2U * XML_ATTR_HASH * sizeof(*attribute_slots));
    if (!bindings || !fields || !attribute_slots) goto done;
    for (i = 0; i < nf; ++i) xx_rt_memcpy(fields[i].name, field_names[i], xx_rt_strlen(field_names[i]) + 1U);
    if (size >= 3 && data[0] == 0xef && data[1] == 0xbb && data[2] == 0xbf) { data += 3; size -= 3; }
    xx_xml_init(&x, data, size); matches[0] = true;
    while (!xx_pd_is_stopped(pd)) {
        size_t previous = x.position; int depth; xx_xml_type_t type;
        if (!xx_xml_next(&x)) break;
        depth = xx_xml_depth(&x); type = xx_xml_type(&x);
        if (type == XX_XML_DOCTYPE) goto cleanup;
        if (type == XX_XML_PI && xx_xml_text(&x) &&
            (xx_xml_text(&x)[0] == 'x' || xx_xml_text(&x)[0] == 'X') &&
            (xx_xml_text(&x)[1] == 'm' || xx_xml_text(&x)[1] == 'M') &&
            (xx_xml_text(&x)[2] == 'l' || xx_xml_text(&x)[2] == 'L') &&
            (!xx_xml_text(&x)[3] || xx_xml_text(&x)[3] == ' ' || xx_xml_text(&x)[3] == '\t' || xx_xml_text(&x)[3] == '\r' || xx_xml_text(&x)[3] == '\n')) {
            if (previous != 0 || xx_rt_strncmp(xx_xml_text(&x), "xml", 3)) goto cleanup;
        }
        if (type == XX_XML_START) {
            size_t a; if (x.self_closing) ++depth;
            if (depth < 1 || depth > XML_DEPTH || !xml_unique_attributes(&x, attribute_slots) || !xml_name(xx_xml_name(&x), prefix, &local)) goto cleanup;
            if (depth == 1 && ++roots != 1) goto cleanup;
            for (a = 0; a < xx_xml_attribute_count(&x); ++a) {
                const xx_xml_attribute *attr = xx_xml_attribute_at(&x, a); const char *key = NULL;
                if (!xx_rt_strcmp(attr->name, "xmlns")) key = "";
                else if (!xx_rt_strncmp(attr->name, "xmlns:", 6)) key = attr->name + 6;
                if (key) {
                    size_t kl = xx_rt_strlen(key), vl = xx_rt_strlen(attr->value); int j;
                    if (kl >= sizeof(bindings[0].prefix) || vl >= sizeof(bindings[0].uri) || nb == XML_BINDINGS || (*attr->name && !*key && xx_rt_strcmp(attr->name, "xmlns")) ||
                        !xx_rt_strcmp(key, "xmlns") || (*key && !vl) ||
                        (!xx_rt_strcmp(key, "xml") && xx_rt_strcmp(attr->value, "http://www.w3.org/XML/1998/namespace")) ||
                        (xx_rt_strcmp(key, "xml") && !xx_rt_strcmp(attr->value, "http://www.w3.org/XML/1998/namespace")) ||
                        !xx_rt_strcmp(attr->value, "http://www.w3.org/2000/xmlns/")) goto cleanup;
                    for (j = nb - 1; j >= 0 && bindings[j].depth == depth; --j) if (!xx_rt_strcmp(bindings[j].prefix, key)) goto cleanup;
                    xx_rt_memcpy(bindings[nb].prefix, key, kl + 1U); xx_rt_memcpy(bindings[nb].uri, attr->value, vl + 1U); bindings[nb++].depth = depth;
                }
            }
            /* Attributes must have declared prefixes. Unprefixed attributes do not inherit the default namespace. */
            {
                size_t cap = 16, k, ac = xx_xml_attribute_count(&x);
                const char **locals = attribute_slots, **uris = attribute_slots + XML_ATTR_HASH;
                while (cap < ac * 2U) cap *= 2U;
                xx_rt_memset(locals, 0, cap * sizeof(*locals));
                xx_rt_memset(uris, 0, cap * sizeof(*uris));
                for (k = 0; k < ac; ++k) {
                    const xx_xml_attribute *attr = xx_xml_attribute_at(&x, k); const char *alocal, *auri, *c; char aprefix[128]; uint32_t hash = 2166136261U; size_t slot;
                    if (!xx_rt_strcmp(attr->name, "xmlns") || !xx_rt_strncmp(attr->name, "xmlns:", 6)) continue;
                    if (!xml_name(attr->name, aprefix, &alocal)) goto cleanup;
                    auri = *aprefix ? xml_uri(bindings, nb, aprefix) : ""; if (!auri) goto cleanup;
                    for (c = auri; *c; ++c) { hash ^= (uint8_t)*c; hash *= 16777619U; }
                    hash ^= 0xffU; hash *= 16777619U;
                    for (c = alocal; *c; ++c) { hash ^= (uint8_t)*c; hash *= 16777619U; }
                    slot = hash & (cap - 1U);
                    while (locals[slot]) { if (!xx_rt_strcmp(locals[slot], alocal) && !xx_rt_strcmp(uris[slot], auri)) goto cleanup; slot = (slot + 1U) & (cap - 1U); }
                    locals[slot] = alocal; uris[slot] = auri;
                }
            }
            uri = xml_uri(bindings, nb, prefix); if (!uri) goto cleanup;
            matches[depth] = depth <= np && matches[depth - 1] && !xx_rt_strcmp(local, paths[depth - 1]) && !xx_rt_strcmp(uri, ns);
            if (active >= 0) nested = true;
            if (depth == np && matches[depth] && ++parents != 1) goto cleanup;
            if (depth == np + 1 && matches[np] && !xx_rt_strcmp(uri, ns)) {
                for (i = 0; i < nf; ++i) if (!xx_rt_strcmp(local, fields[i].name)) {
                    if (fields[i].seen) goto cleanup;
                    active = i; active_depth = depth; nested = false; fields[i].value[0] = 0; fields[i].units = 0; break;
                }
            }
            if (x.self_closing) {
                if (active >= 0 && active_depth == depth) { fields[active].seen = true; active = -1; }
                while (nb && bindings[nb - 1].depth == depth) --nb;
                matches[depth] = false;
            }
        } else if (type == XX_XML_TEXT) {
            text = xx_xml_text(&x);
            if (!depth) { for (; *text; ++text) if (*text != ' ' && *text != '\t' && *text != '\r' && *text != '\n') goto cleanup; }
            if (active >= 0 && !nested && depth == active_depth) {
                size_t bytes = xx_rt_strlen(text), units = xml_utf16_units(text);
                len = xx_rt_strlen(fields[active].value);
                if (units > XML_VALUE - fields[active].units || bytes > XML_VALUE_BYTES - len) goto cleanup;
                fields[active].units += units; xx_rt_memcpy(fields[active].value + len, text, bytes + 1U);
            }
        } else if (type == XX_XML_END) {
            ++depth;
            if (active >= 0 && depth == active_depth) {
                if (!nested) {
                    char *v = fields[active].value; size_t l = xx_rt_strlen(v), first = 0;
                    while (first < l && (v[first] == ' ' || v[first] == '\n' || v[first] == '\r' || v[first] == '\t')) ++first;
                    while (l > first && (v[l-1] == ' ' || v[l-1] == '\n' || v[l-1] == '\r' || v[l-1] == '\t')) --l;
                    xx_rt_memmove(v, v + first, l - first); v[l-first] = 0; fields[active].seen = true;
                }
                active = -1;
            }
            while (nb && bindings[nb - 1].depth == depth) --nb;
            if (depth >= 0 && depth <= XML_DEPTH) matches[depth] = false;
        }
    }
    if (xx_xml_failed(&x) || xx_pd_is_stopped(pd) || roots != 1 || parents != 1) goto cleanup;
    out = (char *)xx_mem_alloc((XML_VALUE_BYTES * 6U + 300U) * XML_FIELDS + 4U); if (!out) goto cleanup;
    out[at++] = '{';
    for (i = 0; i < nf; ++i) if (fields[i].seen) {
        size_t cap = (XML_VALUE_BYTES * 6U + 300U) * XML_FIELDS + 3U;
        if (at > 1) out[at++] = ',';
        if (!json_append(out, cap, &at, fields[i].name, true) || at >= cap) goto cleanup;
        out[at++] = ':';
        if (!json_append(out, cap, &at, fields[i].value, true)) goto cleanup;
    }
    out[at++] = '}'; out[at] = 0; ok = true;
cleanup:
    xx_xml_cleanup(&x);
done:
    xx_mem_free(attribute_slots); xx_mem_free(bindings); xx_mem_free(fields);
    if (!ok) { xx_mem_free(out); out = NULL; }
    return out;
}

JSVal die_engine_xml_fields(DieEngine *engine, JSCtx *ctx, int argc, JSVal *argv, bool archive)
{
    const char *member = NULL, *ns, *path, *fields, *selected = NULL;
    uint8_t *data = NULL, *converted = NULL; size_t size = 0, converted_size = 0, i, count = 0; char *json = NULL; JSVal result = js_str(ctx, "");
    int shift = archive ? 1 : 0;
    if (engine->bStop || xx_pd_is_stopped(engine->pd) || argc < 3 + shift) return result;
    for (i = 0; i < (size_t)(3 + shift); ++i) if (argv[i].tag != JT_STR || !js_str_data(argv[i]) || xx_rt_strlen(js_str_data(argv[i])) != js_str_len(argv[i])) return result;
    ns = js_str_data(argv[shift]); path = js_str_data(argv[shift+1]); fields = js_str_data(argv[shift+2]);
    if (archive) {
        const xx_list_s *names; xx_archive_record_state *state; uint64_t expected = UINT64_MAX, crc = UINT64_MAX, visited = 0;
        if (!engine->bHasZip || engine->zip.is_split || engine->zip.is_zip64) return result;
        member = js_str_data(argv[0]); if (!*member || xx_rt_strlen(member) > 256) return result;
        names = xx_zip_get_record_names(&engine->zip); if (!names || names->count != engine->zip.number_of_records || names->count > 20000U) return result;
        for (i = 0; i < names->count; ++i) {
            const char *name = *(const char **)xx_list_at(names, i); size_t nl = xx_rt_strlen(name), ml = xx_rt_strlen(member); bool match = false;
            if (*member == '.' && nl >= ml) { size_t k; match = true; for (k = 0; k < ml; ++k) { unsigned char a = name[nl-ml+k], b = member[k]; if (a >= 'A' && a <= 'Z') a += 32; if (b >= 'A' && b <= 'Z') b += 32; if (a != b) match = false; } }
            else match = !xx_rt_strcmp(name, member);
            if (match && nl && name[nl-1] != '/') { selected = name; if (++count > 1) return result; }
        }
        if (count != 1) return result;
        state = xx_zip_create_archive_records_reading(&engine->zip.format, NULL, engine->pd);
        while (state && state->has_record && visited++ < names->count && !xx_pd_is_stopped(engine->pd)) {
            const xx_archive_record *rec = xx_zip_get_current_archive_record(&engine->zip.format, state);
            const char *name = xx_archive_record_get_original_name(rec); char *owned = NULL; bool found;
            if (!name) { const wchar_t *wide = xx_archive_record_get_original_name_w(rec); if (wide) owned = xx_str_unicode_to_utf8(wide); name = owned; }
            found = name && !xx_rt_strcmp(name, selected); xx_str_free(owned);
            if (found) { expected = xx_archive_record_get_meta_u64(rec, XX_META_ID_UNCOMPRESSED_SIZE, UINT64_MAX); crc = xx_archive_record_get_meta_u64(rec, XX_META_ID_CRC32, UINT64_MAX); break; }
            if (!xx_zip_archive_record_move_to_next(&engine->zip.format, state, engine->pd)) break;
        }
        if (state) xx_zip_free_archive_records_reading(&engine->zip.format, state);
        if (!expected || expected > XML_LIMIT || crc > UINT32_MAX || !xx_zip_read_file_bounded(&engine->zip, selected, XML_LIMIT, XML_LIMIT, false, &data, &size, engine->pd) || size != expected || xx_crc32(XX_CRC_TYPE_CRC32, data, size) != (uint32_t)crc) goto done;
    } else {
        int64_t n = xx_io_total_size(engine->device);
        if (n <= 0 || n > XML_LIMIT || xx_pd_is_stopped(engine->pd)) return result;
        size = (size_t)n; data = (uint8_t *)xx_mem_alloc(size);
        if (!data || !xx_io_read_at(engine->device, 0, data, size)) goto done;
    }
    {
        int order = xml_utf16_order(data, size);
        if (order) {
            bool bom = size >= 2 && ((data[0] == 0xff && data[1] == 0xfe) || (data[0] == 0xfe && data[1] == 0xff));
            converted = xml_utf16_to_utf8(data, size, order, &converted_size);
            if (!converted || !xml_encoding_allowed(converted, converted_size, order, bom)) goto done;
            json = xml_extract(converted, converted_size, ns, path, fields, engine->pd);
        } else {
            if (!xml_encoding_allowed(data, size, 0, false)) goto done;
            json = xml_extract(data, size, ns, path, fields, engine->pd);
        }
    }
    if (json && !engine->bStop && !xx_pd_is_stopped(engine->pd)) { js_release(ctx, result); result = js_str(ctx, json); }
done:
    xx_mem_free(json); xx_mem_free(converted); xx_mem_free(data); return result;
}
