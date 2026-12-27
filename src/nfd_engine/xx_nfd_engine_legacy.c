/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Native implementation of the SpecAbstract DOS, NE, LE, LX and Amiga modules.
 */
#include "xx_nfd_engine_executable.h"
#include "xxfclib/formats/executable/amigahunk/xx_amigahunk.h"
#include "xxfclib/formats/executable/lx/xx_lx.h"
#include "xxfclib/formats/executable/msdos/xx_msdos.h"
#include "xxfclib/formats/executable/ne/xx_ne.h"

static bool has_name(const xx_nfd_binary_state *state, const char *name)
{
    size_t i;
    for (i = 0; i < state->record_count; ++i) {
        if (!xx_rt_strcmp(state->records[i].name_token, name)) return true;
    }
    return false;
}

static int64_t com_address(void *user, uint64_t address)
{
    const xx_nfd_binary_state *state = (const xx_nfd_binary_state *)user;
    if (address < 0x100 || address - 0x100 >= (uint64_t)state->region->size) return -1;
    return (int64_t)(address - 0x100);
}

static xx_nfd_result_group legacy_group(const char *type)
{
    if (!xx_rt_strcmp(type, "COMPILER")) return XX_NFD_GROUP_COMPILER;
    if (!xx_rt_strcmp(type, "LINKER")) return XX_NFD_GROUP_LINKER;
    if (!xx_rt_strcmp(type, "DOSEXTENDER")) return XX_NFD_GROUP_DOS_EXTENDER;
    if (!xx_rt_strcmp(type, "PACKER")) return XX_NFD_GROUP_PACKER;
    if (!xx_rt_strcmp(type, "PROTECTOR")) return XX_NFD_GROUP_PROTECTOR;
    if (!xx_rt_strcmp(type, "SFX")) return XX_NFD_GROUP_SFX;
    if (!xx_rt_strcmp(type, "LIBRARY")) return XX_NFD_GROUP_LIBRARY;
    return XX_NFD_GROUP_TOOL;
}

static bool legacy_signatures(xx_nfd_binary_state *state, const char *table_name, int64_t offset, xx_pd_struct *pd)
{
    const xx_nfd_table *table = xx_nfd_find_table(table_name, XX_NFD_TABLE_SIGNATURE);
    const xx_nfd_signature_row *rows;
    xx_data_sig_context context = {0};
    size_t i;
    if (offset < 0 || offset >= state->region->size || !table) return true;
    context.segment_wrap = state->file_type == XX_FILE_TYPE_COM || state->file_type == XX_FILE_TYPE_MSDOS;
    if (state->file_type == XX_FILE_TYPE_COM) {
        context.address_to_offset = com_address;
        context.context = state;
    }
    rows = (const xx_nfd_signature_row *)table->rows;
    for (i = 0; i < table->row_count; ++i) {
        const xx_nfd_basic_info *basic = &rows[i].basic;
        const char *name = basic->record_name;
        if (xx_pd_is_stopped(pd)) return false;
        /* NFD_MSDOS uses the banner alone to distinguish Watcom from Open
         * Watcom. The common entry signature is shared by both compilers. */
        if (state->file_type == XX_FILE_TYPE_MSDOS && !xx_rt_strcmp(name, "WATCOMCCPP")) continue;
        if (state->file_type == XX_FILE_TYPE_MSDOS && (!xx_rt_strcmp(name, "MICROSOFTLINKER") || !xx_rt_strcmp(name, "GENERICLINKER"))) continue;
        if (state->file_type == XX_FILE_TYPE_COM && !xx_rt_strcmp(name, "CRYPTCOM")) continue;
        if (has_name(state, name) || !xx_nfd_signature_match(rows + i, state->device, offset, &context, NULL)) continue;
        if (!xx_nfd_put_basic(state, legacy_group(basic->record_type), basic, NULL, NULL, pd)) return false;
    }
    return true;
}

