/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_die_engine_api_ne.c - NE script API registration. */

#include "xx_die_engine_api_internal.h"
#include "xxfclib/formats/executable/ne/xx_ne.h"

static const ApiEntry g_ne_api_table[] = {{"isNE16", A_is16, 0}, {"isFont", A_isFont, 0}, {NULL, A_NONE, 0}};

void die_engine_api_register_ne(JSCtx *pCtx, JSVal object)
{
    die_engine_api_register_entries(pCtx, object, g_ne_api_table);
}

/* XNE::getType tests the nonresident names of library modules, with driver taking precedence. */
static ApiId ne_library_type(xx_io_device *file)
{
    cd_i64 header = xx_io_get_u32(file, 0x3c, false);
    cd_i64 pos = xx_io_get_u32(file, header + 0x2c, false);
    cd_i64 end = pos + xx_io_get_u16(file, header + 0x20, false);
    ApiId type = A_isDll;

    if (!(xx_io_get_u16(file, header + 0x0c, false) & 0x8000)) return A_NONE;
    if (!pos || end > xx_io_total_size(file)) return type;
    while (pos < end) {
        char name[256];
        unsigned i, length = xx_io_get_u8(file, pos++);
        if (!length || !xx_io_read_at(file, pos, name, length)) break;
        for (i = 0; i < length; ++i) name[i] = (char)xx_rt_ascii_tolower((unsigned char)name[i]);
        name[length] = 0;
        if (x_strstr(name, "driver")) return A_isDriver;
        if (x_strstr(name, "font")) type = A_isFont;
        pos += length + 2;
    }
    return type;
}

bool die_engine_api_dispatch_ne(DieEngine *pEngine, ApiId id, JSVal *pResult)
{
    switch (id) {
        case A_isDll:
        case A_isDriver:
        case A_isFont: *pResult = js_bool(ne_library_type(pEngine->device) == id); return true;
        case A_isImportPresent: {
            /* XNE includes unused module references even when there are no fixups. */
            xx_io_device *file = pEngine->device;
            cd_i64 header = xx_io_get_u32(file, 0x3c, false);
            cd_i64 modules = header + xx_io_get_u16(file, header + 0x28, false);
            cd_i64 names = header + xx_io_get_u16(file, header + 0x2a, false);
            cd_i64 size = xx_io_total_size(file);
            unsigned count = xx_io_get_u16(file, header + 0x1e, false);
            if (count > 0x4000) count = 0x4000;
            *pResult = js_bool(count && names < size && modules <= size - count * 2);
            return true;
        }
        case A_isExportPresent:
        case A_isResourcesPresent: {
            xx_ne ne;
            bool present = false;
            xx_ne_init(&ne, pEngine->device, 0);
            if (xx_ne_handle_base_info(&ne.format, NULL)) {
                if (id == A_isExportPresent) present = ne.format.number_of_exports > 0;
                else present = ne.format.number_of_resources > 0;
            }
            xx_ne_destroy(&ne);
            *pResult = js_bool(present);
            return true;
        }
        default: return false;
    }
}
