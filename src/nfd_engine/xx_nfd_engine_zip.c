/* Copyright (c) 2019-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ZIP container and package metadata from SpecAbstract/modules/nfd_{zip,jar,apk}.cpp.
 */
#include "xx_nfd_engine_archive.h"
#include "xxfclib/formats/installer/apk/xx_apk.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#define NFD_ZIP_ENTRIES 20000U

typedef struct {
    unsigned count, minimum;
    bool encrypted, fallback;
    bool manifest, android, jetpack, kotlin, app, meta;
    const xx_nfd_table *rules;
    const xx_nfd_basic_info **matches;
    size_t match_count;
    char shell_version[64];
} zip_info;

static bool same(const char *a, const char *b) { return xx_rt_strcmp(a, b) == 0; }

static bool zip_put(xx_nfd_binary_state *state, xx_nfd_result_group group, const char *type, const char *token, const char *version, const char *info,
                    xx_pd_struct *pd)
{
    return xx_nfd_pending_put(state, group, token, xx_nfd_record_type_name(type), xx_nfd_record_name(token), version, info, false, false, false, pd);
}

static void add_entry(zip_info *info, unsigned needed, unsigned flags, unsigned method)
{
    ++info->count;
    if ((needed & 255) > info->minimum) info->minimum = needed & 255;
    info->encrypted |= (flags & 1) != 0 || method == 99;
}

/* Some data-descriptor and local ZIP64 variants are rejected by the normal
 * reader. Accept only a complete single-disk directory backed by matching
 * local headers. Never infer a payload size from the untrusted local fields. */
static bool verify_directory(xx_nfd_binary_state *state, zip_info *info, xx_pd_struct *pd)
{
    const int64_t size = state->region->size;
    int tail_size = size > 65557 ? 65557 : (int)size;
    int pos;
    uint8_t *tail = xx_rt_malloc((size_t)tail_size), *directory = NULL;
    unsigned count, i;
    size_t cursor = 0, bytes;
    uint64_t base;
    bool valid = false;
    if (!tail) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ZIP tail");
        return false;
    }
    if (!xx_io_read_at(state->device, size - tail_size, tail, (size_t)tail_size)) goto done;
    for (pos = tail_size - 22; pos >= 0; --pos)
        if (le32(tail + pos) == 0x06054b50 && le16(tail + pos + 20) == tail_size - pos - 22) break;
    if (pos < 0 || le32(tail + pos + 4)) goto done;
    count = le16(tail + pos + 10);
    bytes = le32(tail + pos + 12);
    base = le32(tail + pos + 16);
    if (count > NFD_ZIP_ENTRIES || count != le16(tail + pos + 8) || bytes > 4194304 || bytes < count * 46 || base + bytes != (uint64_t)(size - tail_size + pos))
        goto done;
    if (bytes) {
        directory = xx_rt_malloc(bytes);
        if (!directory) {
            xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ZIP directory");
            goto done;
        }
        if (!xx_io_read_at(state->device, (int64_t)base, directory, bytes)) goto done;
    }
    for (i = 0; i < count; ++i) {
        const uint8_t *d = directory + cursor;
        uint8_t local[30];
        size_t namesz, step;
        uint64_t off, data;
        if (xx_pd_is_stopped(pd) || bytes - cursor < 46 || le32(d) != 0x02014b50 || le16(d + 34)) goto done;
        namesz = le16(d + 28);
        step = 46 + namesz + le16(d + 30) + le16(d + 32);
        off = le32(d + 42);
        if (step > bytes - cursor || !span(off, 30, base) || le32(d + 20) == UINT32_MAX || !xx_io_read_at(state->device, (int64_t)off, local, 30) ||
            le32(local) != 0x04034b50 || le16(local + 8) != le16(d + 10) || le16(local + 26) != namesz)
            goto done;
        data = off + 30 + namesz + le16(local + 28);
        if (!span(data, le32(d + 20), base) || namesz > (size_t)tail_size) goto done;
        if (namesz && (!xx_io_read_at(state->device, (int64_t)off + 30, tail, namesz) || xx_rt_memcmp(tail, d + 46, namesz))) goto done;
        add_entry(info, le16(d + 6), le16(d + 8), le16(d + 10));
        cursor += step;
    }
    valid = cursor == bytes;
    info->fallback = valid;