static bool com_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    int64_t size = state->region->size, at = 0;
    unsigned bdos = 0, dos = 0;
    size_t i;
    bool show_os = state->options->verbose, jp = false, prologue = false;
    if (size <= 0 || size > XX_SCAN_COM_MAX_SIZE) return true;
    if (!legacy_signatures(state, "g_COM_records", 0, pd) || !legacy_signatures(state, "g_COM_Exp_records", 0, pd)) return false;
    for (i = 0; i < state->record_count; ++i) {
        xx_nfd_result_group group = state->records[i].group;
        if (group == XX_NFD_GROUP_PROTECTOR || group == XX_NFD_GROUP_PACKER || group == XX_NFD_GROUP_TOOL) show_os = true;
    }
    if (!show_os) return true;
    /* CP/M and DOS share the .COM suffix and load address. Compare their
     * operating system service calls, preserving two bytes between chunks. */
    while (size >= 4 && size - at >= 3) {
        uint8_t bytes[2048];
        size_t count = size - at < (int64_t)sizeof(bytes) ? (size_t)(size - at) : sizeof(bytes);
        if (xx_pd_is_stopped(pd) || !xx_io_read_at(state->device, at, bytes, count)) return false;
        if (!at) {
            jp = bytes[0] == 0xc3;
            prologue = !xx_rt_memcmp(bytes, "\x2a\x06\x00\xf9", 4);
        }
        for (i = 0; i + 2 < count; ++i) {
            if (bytes[i] != 0xcd) continue;
            if (bytes[i + 1] == 5 && !bytes[i + 2])
                ++bdos;
            else if (bytes[i + 1] == 0x21)
                ++dos;
        }
        at += (int64_t)count - 2;
    }
    if ((bdos && bdos >= dos) || (jp && !dos) || prologue)
        return nfd_exe_record(state, XX_NFD_GROUP_OPERATION_SYSTEM, "OPERATIONSYSTEM", "CPM", "", "8080/Z80", pd);
    return nfd_exe_os(state, "MSDOS", "", "8086", "16-bit", "EXE", false, pd);
}

static bool dos_linker(xx_nfd_binary_state *state, bool inferred, xx_pd_struct *pd)
{
    char version[12] = "";
    if (state->file_type == XX_FILE_TYPE_MSDOS && !inferred && !has_name(state, "TURBOLINKER")) return true;
    if (state->region->size >= 32 && xx_io_get_u8(state->device, 30) == 0xfb) {
        unsigned tenths = ((unsigned)xx_io_get_u8(state->device, 31) * 10 + 8) / 16;
        xx_rt_snprintf(version, sizeof(version), "%u.%u", tenths / 10, tenths % 10);
    } else if (!inferred || has_name(state, "TURBOLINKER"))
        return true;
    return nfd_exe_record(state, XX_NFD_GROUP_LINKER, "LINKER", "TURBOLINKER", version, "", pd);
}

static bool watcom(xx_nfd_binary_state *state, int64_t entry, xx_pd_struct *pd)
{
    int64_t size = state->file_type == XX_FILE_TYPE_MSDOS ? 0x300 : 0x100;
    int64_t at;
    bool open;
    char version[5] = {0};
    if (entry < 0 || entry >= state->region->size) return true;
    if (size > state->region->size - entry) size = state->region->size - entry;
    open = xx_io_find_ansi_string_in_range(state->device, entry, size, "Open Watcom", pd) >= 0;
    if (!open && xx_io_find_ansi_string_in_range(state->device, entry, size, "WATCOM", pd) < 0) return true;
    at = xx_io_find_ansi_string_in_range(state->device, entry, size, open ? " 2002-" : ". 1988-", pd);
    if (at >= 0 && state->region->size - at >= (open ? 10 : 11)) {
        if (!xx_io_read_at(state->device, at + (open ? 6 : 7), version, 4)) return false;
    } else
        xx_rt_memcpy(version, open ? "2002" : "1988", 4);
    return nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", open ? "OPENWATCOMCCPP" : "WATCOMCCPP", version, "", pd) &&
           nfd_exe_record(state, XX_NFD_GROUP_LINKER, "LINKER", "WATCOMLINKER", "", "", pd);
}

