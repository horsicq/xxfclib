/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Shared helpers for the SpecAbstract executable format modules.
 */

#ifndef XX_NFD_ENGINE_EXECUTABLE_H
#define XX_NFD_ENGINE_EXECUTABLE_H

#include "xx_nfd_engine_internal.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/rt/xx_rt.h"

bool xx_nfd_upx_record(xx_nfd_binary_state *state, const xx_nfd_basic_info *pe_entry, xx_pd_struct *pd);

static inline bool nfd_exe_record(xx_nfd_binary_state *state, xx_nfd_result_group group, const char *type, const char *name, const char *version,
                                  const char *info, xx_pd_struct *pd)
{
    const xx_nfd_basic_info basic = {0, NULL, type, name, version, info};
    return xx_nfd_put_basic(state, group, &basic, NULL, NULL, pd);
}

static inline bool nfd_exe_os(xx_nfd_binary_state *state, const char *name, const char *version, const char *arch, const char *mode, const char *type, bool be,
                              xx_pd_struct *pd)
{
    char info[112];
    xx_rt_snprintf(info, sizeof(info), "%s, %s, %s%s", arch, mode, type, be ? ", BE" : "");
    return nfd_exe_record(state, XX_NFD_GROUP_OPERATION_SYSTEM, "OPERATIONSYSTEM", name, version, info, pd);
}

static inline void nfd_exe_version(char *version, size_t capacity, uint32_t packed)
{
    xx_rt_snprintf(version, capacity, "%u.%u.%u", (unsigned)(packed >> 16), (unsigned)((packed >> 8) & 255), (unsigned)(packed & 255));
}

static inline bool nfd_exe_range(const xx_nfd_binary_state *state, uint64_t offset, uint64_t size)
{
    return state->region->size >= 0 && offset <= (uint64_t)state->region->size && size <= (uint64_t)state->region->size - offset;
}

/* NFD_Binary::get_Zig_vi only examines the format's constant string section. */
static inline bool nfd_exe_zig(xx_nfd_binary_state *state, uint64_t offset, uint64_t size, xx_pd_struct *pd)
{
    static const char *const markers[] = {"ZIG_DEBUG_COLOR", "ZIG_PROGRESS"};
    size_t i;
    if (!nfd_exe_range(state, offset, size)) return true;
    for (i = 0; i < sizeof(markers) / sizeof(markers[0]); ++i) {
        if (xx_io_find_ansi_string_in_range(state->device, (int64_t)offset, (int64_t)size, markers[i], pd) >= 0 ||
            xx_io_find_unicode_bytes_in_range(state->device, (int64_t)offset, (int64_t)size, markers[i], false, pd) >= 0)
            return nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "ZIG", "", "", pd);
    }
    return !xx_pd_is_stopped(pd);
}

#endif