done:
    xx_rt_free(directory);
    xx_rt_free(tail);
    return valid;
}

static bool already_matched(const zip_info *info, const char *name)
{
    size_t i;
    for (i = 0; i < info->match_count; ++i)
        if (same(info->matches[i]->record_name, name)) return true;
    return false;
}

static void inspect_name(zip_info *info, const char *name)
{
    size_t i, n = xx_rt_strlen(name);
    const char *shell;
    const xx_nfd_string_row *rows;
    info->manifest |= same(name, "META-INF/MANIFEST.MF");
    info->app |= same(name, "docProps/app.xml");
    info->meta |= same(name, "meta.xml");
    if (!info->rules) return;
    info->android |= same(name, "AndroidManifest.xml");
    info->jetpack |= same(name, "META-INF/androidx.core_core.version");
    info->kotlin |= same(name, "META-INF/androidx.core_core-ktx.version") || same(name, "kotlin/kotlin.kotlin_builtins");
    rows = (const xx_nfd_string_row *)info->rules->rows;
    for (i = 0; i < info->rules->row_count; ++i)
        if (xx_nfd_string_match(rows + i, name, n) && !already_matched(info, rows[i].basic.record_name)) info->matches[info->match_count++] = &rows[i].basic;
    /* The only APK expression in g_APK_fileExp_records is assets/(.*).bal. */
    if ((shell = xx_rt_strstr(name, "assets/")) && shell[7] && xx_rt_strstr(shell + 8, "bal") && !already_matched(info, "BASIC4ANDROID")) {
        const xx_nfd_table *exp = xx_nfd_find_table("g_APK_fileExp_records", XX_NFD_TABLE_STRING);
        if (exp && exp->row_count) info->matches[info->match_count++] = &((const xx_nfd_string_row *)exp->rows)->basic;
    }
    if (!info->shell_version[0] && (shell = xx_rt_strstr(name, "/libshella-"))) {
        const char *end;
        shell += 11;
        end = xx_rt_strstr(shell, ".so");
        if (end && (size_t)(end - shell) < sizeof(info->shell_version)) xx_rt_memcpy(info->shell_version, shell, (size_t)(end - shell));
    }
}

static bool inspect_records(xx_zip *zip, zip_info *info, xx_pd_struct *pd)
{
    xx_archive_record_state *it;
    if (!xx_format_handle_base_info(&zip->format, pd) || zip->directory_damaged) return false;
    if (xx_pd_is_stopped(pd)) {
        xx_pd_stop(pd);
        return false;
    }
    if (!zip->number_of_records) return zip->eocd_offset >= 0 && zip->cd_size == 0;
    it = xx_zip_create_archive_records_reading(&zip->format, NULL, pd);
    if (!it) return false;
    while (it->has_record) {
        const xx_archive_record *rec = xx_zip_get_current_archive_record(&zip->format, it);
        const char *name;
        char *converted = NULL;
        if (xx_pd_is_stopped(pd)) {
            xx_pd_stop(pd);
            break;
        }
        if (!rec) break;
        add_entry(info, (unsigned)xx_archive_record_get_meta_u64(rec, XX_META_ID_VERSION_NEEDED, 0),
                  (unsigned)xx_archive_record_get_meta_u64(rec, XX_META_ID_FLAGS, 0),
                  (unsigned)xx_archive_record_get_meta_u64(rec, XX_META_ID_COMPRESSION_METHOD, 0));
        name = xx_archive_record_get_original_name(rec);
        if (!name) {
            const wchar_t *wide = xx_archive_record_get_original_name_w(rec);
            if (wide) name = converted = xx_str_unicode_to_utf8(wide);
        }
        if (name) inspect_name(info, name);
        xx_str_free(converted);
        /* Poll once per entry above, without creating a progress level for every name. */
        if (info->count == NFD_ZIP_ENTRIES || !xx_zip_archive_record_move_to_next(&zip->format, it, NULL)) break;
    }
    xx_zip_free_archive_records_reading(&zip->format, it);
    return info->count == NFD_ZIP_ENTRIES || info->count == zip->number_of_records;
}

