/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Shared executable metadata from SpecAbstract/modules/nfd_binary_versions.cpp.
 */
#include "xx_nfd_engine_executable.h"

/* Read the embedded package version and compression description. No data
 * stream is unpacked. The ID banner can be present without a header. */
static void version_at(xx_nfd_binary_state *state, int64_t at, size_t count, char version[11])
{
    size_t i;
    version[0] = 0;
    if (at < 0 || at >= state->region->size) return;
    if (state->region->size - at < (int64_t)count) count = (size_t)(state->region->size - at);
    if (!xx_io_read_at(state->device, at, version, count)) {
        version[0] = 0;
        return;
    }
    version[count] = 0;
    for (i = 0; i < count && version[i]; ++i) {
        if (version[i] == ' ') {
            version[i] = 0;
            break;
        }
        if (version[i] != '.' && (version[i] < '0' || version[i] > '9')) {
            version[0] = 0;
            break;
        }
    }
}

static const char *compression_method(xx_nfd_binary_state *state, int64_t at, bool pe, unsigned *level)
{
    static const uint8_t formats[] = {10, 12, 14, 15, 16, 19, 20, 22, 23, 24, 25, 26, 27, 28, 30, 31, 39, 40, 42, 132, 133, 135, 136, 137, 140, 141};
    static const char *const methods[] = {"",           "",        "NRV2B_LE32", "NRV2B_8", "NRV2B_LE16", "NRV2D_LE32", "NRV2D_8", "NRV2D_LE16",
                                          "NRV2E_LE32", "NRV2E_8", "NRV2E_LE16", "",        "",           "",           "LZMA",    "zlib"};
    uint8_t data[32];
    bool be;
    size_t lengths;
    if (at < 0 || state->region->size - at < 36 || !xx_io_read_at(state->device, at, data, sizeof(data))) return "";
    if (pe) {
        if (data[5] != 9 && data[5] != 21 && data[5] != 36) return "";
    } else if (!xx_rt_memchr(formats, data[5], sizeof(formats)))
        return "";
    if (data[4] > 14 || data[6] < 2 || data[6] > 15 || data[7] > 10) return "";
    be = data[5] >= 128;
    lengths = be ? 8 : 16;
    if (xx_data_get_u32(data, sizeof(data), lengths + 4, be) > xx_data_get_u32(data, sizeof(data), lengths, be)) return "";
    *level = data[7];
    return methods[data[6]];
}

/* PE callers first corroborate the entry signature with imports and
 * restrict the version search to the same header range as NFD_PE. */
bool xx_nfd_upx_record(xx_nfd_binary_state *state, const xx_nfd_basic_info *pe_entry, xx_pd_struct *pd)
{
    int64_t size = pe_entry && state->region->size > 2048 ? 2048 : state->region->size;
    int64_t marker = xx_io_find_ansi_string_in_range(state->device, 0, size, "UPX!", pd);
    int64_t id = xx_io_find_ansi_string_in_range(state->device, 0, size, "$Id: UPX", pd);
    char version[11] = "", nrv[11] = "", info[80] = "";
    unsigned level = 0;
    const char *method;
    if (xx_pd_is_stopped(pd)) return false;
    if (id < 0 && marker < 0) {
        if (!pe_entry) return true;
        xx_rt_snprintf(info, sizeof(info), "%s%sModified", pe_entry->info, *pe_entry->info ? ", " : "");
        return xx_nfd_put_basic(state, XX_NFD_GROUP_PACKER, pe_entry, NULL, info, pd);
    }
    if (id >= 0 && size - id >= 9) {
        int64_t nrv_id = xx_io_find_ansi_string_in_range(state->device, 0, size, "$Id: NRV ", pd);
        version_at(state, id + 9, 10, version);
        if (nrv_id >= 0) version_at(state, nrv_id + 9, 10, nrv);
    }
    if (!version[0] && marker >= 5) version_at(state, marker - 5, 4, version);
    method = compression_method(state, marker, pe_entry != NULL, &level);
    if (!pe_entry && !*method) method = compression_method(state, size - 36, false, &level);
    xx_rt_snprintf(info, sizeof(info), "%s%s%s%s%s", *nrv ? "NRV " : "", nrv, *nrv && *method ? ", " : "", method,
                   !*method     ? ""
                   : level == 8 ? ", best"
                                : ", brute");
    return nfd_exe_record(state, XX_NFD_GROUP_PACKER, "PACKER", "UPX", version, info, pd);
}