static bool dos_borland(xx_nfd_binary_state *state, int64_t size, xx_pd_struct *pd)
{
    static const struct {
        const char *marker, *token;
    } banners[] = {{"Turbo-C - ", "TURBOC"}, {"Turbo C++ - ", "TURBOCPP"}, {"Borland C++", "BORLANDCPP"}};
    size_t i;
    for (i = 0; i < sizeof(banners) / sizeof(banners[0]); ++i) {
        int64_t at = xx_io_find_ansi_string_in_range(state->device, 0, size, banners[i].marker, pd);
        if (at >= 0) {
            char banner[64] = {0}, version[5] = {0};
            const char *year;
            if (!xx_io_read_at(state->device, at, banner, size - at < 64 ? (size_t)(size - at) : 63)) return false;
            year = xx_rt_strstr(banner, "19");
            if (year && xx_rt_strlen(year) >= 4 && !xx_rt_strcmp(year + 4, " Borland Intl.")) xx_rt_memcpy(version, year, 4);
            return nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", banners[i].token, version, "", pd);
        }
    }
    return !xx_pd_is_stopped(pd);
}

static bool vintage_compilers(xx_nfd_binary_state *state, int64_t size, xx_pd_struct *pd)
{
    static const struct {
        const char *marker, *name, *version, *info;
    } banners[] = {{"1270000000 (C)Copyright IBM Corp", "IBMPCFORTRAN", "2.00(1984)", ""},
                   {"1280000000          (C)Copyright IBM Corp", "IBMPCPASCAL", "2.00(1984)", ""},
                   {"Error during runtime initialization", "MICROSOFTQUICKBASIC", "4.00", ""},
                   {"- DOS 2.10 or later required", "MICROSOFTQUICKBASIC", "7.10", ""},
                   {"Error during run-time initialization", "MICROSOFTQUICKBASIC", "4.50", ""},
                   {"Cannot find A:BASRUN.EXE", "MICROSOFTBASIC", "5.3X", "BASRUN"}};
    static const char pascal[] = "Runtime error \0 at \0.\r\n\0";
    static const char quick[] = "Runtime error \0 at \0\r\n\0"
                                "80x87 required\r\n\0"
                                "80286 or 80386 required\r\n\0";
    const xx_nfd_table *table = xx_nfd_find_table("g_MSDOS_vintage_string_records", XX_NFD_TABLE_VINTAGE);
    int64_t at;
    size_t i;
    if (table) {
        const xx_nfd_vintage_row *rows = (const xx_nfd_vintage_row *)table->rows;
        for (i = 0; i < table->row_count; ++i) {
            if (xx_pd_is_stopped(pd)) return false;
            if (has_name(state, rows[i].record_name)) continue;
            if (xx_io_find_bytes_in_range(state->device, 0, size, rows[i].string, rows[i].string_size, pd) >= 0 &&
                !nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", rows[i].record_name, rows[i].version, "", pd))
                return false;
        }
    }
    for (i = 0; i < sizeof(banners) / sizeof(banners[0]); ++i) {
        if (i == 1 && has_name(state, "IBMPCFORTRAN")) continue;
        if (i >= 2 && has_name(state, "MICROSOFTQUICKBASIC")) continue;
        if (i == 5 && has_name(state, "MICROSOFTBASIC")) continue;
        if (xx_io_find_ansi_string_in_range(state->device, 0, size, banners[i].marker, pd) >= 0 &&
            !nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", banners[i].name, banners[i].version, banners[i].info, pd))
            return false;
    }
    if (!has_name(state, "MICROSOFTFORTRAN") && xx_io_find_ansi_string_in_range(state->device, 0, size, ": INQUIRE(", pd) >= 0) {
        const char *version = "";
        if (xx_io_find_ansi_string_in_range(state->device, 0, size, "MS Run-Time Library - Copyright (c) 1990, Microsoft Corp", pd) >= 0)
            version = "5.1";
        else if (xx_io_find_ansi_string_in_range(state->device, 0, size, "MS Run-Time Library - Copyright (c) 1989, Microsoft Corp", pd) >= 0)
            version = "5.0";
        else if (xx_io_find_ansi_string_in_range(state->device, 0, size, "MS Run-Time Library - Copyright (c) 1987, Microsoft Corp", pd) >= 0)
            version = "4.0-4.1";
        if (!nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "MICROSOFTFORTRAN", version, "", pd)) return false;
    }
    at = xx_io_find_bytes_in_range(state->device, 0, size, pascal, sizeof(pascal) - 1, pd);
    if (at >= 0) {
        const char *version = "";
        at += sizeof(pascal) - 1;
        if (size - at >= 38 && xx_io_find_ansi_string_in_range(state->device, at, 38, "Portions Copyright (c) 1983,92 Borland", pd) == at)
            version = "7.0";
        else if (size - at >= 38 && xx_io_find_ansi_string_in_range(state->device, at, 38, "Portions Copyright (c) 1983,90 Borland", pd) == at)
            version = "6.0";
        if (!nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "TURBOPASCAL", version, "", pd)) return false;
    }
    if (xx_io_find_bytes_in_range(state->device, 0, size, quick, sizeof(quick) - 1, pd) >= 0 &&
        !nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "QUICKPASCAL", "1.0", "", pd))
        return false;
    at = xx_io_find_ansi_string_in_range(state->device, 0, size, "TopSpeed RTL (C) ", pd);
    if (at >= 0) {
        bool late = xx_io_find_ansi_string_in_range(state->device, at, size - at < 128 ? size - at : 128, "Clarion Software Corporation", pd) >= 0;
        if (!nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "TOPSPEED", late ? "2.X-3.X" : "1.X-2.X", "RTL", pd)) return false;
    }
    return !xx_pd_is_stopped(pd);
}