/* Only small named metadata fields are read, never arbitrary members. */
static char *metadata(xx_zip *zip, const char *name, size_t max, xx_pd_struct *pd)
{
    uint8_t *bytes = NULL;
    size_t n = 0;
    char *text = NULL;
    if (!xx_pd_is_stopped(pd) && xx_zip_read_file_bounded(zip, name, max, max, false, &bytes, &n, pd) && n && n <= max) {
        text = xx_rt_malloc(n + 1);
        if (text) {
            xx_rt_memcpy(text, bytes, n);
            text[n] = 0;
        } else
            xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ZIP metadata");
    }
    xx_mem_free(bytes);
    return text;
}

static void field(const char *text, const char *start, const char *stop, char *out, size_t cap)
{
    const char *p = xx_rt_strstr(text, start);
    const char *end;
    size_t n;
    *out = 0;
    if (!p) return;
    p += xx_rt_strlen(start);
    end = stop ? xx_rt_strstr(p, stop) : NULL;
    if (stop && !end) return;
    n = 0;
    while (n + 1 < cap && p[n] && p[n] != '\n' && p[n] != '\r' && (!end || p + n < end))
        ++n;
    xx_rt_memcpy(out, p, n);
    out[n] = 0;
}

static bool office_metadata(xx_nfd_binary_state *state, xx_zip *zip, const zip_info *info, xx_pd_struct *pd)
{
    char *text = info->app ? metadata(zip, "docProps/app.xml", 16384, pd) : NULL;
    bool ok = true;
    if (text) {
        char app[96], version[96];
        const char *name = "MICROSOFTOFFICE";
        field(text, "<Application>", "</Application>", app, sizeof(app));
        field(text, "<AppVersion>", "</AppVersion>", version, sizeof(version));
        if (same(app, "Microsoft Office Word"))
            name = "MICROSOFTOFFICEWORD";
        else if (same(app, "Microsoft Excel") || same(app, "SheetJS"))
            name = "MICROSOFTEXCEL";
        else if (same(app, "Microsoft Visio"))
            name = "MICROSOFTVISIO";
        ok = zip_put(state, XX_NFD_GROUP_FORMAT, "FORMAT", name, version, same(app, "SheetJS") ? "SheetJS" : "", pd);
        xx_rt_free(text);
    }
    text = ok && info->meta ? metadata(zip, "meta.xml", 16384, pd) : NULL;
    if (text) {
        if (xx_rt_strstr(text, ":opendocument:")) ok = zip_put(state, XX_NFD_GROUP_FORMAT, "FORMAT", "OPENDOCUMENT", "", "", pd);
        xx_rt_free(text);
    }
    return ok;
}

