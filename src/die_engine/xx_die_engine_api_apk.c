/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_die_engine_api_apk.c - APK script API dispatch. */

#include "xx_die_engine_api_internal.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/formats/installer/apk/xx_apk.h"
#include "xxfclib/memory/xx_memory.h"

static const ApiEntry g_apk_api_table[] = {
    {"getAndroidManifestRecord", A_getAndroidManifestRecord, 1}, {"getAndroidManifest", A_getAndroidManifest, 0},
    {"readArchiveMember", A_readArchiveMember, 2}, {"readArchiveMemberPart", A_readArchiveMemberPart, 3},
    {"inflateRaw", A_inflateRaw, 3}, {"getSigningBlockIDs", A_getSigningBlockIDs, 0}, {NULL, A_NONE, 0}};

#define APK_SCRIPT_BYTE_LIMIT (4U * 1024U * 1024U)
#define APK_SCRIPT_SIGNING_ID_LIMIT 4096U

static bool apk_script_stopped(const DieEngine *engine)
{
    return engine->bStop || xx_pd_is_stopped(engine->pd);
}

static bool apk_script_limit(JSCtx *ctx, int argc, JSVal *argv, int index, size_t *limit)
{
    double value;
    if (index >= argc || argv[index].tag != JT_NUM) return false;
    value = js_to_number(ctx, argv[index]);
    if (!(value >= 0 && value <= APK_SCRIPT_BYTE_LIMIT)) return false;
    *limit = (size_t)value;
    return (double)*limit == value;
}

static JSVal apk_script_bytes(JSCtx *ctx, const uint8_t *data, size_t size)
{
    JSVal result = js_new_array(ctx);
    size_t i;
    for (i = 0; i < size && !js_has_exception(ctx); ++i) js_set_index(ctx, result, (int64_t)i, js_num(data[i]));
    return result;
}

static JSVal apk_read_member(DieEngine *engine, JSCtx *ctx, int argc, JSVal *argv, bool prefix)
{
    const char *name;
    size_t max_output, max_input, size;
    uint8_t *data;
    JSVal result;
    if (engine->fileType != XFT_APK || !engine->bHasZip || apk_script_stopped(engine) || argc < 1 || argv[0].tag != JT_STR ||
        !apk_script_limit(ctx, argc, argv, 1, &max_output))
        return js_null();
    name = js_str_data(argv[0]);
    if (!name || x_strlen(name) != js_str_len(argv[0]) || !xx_zip_record_present(&engine->zip, name)) return js_null();
    max_input = max_output;
    if (prefix && !apk_script_limit(ctx, argc, argv, 2, &max_input)) return js_null();
    if (!xx_zip_read_file_bounded(&engine->zip, name, max_output, max_input, prefix, &data, &size, engine->pd)) return js_null();
    result = apk_script_stopped(engine) ? js_null() : apk_script_bytes(ctx, data, size);
    xx_mem_free(data);
    return result;
}

static JSVal apk_inflate_raw(JSCtx *ctx, int argc, JSVal *argv)
{
    int64_t length, i;
    size_t max_output, written = 0;
    uint8_t *input = NULL, *output = NULL;
    JSVal result = js_null();
    bool prefix;
    if (argc < 2 || !js_is_array(argv[0]) || !apk_script_limit(ctx, argc, argv, 1, &max_output)) return result;
    prefix = arg_bool(ctx, argc, argv, 2, 0) != 0;
    length = js_array_length(ctx, argv[0]);
    if (length < 0 || length > APK_SCRIPT_BYTE_LIMIT) return result;
    if (length == 0) return prefix ? js_new_array(ctx) : result;
    input = (uint8_t *)xx_mem_alloc((size_t)length);
    output = (uint8_t *)xx_mem_alloc(max_output ? max_output : 1U);
    if (!input || !output) goto done;
    for (i = 0; i < length; ++i) {
        JSVal value = js_get_index(ctx, argv[0], i);
        double numeric = value.tag == JT_NUM ? js_to_number(ctx, value) : -1;
        js_release(ctx, value);
        if (!(numeric >= 0 && numeric <= 255) || (double)(uint8_t)numeric != numeric || js_has_exception(ctx)) goto done;
        input[i] = (uint8_t)numeric;
    }
    if (xx_deflate_decompress_memory_flags(input, (size_t)length, output, max_output, &written, false, prefix ? XX_DEFLATE_UNPACK_PREFIX : 0U))
        result = apk_script_bytes(ctx, output, written);
done:
    xx_mem_free(output);
    xx_mem_free(input);
    return result;
}