static bool dos_extenders(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    static const char *const names[] = {"CWSDPMI", "WDOSX"};
    size_t i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        int64_t at = i ? 0x34 : xx_io_find_ansi_string_in_range(state->device, 0, 0x100, names[i], pd);
        char banner[64] = {0};
        size_t length = xx_rt_strlen(names[i]);
        char *end;
        if (at < 0 || at >= state->region->size) continue;
        if (!xx_io_read_at(state->device, at, banner, state->region->size - at < 64 ? (size_t)(state->region->size - at) : 63)) return false;
        if (xx_rt_strncmp(banner, names[i], length) || (banner[length] && banner[length] != ' ')) continue;
        end = xx_rt_strchr(banner + length + 1, ' ');
        if (end) *end = 0;
        if (!nfd_exe_record(state, XX_NFD_GROUP_DOS_EXTENDER, "DOSEXTENDER", names[i], banner[length] ? banner + length + 1 : "", "", pd)) return false;
    }
    if (xx_io_find_ansi_string_in_range(state->device, 0, 0x1000, "DOS/16M Copyright (C) Tenberry Software Inc", pd) >= 0 &&
        !nfd_exe_record(state, XX_NFD_GROUP_DOS_EXTENDER, "DOSEXTENDER", "DOS16M", "", "", pd))
        return false;
    if (xx_io_find_ansi_string_in_range(state->device, 0, 0x1000, "DOS/4G", pd) >= 0 &&
        !nfd_exe_record(state, XX_NFD_GROUP_DOS_EXTENDER, "DOSEXTENDER", "DOS4G", "", "", pd))
        return false;
    return !xx_pd_is_stopped(pd);
}