static bool jar_metadata(xx_nfd_binary_state *state, xx_zip *zip, const zip_info *info, xx_pd_struct *pd)
{
    static const struct {
        const char *vendor, *name;
    } vendors[] = {{"(Apple Inc.)", "APPLEJDK"},
                   {"(IBM Corporation)", "IBMJDK"},
                   {"(AdoptOpenJdk)", "OPENJDK"},
                   {"(JetBrains s.r.o)", "JETBRAINS"},
                   {"(Jeroen Frijters)", "IKVMDOTNET"},
                   {"(BEA Systems, Inc.)", "BEAWEBLOGIC"},
                   {"(Sun Microsystems Inc.)", NULL},
                   {"(The FreeBSD Foundation)", NULL},
                   {"(Oracle Corporation)", NULL},
                   {"(Google Inc.)", NULL},
                   {"(Alibaba)", NULL}};
    char *text, created[256], version[128];
    size_t i;
    if (!zip_put(state, XX_NFD_GROUP_OPERATION_SYSTEM, "OPERATIONSYSTEM", "UNKNOWN", "", "NOEXEC, Data, Archive", pd)) return false;
    text = info->manifest ? metadata(zip, "META-INF/MANIFEST.MF", 262144, pd) : NULL;
    if (!text) return true;
    field(text, "Created-By: ", NULL, created, sizeof(created));
    field(text, "Build-Jdk: ", NULL, version, sizeof(version));
    xx_rt_free(text);
    for (i = 0; i < sizeof(vendors) / sizeof(vendors[0]); ++i)
        if (xx_rt_strstr(created, vendors[i].vendor)) {
            if (vendors[i].name && !zip_put(state, XX_NFD_GROUP_TOOL, "TOOL", vendors[i].name, "", "", pd)) return false;
            if (!*version && !same(vendors[i].vendor, "(AdoptOpenJdk)")) field(created, "", " ", version, sizeof(version));
        }
    return !*version || zip_put(state, XX_NFD_GROUP_TOOL, "TOOL", "JDK", version, "", pd);
}

typedef struct {
    unsigned compile, minimum, target, platform;
    char codename[48], build[48];
} sdk_levels;

/* XBinary::getAndroidVersionFromApi follows the target platform. The SDK
 * tool record uses the compiler's API level when available. */
static const char *android_version(const sdk_levels *levels)
{
    static const char *const names[] = {
        "",      "1.0",         "1.1",         "1.5",   "1.6",   "2.0",   "2.0.1",     "2.1",  "2.2.X", "2.3-2.3.2", "2.3.3-2.3.7", "3.0", "3.1",
        "3.2.X", "4.0.1-4.0.2", "4.0.3-4.0.4", "4.1.X", "4.2.X", "4.3.X", "4.4-4.4.4", "4.4W", "5.0",   "5.1",       "6.0",         "7.0", "7.1",
        "8.0",   "8.1",         "9.0",         "10.0",  "11.0",  "12.0",  "12.1",      "13.0", "14.0",  "15.0",      "16.0",        "17.0"};
    unsigned api = levels->target ? levels->target : levels->minimum ? levels->minimum : levels->compile ? levels->compile : levels->platform;
    if (levels->codename[0]) return levels->codename;
    if (levels->build[0]) return levels->build;
    return api < sizeof(names) / sizeof(names[0]) ? names[api] : "Unknown";
}

static void platform_name(char *out, const char *name)
{
    unsigned v = 0;
    const char *p = name;
    while (*p >= '0' && *p <= '9' && v <= 15)
        v = v * 10 + (unsigned)(*p++ - '0');
    if (v && v <= 15 && (!*p || *p == '.')) xx_rt_snprintf(out, 48, "%s", name);
}

static bool sdk_attribute(void *context, bool start, const char *name, const xx_apk_xml_attribute *attrs, size_t count)
{
    size_t i;
    sdk_levels *levels = context;
    if (!start) return true;
    for (i = 0; i < count; ++i) {
        const xx_apk_xml_attribute *a = attrs + i;
        if (!a->name) continue;
        if (same(name, "manifest")) {
            if (same(a->name, "platformBuildVersionCode") && (a->type == 16 || a->type == 17) && a->data <= 40) levels->platform = a->data;
            if (a->text && same(a->name, "platformBuildVersionName")) platform_name(levels->build, a->text);
            if (a->text && same(a->name, "compileSdkVersionCodename")) platform_name(levels->codename, a->text);
        }
        if (!a->namespace_uri || !same(a->namespace_uri, "http://schemas.android.com/apk/res/android") || (a->type != 16 && a->type != 17) || !a->data ||
            a->data > 40)
            continue;
        if (same(name, "manifest") && same(a->name, "compileSdkVersion")) levels->compile = a->data;
        if (same(name, "uses-sdk") && same(a->name, "minSdkVersion")) levels->minimum = a->data;
        if (same(name, "uses-sdk") && same(a->name, "targetSdkVersion")) levels->target = a->data;
    }
    return true;
}