static JSVal apk_signing_block_ids(DieEngine *engine, JSCtx *ctx)
{
    JSVal result = js_new_array(ctx);
    xx_io_device *device = engine->device;
    int64_t size, offset, magic = -1;
    uint64_t length, block_start, record, end;
    unsigned index;
    /* The ZIP header survives failure to build the optional name index. */
    if (engine->fileType != XFT_APK || !engine->zip.format.is_valid || engine->zip.is_split || engine->zip.is_zip64 || apk_script_stopped(engine) ||
        js_has_exception(ctx)) return result;
    size = xx_io_total_size(device);
    offset = xx_zip_get_cd_offset(&engine->zip);
    if (offset < 0 || offset > size) return result;
    offset = offset > 0x100 ? offset - 0x100 : 0;
    while (offset < size && !apk_script_stopped(engine)) {
        int64_t found = xx_io_find_ansi_string_in_range(device, offset, size - offset, "APK Sig Block 42", engine->pd);
        if (found < 0) break;
        magic = found;
        offset = found + 8;
    }
    if (magic < 8 || apk_script_stopped(engine)) return result;
    length = xx_io_get_u64(device, magic - 8, false);
    if (!length || length > (uint64_t)magic + 8U) return result;
    block_start = (uint64_t)magic + 8U - length;
    end = (uint64_t)magic - 8U;
    if (block_start > end || length != xx_io_get_u64(device, (int64_t)block_start, false)) return result;

    /* Retain the database's legacy uint32 ID, uint32 size walk and stop IDs. */
    for (index = 0, record = block_start + 8U;
         index < APK_SCRIPT_SIGNING_ID_LIMIT && record <= end && end - record >= 8U && !apk_script_stopped(engine) && !js_has_exception(ctx); ++index) {
        uint32_t id = xx_io_get_u32(device, (int64_t)record, false);
        uint32_t record_size = xx_io_get_u32(device, (int64_t)record + 4, false);
        js_set_index(ctx, result, index, js_num(id));
        if (id == 0x42726577U || id == 0U) break;
        record += 8U + (uint64_t)record_size;
    }
    return result;
}

void die_engine_api_register_apk(JSCtx *pCtx, JSVal object)
{
    die_engine_api_register_entries(pCtx, object, g_apk_api_table);
}
bool die_engine_api_dispatch_apk(DieEngine *pEngine, JSCtx *pCtx, ApiId id, int nArgc, JSVal *pArgv, JSVal *pResult)
{
    switch (id) {
        case A_getAndroidManifestRecord: {
            char *pRecordName = arg_string(pCtx, nArgc, pArgv, 0);
            char *pValue = pEngine->bHasApk ? xx_apk_manifest_record(&pEngine->apk, pRecordName) : NULL;
            JSVal res = js_str(pCtx, pValue ? pValue : "");

            cd_free(pRecordName);
            xx_str_free(pValue);

            *pResult = res;
            return true;
        }

        case A_getAndroidManifest:
            *pResult = js_str(pCtx, (pEngine->bHasApk && xx_apk_get_manifest(&pEngine->apk)) ? xx_apk_get_manifest(&pEngine->apk) : "");
            return true;
        case A_readArchiveMember:
        case A_readArchiveMemberPart:
            *pResult = apk_read_member(pEngine, pCtx, nArgc, pArgv, id == A_readArchiveMemberPart);
            return true;
        case A_inflateRaw: *pResult = apk_inflate_raw(pCtx, nArgc, pArgv); return true;
        case A_getSigningBlockIDs: *pResult = apk_signing_block_ids(pEngine, pCtx); return true;
        default: break;
    }

    return false;
}