static bool dos_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    xx_msdos dos;
    int64_t size = state->region->size, entry = -1;
    uint16_t signature = xx_io_get_u16(state->device, 0, false);
    if (signature != 0x5a4d && signature != 0x4d5a) return true;
    if (!nfd_exe_os(state, "MSDOS", "", "8086", "16-bit", "EXE", false, pd)) return false;
    xx_msdos_init(&dos, state->device, 0);
    if (xx_msdos_handle_base_info(&dos.format, NULL)) {
        int64_t start, length;
        if (dos.format.format_size > 0) size = dos.format.format_size;
        if (xx_msdos_get_load_module(&dos, &start, &length)) {
            int64_t ip = ((int64_t)dos.cs * 16 + dos.ip) & 0xfffff;
            if (ip < length) entry = start + ip;
        }
    }
    xx_msdos_destroy(&dos);
    if (!legacy_signatures(state, "g_MSDOS_linker_header_records", 0, pd) || !legacy_signatures(state, "g_MSDOS_header_records", 0, pd) ||
        !legacy_signatures(state, "g_MSDOS_entrypoint_records", entry, pd) || !legacy_signatures(state, "g_MSDOS_entrypointExp_records", entry, pd) ||
        !watcom(state, entry, pd))
        return false;
    /* Only the entry-point match implies a Turbo linker. A copyright
     * banner found in a deep scan is separate compiler evidence. */
    if (!dos_linker(state, has_name(state, "TURBOCPP"), pd)) return false;
    return !state->options->deep_scan || (dos_borland(state, size, pd) && vintage_compilers(state, size, pd) && dos_extenders(state, pd));
}

static const char *legacy_os(unsigned os, bool ne)
{
    if (os == 1 || (ne && os == 0x81)) return "OS2";
    if (os == 2 || os == 4 || (ne && os == 0x82)) return "WINDOWS";
    if (os == 3) return "MSDOS";
    if (ne && os == 5) return "BORLANDOSSERVICES";
    return "UNKNOWN";
}

static const char *ne_type(xx_io_device *device, const xx_ne_header *header)
{
    int64_t at = header->nonresident_name_table_offset;
    int64_t end = at + header->nonresident_name_table_size;
    const char *type = "DLL";
    if (!(header->flags & 0x8000)) return "EXE";
    if (!at || end > xx_io_total_size(device)) return type;
    while (at < end) {
        char name[256];
        unsigned i, length = xx_io_get_u8(device, at++);
        if (!length || length > end - at || !xx_io_read_at(device, at, name, length)) break;
        for (i = 0; i < length; ++i) {
            if (name[i] >= 'A' && name[i] <= 'Z') name[i] = (char)(name[i] + 'a' - 'A');
        }
        name[length] = 0;
        if (xx_rt_strstr(name, "driver")) return "Driver";
        if (xx_rt_strstr(name, "font")) type = "Font";
        at += length + 2;
    }
    return type;
}

static bool ne_scan(xx_nfd_binary_state *state, int64_t offset, xx_pd_struct *pd)
{
    xx_ne ne;
    xx_ne_header header = {0};
    int64_t entry = -1, size = state->region->size;
    const char *version;
    unsigned os;
    if (xx_io_get_u16(state->device, offset, false) != 0x454e) return true;
    xx_ne_init(&ne, state->device, 0);
    if (!xx_ne_get_header(&ne, &header)) {
        header.target_os = xx_io_get_u8(state->device, offset + 0x36);
        header.flags = xx_io_get_u16(state->device, offset + 12, false);
    }
    if (xx_ne_handle_base_info(&ne.format, NULL)) {
        const xx_ne_entry *initial = xx_ne_get_entry(&ne, 0);
        if (initial && initial->is_initial && initial->has_file_offset && initial->offset < (uint64_t)size) entry = (int64_t)initial->offset;
        if (ne.format.overlay_size > 0 && ne.format.overlay_offset > 0) size = ne.format.overlay_offset;
    }
    xx_ne_destroy(&ne);
    os = header.target_os;
    version = os == 3 ? "4.x" : os == 0x81 || os == 0x82 ? "PharLap Dos Extender" : "";
    if (!nfd_exe_os(state, legacy_os(os, true), version, os == 4 || os == 5 ? "386" : "286", "16SEG", ne_type(state->device, &header), false, pd) ||
        !legacy_signatures(state, "g_NE_entrypoint_records", entry, pd) || !watcom(state, entry, pd) || !dos_linker(state, false, pd))
        return false;
    if (state->options->deep_scan) {
        if (!has_name(state, "BORLANDCPP") && xx_io_find_ansi_string_in_range(state->device, 0, size, "Borland C++ - Copyright 1995 Borland Intl.", pd) >= 0 &&
            !nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "BORLANDCPP", "1995", "", pd))
            return false;
        if (xx_io_find_ansi_string_in_range(state->device, 0, size, "Ginkel", pd) >= 0 &&
            !nfd_exe_record(state, XX_NFD_GROUP_INSTALLER, "INSTALLER", "SETUPSPECIALIST", "", "", pd))
            return false;
    }
    return !xx_pd_is_stopped(pd);
}