/* Identify the advertised signature scheme from the envelope IDs. This is
 * strictly a format check; the contents of signature blocks are skipped. */
static bool apk_blocks(xx_nfd_binary_state *state, int64_t cd, xx_pd_struct *pd)
{
    uint8_t footer[24], item[12];
    uint64_t len, pos, end;
    unsigned count = 0;
    bool v2 = false, v3 = false, walle = false, play = false;
    if (cd < 32 || !xx_io_read_at(state->device, cd - 24, footer, 24) || xx_rt_memcmp(footer + 8, "APK Sig Block 42", 16)) return true;
    len = le64(footer);
    if (len < 24 || len > (uint64_t)cd - 8) return true;
    pos = (uint64_t)cd - len;
    end = (uint64_t)cd - 24;
    if (xx_io_get_u64(state->device, (int64_t)pos - 8, false) != len) return true;
    while (pos < end) {
        if (xx_pd_is_stopped(pd)) return false;
        if (++count > 4096 || end - pos < 12 || !xx_io_read_at(state->device, (int64_t)pos, item, 12)) return true;
        len = le64(item);
        if (len < 4 || len > end - pos - 8) return true;
        switch (le32(item + 8)) {
            case 0x7109871a: v2 = true; break;
            case 0xf05368c0: v3 = true; break;
            case 0x71777777: walle = true; break;
            case 0x2146444e: play = true; break;
        }
        pos += 8 + len;
    }
    return (!(v2 || v3) || zip_put(state, XX_NFD_GROUP_SIGN_TOOL, "SIGNTOOL", "APKSIGNATURESCHEME", v2 ? "v2" : "v3", "", pd)) &&
           (!walle || zip_put(state, XX_NFD_GROUP_TOOL, "TOOL", "WALLE", "", "", pd)) &&
           (!play || zip_put(state, XX_NFD_GROUP_TOOL, "TOOL", "GOOGLEPLAY", "", "", pd));
}

static bool apk_metadata(xx_nfd_binary_state *state, xx_zip *zip, const zip_info *info, xx_pd_struct *pd)
{
    size_t i, bytes = 0;
    uint8_t *manifest = NULL;
    sdk_levels levels = {0};
    unsigned api;
    if (!info->android) return true;
    if (!zip_put(state, XX_NFD_GROUP_LANGUAGE, "LANGUAGE", info->kotlin ? "KOTLIN" : "JAVA", "", "", pd) || !apk_blocks(state, zip->cd_offset, pd))
        return false;
    if (xx_zip_read_file_bounded(zip, "AndroidManifest.xml", 1048576, 1048576, false, &manifest, &bytes, pd) &&
        !xx_apk_visit_binary_xml(manifest, bytes, sdk_attribute, &levels))
        xx_rt_memset(&levels, 0, sizeof(levels));
    xx_mem_free(manifest);
    if (!zip_put(state, XX_NFD_GROUP_OPERATION_SYSTEM, "OPERATIONSYSTEM", "ANDROID", android_version(&levels), "Universal, Data, Package", pd)) return false;
    api = levels.compile ? levels.compile : levels.minimum ? levels.minimum : levels.target;
    if (api) {
        char version[24];
        xx_rt_snprintf(version, sizeof(version), "API %u", api);
        if (!zip_put(state, XX_NFD_GROUP_TOOL, "TOOL", "ANDROIDSDK", version, "", pd)) return false;
    }
    if (info->jetpack) {
        char *data = metadata(zip, "META-INF/androidx.core_core.version", 1024, pd);
        if (data) {
            char version[96];
            bool added;
            field(data, "", NULL, version, sizeof(version));
            xx_rt_free(data);
            added = zip_put(state, XX_NFD_GROUP_LIBRARY, "LIBRARY", "ANDROIDJETPACK", version, "", pd);
            if (!added) return false;
        }
    }
    for (i = 0; i < info->match_count; ++i) {
        const xx_nfd_basic_info *rule = info->matches[i];
        const char *version = NULL;
        char dog[96];
        xx_nfd_result_group group = same(rule->record_type, "LIBRARY") ? XX_NFD_GROUP_LIBRARY
                                    : same(rule->record_type, "TOOL")  ? XX_NFD_GROUP_TOOL
                                                                       : XX_NFD_GROUP_APK_PROTECTOR;
        if (same(rule->record_name, "MOBILETENCENTPROTECT") && already_matched(info, "TENCENTLEGU")) continue;
        if ((same(rule->record_name, "TENCENTLEGU") || same(rule->record_name, "MOBILETENCENTPROTECT")) && info->shell_version[0])
            version = info->shell_version;
        if (same(rule->record_name, "VDOG")) {
            char *data = metadata(zip, "assets/version", 4096, pd);
            if (data) {
                field(data, "VDOG-", "_", dog, sizeof(dog));
                xx_rt_free(data);
                version = dog;
            }
        }
        if (!xx_nfd_put_basic(state, group, rule, version, NULL, pd)) return false;
    }
    return !xx_pd_is_stopped(pd);
}

