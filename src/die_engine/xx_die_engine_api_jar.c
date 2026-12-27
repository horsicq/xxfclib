/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_die_engine_api_jar.c - JAR script API dispatch. */

#include "xx_die_engine_api_internal.h"
#include "xxfclib/regex/xx_regex.h"

static const ApiEntry g_jar_api_table[] = {{"getManifestRecord", A_getManifestRecord, 1}, {NULL, A_NONE, 0}};

void die_engine_api_register_jar(JSCtx *pCtx, JSVal object)
{
    die_engine_api_register_entries(pCtx, object, g_jar_api_table);
}
bool die_engine_api_dispatch_jar(DieEngine *pEngine, JSCtx *pCtx, ApiId id, int nArgc, JSVal *pArgv, JSVal *pResult)
{
    switch (id) {
        case A_getManifestRecord: {
            char *pKey = arg_string(pCtx, nArgc, pArgv, 0);
            const char *manifest = pEngine->bHasZip ? xx_zip_get_manifest(&pEngine->zip) : NULL;
            JSVal result = js_str(pCtx, "");

            if (manifest && *manifest) {
                CDBuf pattern;
                char *text, *error = NULL;
                xx_regex *regex;
                cdbuf_init(&pattern);
                cdbuf_append_str(&pattern, pKey);
                cdbuf_append_str(&pattern, ": ([^\n]*)\n");
                text = cdbuf_detach(&pattern, NULL);
                regex = js_compile_regexp(text, "", &error);
                if (regex) {
                    cd_i32 *caps = (cd_i32 *)cd_malloc((size_t)(xx_regex_ngroups(regex) + 1) * 2 * sizeof(cd_i32));
                    if (caps && xx_regex_ngroups(regex) && xx_regex_exec(regex, manifest, x_strlen(manifest), 0, caps) && caps[2] >= 0) {
                        CDBuf value;
                        int i;
                        cdbuf_init(&value);
                        for (i = caps[2]; i < caps[3]; ++i) {
                            if (manifest[i] != '\r') cdbuf_append_ch(&value, manifest[i]);
                        }
                        js_release(pCtx, result);
                        result = str_take(pCtx, cdbuf_detach(&value, NULL));
                    }
                    cd_free(caps);
                    xx_regex_free(regex);
                }
                cd_free(error);
                cd_free(text);
            }

            cd_free(pKey);

            *pResult = result;
            return true;
        }

        default: break;
    }

    return false;
}