static const char *linear_arch(unsigned cpu)
{
    switch (cpu) {
        case 1: return "80286";
        case 2: return "80386";
        case 3: return "80486";
        case 4: return "80586";
        case 0x20: return "i860";
        case 0x21: return "N11";
        case 0x40: return "R2000";
        case 0x41: return "R6000";
        case 0x42: return "R4000";
        default: return "Unknown";
    }
}

static int64_t linear_entry(xx_linear_executable *reader)
{
    xx_linear_header_info header;
    xx_linear_object object;
    xx_linear_page_info page;
    uint32_t index, within;
    if (!xx_linear_get_header_info(reader, &header) || !header.page_size || !header.start_object ||
        !xx_linear_get_raw_object(reader, header.start_object - 1, &object, NULL) || !object.first_page || header.entry_offset >= object.virtual_size)
        return -1;
    index = header.entry_offset / header.page_size;
    within = header.entry_offset % header.page_size;
    if (index >= object.page_count || index > UINT32_MAX - (object.first_page - 1) || !xx_linear_get_page_info(reader, object.first_page - 1 + index, &page) ||
        !page.file_backed || page.type != XX_LINEAR_PAGE_TYPE_LEGAL || within >= page.declared_size)
        return -1;
    return page.file_offset + within;
}

static bool lx_linker(xx_nfd_binary_state *state, int64_t header, xx_pd_struct *pd)
{
    const xx_nfd_table *table = xx_nfd_find_table("g_MSDOS_linker_header_records", XX_NFD_TABLE_SIGNATURE);
    const xx_nfd_msrich_row *linker = NULL, *compiler = NULL;
    unsigned linker_build = 0, compiler_build = 0;
    bool microsoft = false, generic = false, rich = false;
    size_t i;
    int64_t at;
    if (table) {
        const xx_nfd_signature_row *rows = (const xx_nfd_signature_row *)table->rows;
        for (i = 0; i < table->row_count; ++i) {
            if (!xx_nfd_signature_match(rows + i, state->device, 0, NULL, NULL)) continue;
            if (!xx_rt_strcmp(rows[i].basic.record_name, "MICROSOFTLINKER")) microsoft = true;
            if (!xx_rt_strcmp(rows[i].basic.record_name, "GENERICLINKER")) generic = true;
        }
    }
    table = xx_nfd_find_table("g_MS_rich_records", XX_NFD_TABLE_MSRICH);
    at = header > 64 ? xx_io_find_ansi_string_in_range(state->device, 64, header - 64, "Rich", pd) : -1;
    if (at >= 84 && at <= header - 8 && table) {
        const xx_nfd_msrich_row *rows = (const xx_nfd_msrich_row *)table->rows;
        uint32_t mask = xx_io_get_u32(state->device, at + 4, false);
        int64_t start;
        for (start = at - 4; start > 64 && !xx_pd_is_stopped(pd); start -= 4) {
            if ((xx_io_get_u32(state->device, start, false) ^ mask) == UINT32_C(0x536e6144)) break;
        }
        if (start > 64 && (at - start) % 8 == 0) {
            for (start += 16; start <= at - 8 && !(linker && compiler) && !xx_pd_is_stopped(pd); start += 8) {
                uint32_t value = xx_io_get_u32(state->device, start, false) ^ mask;
                unsigned id = value >> 16, build = value & 0xffff;
                rich = true;
                for (i = 0; i < table->row_count; ++i) {
                    const xx_nfd_msrich_row *row = rows + i;
                    if ((row->id != UINT16_MAX && row->id != id) || (row->build != UINT32_MAX && row->build != build)) continue;
                    if (!linker && !xx_rt_strcmp(row->basic.record_type, "LINKER")) {
                        linker = row;
                        linker_build = build;
                    } else if (!compiler && !xx_rt_strcmp(row->basic.record_type, "COMPILER")) {
                        compiler = row;
                        compiler_build = build;
                    }
                }
            }
        }
    }
    if (!linker && (rich || (microsoft && !generic)) && !nfd_exe_record(state, XX_NFD_GROUP_LINKER, "LINKER", "MICROSOFTLINKER", "", "", pd)) return false;
    for (i = 0; i < 2; ++i) {
        const xx_nfd_msrich_row *row = i ? compiler : linker;
        xx_nfd_basic_info basic;
        char version[96];
        if (!row) continue;
        basic = row->basic;
        if (!xx_rt_strcmp(basic.record_name, "UNIVERSALTUPLECOMPILER")) basic.record_name = "VISUALCCPP";
        if (row->build == UINT32_MAX) {
            xx_rt_snprintf(version, sizeof(version), "%s.%u", basic.version, i ? compiler_build : linker_build);
            basic.version = version;
        }
        if (!xx_nfd_put_basic(state, i ? XX_NFD_GROUP_COMPILER : XX_NFD_GROUP_LINKER, &basic, NULL, NULL, pd)) return false;
    }
    return !xx_pd_is_stopped(pd);
}