bool xx_nfd_zip_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    xx_zip zip;
    zip_info info = {0};
    int64_t saved;
    bool ok = true;
    char detail[192], reader[96] = "";
    xx_file_type_t type = state->region->file_type;
    if (state->region->size < 22) return true;
    if (xx_pd_is_stopped(pd)) return false;
    saved = xx_io_tell(state->device);
    xx_zip_init(&zip, state->device, 0);
    zip.zc_dictionary_enabled = false; /* This is a metadata-only walk. */
    if (type == XX_FILE_TYPE_APK) {
        info.rules = xx_nfd_find_table("g_APK_file_records", XX_NFD_TABLE_STRING);
        if (info.rules) {
            info.matches = xx_rt_calloc(info.rules->row_count + 1, sizeof(*info.matches));
            if (!info.matches) {
                xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate APK matches");
                ok = false;
                goto done;
            }
        }
    }
    if (!inspect_records(&zip, &info, pd)) {
        info.count = info.minimum = 0;
        info.encrypted = false;
        if (xx_pd_is_stopped(pd) || !verify_directory(state, &info, pd)) goto done;
    }
    if (!info.fallback) {
        if (type == XX_FILE_TYPE_APK)
            ok = apk_metadata(state, &zip, &info, pd);
        else if (type == XX_FILE_TYPE_JAR)
            ok = jar_metadata(state, &zip, &info, pd);
        else if (type == XX_FILE_TYPE_ZIP || type == XX_FILE_TYPE_ZIP64 || type == XX_FILE_TYPE_IPA || type == XX_FILE_TYPE_APKS)
            ok = office_metadata(state, &zip, &info, pd);
        else
            state->file_type = XX_FILE_TYPE_ARCHIVE;
    } else
        state->file_type = XX_FILE_TYPE_ARCHIVE;
    if (!ok || xx_pd_is_stopped(pd)) goto done;
    if (info.minimum)
        xx_rt_snprintf(reader, sizeof(reader), ", Declared minimum reader version: %u.%u (inspected entries)", info.minimum / 10, info.minimum % 10);
    xx_rt_snprintf(detail, sizeof(detail), "%u records inspected%s%s%s", info.count, reader, info.encrypted ? ", Encrypted" : "",
                   info.fallback ? ", central/local headers verified" : "");
    ok = zip_put(state, XX_NFD_GROUP_ARCHIVE, "FORMAT", "ZIP", "", detail, pd);
done:
    xx_rt_free(info.matches);
    xx_zip_destroy(&zip);
    return restore_position(state->device, saved, pd) && ok && !(pd && pd->last_error);
}