static bool linear_scan(xx_nfd_binary_state *state, int64_t offset, xx_pd_struct *pd)
{
    xx_linear_executable reader;
    bool lx = state->file_type == XX_FILE_TYPE_LX;
    unsigned cpu, os;
    int64_t entry;
    if (xx_io_get_u32(state->device, offset, false) != (lx ? 0x584cU : 0x454cU)) return true;
    cpu = xx_io_get_u16(state->device, offset + 8, false);
    os = xx_io_get_u16(state->device, offset + 10, false);
    if (lx)
        xx_lx_init(&reader, state->device, 0);
    else
        xx_le_init(&reader, state->device, 0);
    entry = linear_entry(&reader);
    if (lx)
        xx_lx_destroy(&reader);
    else
        xx_le_destroy(&reader);
    return nfd_exe_os(state, legacy_os(os, false),
                      os == 3   ? "4.X"
                      : os == 4 ? "386"
                                : "",
                      linear_arch(cpu), lx ? "32-bit" : "16SEG", "EXE", false, pd) &&
           dos_linker(state, false, pd) && watcom(state, entry, pd) && (!lx || lx_linker(state, offset, pd));
}

static bool amiga_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    xx_amigahunk amiga;
    uint32_t magic = xx_io_get_u32(state->device, 0, true);
    bool ok;
    if (state->region->size <= 8 || (magic != XX_AMIGAHUNK_HUNK_HEADER && magic != XX_AMIGAHUNK_HUNK_UNIT)) return true;
    xx_amigahunk_init(&amiga, state->device, 0);
    (void)xx_amigahunk_handle_base_info(&amiga.format, NULL);
    ok = nfd_exe_os(state, "AMIGA", "", amiga.has_ppc_code ? "PPC" : "68K", amiga.has_reloc32 ? "32-bit" : "16-bit",
                    magic == XX_AMIGAHUNK_HUNK_HEADER ? "EXE" : "Object", true, pd);
    xx_amigahunk_destroy(&amiga);
    return ok;
}

bool xx_nfd_legacy_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    int64_t offset;
    switch (state->file_type) {
        case XX_FILE_TYPE_MSDOS: return dos_scan(state, pd);
        case XX_FILE_TYPE_COM: return com_scan(state, pd);
        case XX_FILE_TYPE_AMIGAHUNK: return amiga_scan(state, pd);
        case XX_FILE_TYPE_NE:
        case XX_FILE_TYPE_LE:
        case XX_FILE_TYPE_LX:
            if (state->region->size < 64 || xx_io_get_u16(state->device, 0, false) != 0x5a4d) return true;
            offset = xx_io_get_u32(state->device, 0x3c, false);
            if (offset >= state->region->size) return true;
            if (state->file_type == XX_FILE_TYPE_NE) return ne_scan(state, offset, pd);
            return linear_scan(state, offset, pd);
        default: return true;
    }
}
