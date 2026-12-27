/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Derived from SpecAbstract/modules/nfd_pe.cpp and nfd_pe_*.cpp.
 */
#include "xx_nfd_engine_pe.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/algo/entropy/xx_entropy.h"
#include "xx_nfd_engine_executable.h"

/* Keep the first match per name and source, then combine independent
 * observations in the format handlers. Section names alone are weak evidence. */
typedef enum pe_source { PE_HEADER, PE_ENTRY, PE_OVERLAY, PE_SECTION, PE_IMPORTS, PE_RESOURCE, PE_CODE, PE_ENTRY_SECTION } pe_source;

const nfd_pe_match *xx_nfd_pe_match(const nfd_pe_scan *scan, const char *name)
{
    size_t i;
    for (i = 0; i < scan->count; ++i) {
        if (pe_equal(scan->matches[i].name, name)) return &scan->matches[i];
    }
    return NULL;
}

static bool remember(nfd_pe_scan *scan, pe_source source, const xx_nfd_basic_info *basic, bool replace)
{
    nfd_pe_match *match;
    const xx_nfd_basic_info **slot;
    size_t index;
    for (index = 0; index < scan->count; ++index) {
        if (pe_equal(scan->matches[index].name, basic->record_name)) break;
    }
    if (index == scan->count) {
        if (scan->count == scan->capacity) {
            /* The number of distinct matches cannot exceed the number of
             * compiled rules and is independent of the file's section count. */
            size_t capacity = scan->capacity ? scan->capacity * 2 : 8;
            nfd_pe_match *items = (nfd_pe_match *)xx_rt_realloc(scan->matches, capacity * sizeof(*items));
            if (!items) {
                xx_pd_set_error(scan->pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NFD PE matches");
                return false;
            }
            scan->capacity = capacity;
            scan->matches = items;
        }
        xx_rt_memset(&scan->matches[index], 0, sizeof(*scan->matches));
        scan->matches[index].name = basic->record_name;
        ++scan->count;
    }
    match = scan->matches + index;
    switch (source) {
        case PE_HEADER: slot = &match->header; break;
        case PE_ENTRY: slot = &match->entry; break;
        case PE_OVERLAY: slot = &match->overlay; break;
        case PE_SECTION: slot = &match->section; break;
        case PE_IMPORTS: slot = &match->imports; break;
        case PE_RESOURCE: slot = &match->resource; break;
        case PE_CODE: slot = &match->code; break;
        case PE_ENTRY_SECTION: slot = &match->entry_section; break;
        default: return false;
    }
    if (replace || !*slot) *slot = basic;
    return true;
}

static bool eligible(const nfd_pe_scan *scan, const xx_nfd_basic_info *basic)
{
    return pe_equal(basic->file_type, "PE") || pe_equal(basic->file_type, scan->image.pe.bIs64 ? "PE64" : "PE32");
}

static bool signatures(nfd_pe_scan *scan, const char *table_name, pe_source source, int64_t offset, int64_t length)
{
    const xx_nfd_table *table = xx_nfd_find_table(table_name, XX_NFD_TABLE_SIGNATURE);
    const xx_nfd_signature_row *rows;
    xx_data_sig_context context;
    size_t i;
    if (!table) return false;
    if (offset < 0 || offset >= scan->state->region->size || !length) return true;
    if (!xx_data_sig_context_from_memory_map(&context, &scan->image.pe.map)) return false;
    rows = (const xx_nfd_signature_row *)table->rows;
    for (i = 0; i < table->row_count; ++i) {
        const xx_nfd_basic_info *basic = &rows[i].basic;
        bool matched;
        if (xx_pd_is_stopped(scan->pd)) return false;
        if (!eligible(scan, basic) && source != PE_OVERLAY && !(source == PE_HEADER && pe_equal(basic->file_type, "MSDOS"))) continue;
        if (source == PE_CODE || source == PE_ENTRY_SECTION) {
            matched = xx_io_signature_find(scan->state->device, offset, length, &rows[i].signature, &context, scan->pd) >= 0;
        } else {
            matched = xx_nfd_signature_match(&rows[i], scan->state->device, offset, &context, NULL);
        }
        if (matched && !remember(scan, source, basic, false)) return false;
    }
    return true;
}

static bool import_hash(nfd_pe_scan *scan, const xx_nfd_table *table, uint64_t value1, uint64_t value2)
{
    const xx_nfd_const_row *rows;
    size_t i;
    if (!table) return false;
    rows = (const xx_nfd_const_row *)table->rows;
    for (i = 0; i < table->row_count; ++i) {
        if (xx_nfd_const_match(&rows[i], value1, value2) && eligible(scan, &rows[i].basic) &&
            !remember(scan, PE_IMPORTS, &rows[i].basic, rows[i].value1 == UINT32_MAX))
            return false;
    }
    return true;
}

static bool scan_directories(nfd_pe_scan *scan)
{
    xx_pe_inspection *pe = &scan->image.pe;
    const xx_nfd_table *positions = xx_nfd_find_table("_PE_importpositionhash_records", XX_NFD_TABLE_CONST);
    const xx_nfd_table *sections = xx_nfd_find_table("_PE_sectionNames_records", XX_NFD_TABLE_STRING);
    const xx_nfd_table *resources = xx_nfd_find_table("_PE_resources_records", XX_NFD_TABLE_RESOURCE);
    const xx_nfd_string_row *section_rows;
    const xx_nfd_resource_row *resource_rows;
    int index;
    size_t i;
    if (!sections || !resources || !positions) return false;
    section_rows = (const xx_nfd_string_row *)sections->rows;
    resource_rows = (const xx_nfd_resource_row *)resources->rows;
    index = xx_pe_inspect_section_number_by_rva(pe, pe->nAddressOfEntryPoint);
    if (index >= 0 && index < pe->nSectionCount) scan->entry = &pe->pSections[index];
    for (index = 0; index < pe->nSectionCount; ++index) {
        const xx_pe_inspect_section *section = pe->pSections + index;
        size_t length = xx_rt_strlen(section->sName);
        if (xx_pd_is_stopped(scan->pd)) return false;
        if (section->nMappedSize > 0) {
            if ((!scan->code && (section->nCharacteristics & 0x20U)) || pe_equal(section->sName, ".text")) scan->code = section;
            if (pe_equal(section->sName, ".rdata")) scan->rdata = section;
            if (pe_equal(section->sName, ".data")) scan->data = section;
        }
        for (i = 0; i < sections->row_count; ++i) {
            if (xx_nfd_string_match(&section_rows[i], section->sName, length) && eligible(scan, &section_rows[i].basic) &&
                !remember(scan, PE_SECTION, &section_rows[i].basic, false))
                return false;
        }
    }
    if (!import_hash(scan, xx_nfd_find_table("_PE_importhash_records", XX_NFD_TABLE_CONST), pe->nImportHash64, pe->nImportHash32) ||
        !import_hash(scan, xx_nfd_find_table("_PE_importhash_records_armadillo", XX_NFD_TABLE_CONST), pe->nImportHash64, pe->nImportHash32))
        return false;
    for (index = 0; index < pe->nImportCount; ++index) {
        if (xx_pd_is_stopped(scan->pd) || !import_hash(scan, positions, (uint64_t)index, pe->pImports[index].nPositionHash)) return false;
    }
    for (i = 0; i < resources->row_count; ++i) {
        const xx_nfd_resource_row *row = resource_rows + i;
        if (!eligible(scan, &row->basic)) continue;
        for (index = 0; index < pe->nResourceCount && index < 10000; ++index) {
            const xx_pe_inspect_resource *res = pe->pResources + index;
            if (xx_pd_is_stopped(scan->pd)) return false;
            if (!xx_nfd_resource_match(row, res->pTypeName, res->nTypeId, res->pName, res->nNameId)) continue;
            if (!remember(scan, PE_RESOURCE, &row->basic, false)) return false;
            break;
        }
    }
    return true;
}

static bool scan_signatures(nfd_pe_scan *scan)
{
    xx_pe_inspection *pe = &scan->image.pe;
    if (!signatures(scan, "g_MSDOS_linker_header_records", PE_HEADER, 0, -1) || !signatures(scan, "_PE_header_records", PE_HEADER, 0, -1) ||
        !signatures(scan, "_PE_entrypoint_records", PE_ENTRY, pe->nEntryPointOffset, -1) ||
        !signatures(scan, "_PE_entrypointExp_records", PE_ENTRY, pe->nEntryPointOffset, -1))
        return false;
    if (pe->nOverlaySize > 0 && (!signatures(scan, "g_binary_records", PE_OVERLAY, pe->nOverlayOffset, pe->nOverlaySize) ||
                                 !signatures(scan, "g_archive_records", PE_OVERLAY, pe->nOverlayOffset, pe->nOverlaySize) ||
                                 !signatures(scan, "g_PE_overlay_records", PE_OVERLAY, pe->nOverlayOffset, pe->nOverlaySize)))
        return false;
    if (!scan_directories(scan)) return false;
    if (scan->state->options->deep_scan) {
        if (scan->code && scan->image.bIsNet && !signatures(scan, "_PE_dot_codesection_records", PE_CODE, scan->code->nMappedOffset, scan->code->nMappedSize))
            return false;
        if (scan->code && !signatures(scan, "_PE_codesection_records", PE_CODE, scan->code->nMappedOffset, scan->code->nMappedSize)) return false;
        if (scan->entry && !signatures(scan, "_PE_entrypointsection_records", PE_ENTRY_SECTION, scan->entry->nMappedOffset, scan->entry->nMappedSize))
            return false;
    }
    return !xx_pd_is_stopped(scan->pd);
}

static bool starts_folded(const char *text, const char *prefix)
{
    if (!text) return false;
    while (*prefix) {
        if (xx_rt_ascii_tolower((unsigned char)*text++) != xx_rt_ascii_tolower((unsigned char)*prefix++)) return false;
    }
    return true;
}

static bool has_import(const xx_pe_inspection *pe, const char *name)
{
    int i;
    for (i = 0; i < pe->nImportCount; ++i) {
        const char *item = pe->pImports[i].pName;
        if (starts_folded(item, name) && item[xx_rt_strlen(name)] == 0) return true;
    }
    return false;
}

static const char *windows_version(const xx_pe_inspection *pe)
{
    uint32_t version = ((uint32_t)pe->nMajorOperatingSystemVersion << 16) | pe->nMinorOperatingSystemVersion;
    if (pe->bIs64 && version < 0x50002) version = 0x50002;
    switch (version) {
        case 0x3000a: return "NT 3.1";
        case 0x30032: return "NT 3.5";
        case 0x30033: return "NT 3.51";
        case 0x40000: return "95";
        case 0x40001: return "98";
        case 0x40009: return "Millenium";
        case 0x50000: return "2000";
        case 0x50001: return "XP";
        case 0x50002: return "Server 2003";
        case 0x60000: return "Vista";
        case 0x60001: return "7";
        case 0x60002: return "8";
        case 0x60003: return "8.1";
        case 0xa0000: return "10";
        default: return pe->bIs64 ? "Server 2003" : "XP";
    }
}

static bool operating_system(nfd_pe_scan *scan)
{
    const xx_pe_inspection *pe = &scan->image.pe;
    const char *arch, *os = "WINDOWS", *type = "Application";
    switch (pe->nMachine) {
        case 0x014c: arch = "I386"; break;
        case 0xfd1d:
        case 0x8664: arch = "AMD64"; break;
        case 0x0200: arch = "IA64"; break;
        case 0x01c0: arch = "ARM"; break;
        case 0x01c2: arch = "THUMB"; break;
        case 0x01c4: arch = "ARMNT"; break;
        case 0xaa64: arch = "ARM64"; break;
        case 0x01f0: arch = "POWERPC"; break;
        case 0x0166: arch = "R4000"; break;
        default: arch = "Unknown"; break;
    }
    switch (pe->nSubsystem) {
        case 1:
        case 8: type = has_import(pe, "ntdll.dll") ? "Native" : "Driver"; break;
        case 2: type = "GUI"; break;
        case 3: type = "Console"; break;
        case 5:
            os = "OS2";
            type = "Console";
            break;
        case 7:
            os = "POSIX";
            type = "Console";
            break;
        case 9:
            os = "WINDOWSCE";
            type = "CE GUI";
            break;
        case 10:
            os = "UEFI";
            type = "EFI application";
            break;
        case 11:
            os = "UEFI";
            type = "EFI boot service driver";
            break;
        case 12:
            os = "UEFI";
            type = "EFI runtime driver";
            break;
        case 13: os = "UEFI"; break;
        case 14:
        case 17:
            os = "XBOX";
            type = "Xbox application";
            break;
    }
    if (pe->nMachine == 0xfd1d) os = "LINUX";
    if (pe->nCharacteristics & 0x2000U) type = "DLL";
    return nfd_exe_os(scan->state, os, pe_equal(os, "WINDOWS") ? windows_version(pe) : "", arch, pe->bIs64 ? "64-bit" : "32-bit", type, false, scan->pd);
}

/* Rich version fields after VS 2015 use a common product ID. Recover the
 * toolset minor revision from the build unless the linker supplies it. */
static unsigned rich_minor(unsigned build)
{
    static const struct {
        unsigned limit, minor;
    } versions[] = {{25506, 10}, {25830, 11}, {26128, 12}, {26428, 13}, {26726, 14}, {26926, 15}, {27508, 16}, {27702, 20},
                    {27905, 21}, {28105, 22}, {28314, 23}, {28610, 24}, {28805, 25}, {29110, 26}, {29333, 27}, {30133, 28},
                    {30401, 29}, {30818, 30}, {31114, 31}, {31424, 32}, {31721, 33}, {32019, 34}, {32323, 35}, {32822, 36},
                    {33130, 37}, {33520, 38}, {33811, 39}, {34120, 40}, {34436, 41}, {34808, 42}, {35000, 43}, {35214, 44}};
    size_t i;
    for (i = 0; i < sizeof(versions) / sizeof(versions[0]); ++i) {
        if (build < versions[i].limit) return versions[i].minor;
    }
    return 50;
}

typedef struct rich_tool {
    const char *name;
    const char *info;
    char version[40];
} rich_tool;

static bool rich_tools(nfd_pe_scan *scan, rich_tool *linker, rich_tool *compiler)
{
    const xx_pe_inspection *pe = &scan->image.pe;
    const xx_nfd_table *table = xx_nfd_find_table("g_MS_rich_records", XX_NFD_TABLE_MSRICH);
    const xx_nfd_msrich_row *rules;
    rich_tool assembler = {0}, basic = {0};
    int i;
    size_t j;
    if (!table) return false;
    rules = (const xx_nfd_msrich_row *)table->rows;
    for (i = 0; i < pe->nRichCount; ++i) {
        const xx_pe_inspect_rich_record *item = pe->pRichRecords + i;
        if (xx_pd_is_stopped(scan->pd)) return false;
        for (j = 0; j < table->row_count; ++j) {
            const xx_nfd_msrich_row *rule = rules + j;
            const char *name = rule->basic.record_name;
            rich_tool *target = NULL;
            char version[40];
            unsigned major;
            if (!xx_nfd_msrich_match(rule, item->nId, item->nVersion)) continue;
            if (pe_equal(rule->basic.record_type, "LINKER"))
                target = linker;
            else if (pe_equal(rule->basic.record_type, "COMPILER")) {
                target = compiler;
                if (pe_equal(name, "UNIVERSALTUPLECOMPILER")) {
                    if (pe_equal(rule->basic.info, "Basic")) {
                        target = &basic;
                        name = "VISUALBASIC";
                    } else
                        name = "VISUALCCPP";
                } else if (pe_equal(name, "MASM"))
                    target = &assembler;
            } else
                continue;
            major = (unsigned)xx_rt_strtol(rule->basic.version, NULL, 10);
            if (rule->build != UINT32_MAX)
                xx_rt_snprintf(version, sizeof(version), "%s", rule->basic.version);
            else if (major >= 14 && item->nVersion > 25000) {
                unsigned minor = rich_minor(item->nVersion);
                if (target == linker && pe->nMinorLinkerVersion >= 10 && pe->nMinorLinkerVersion <= 40) minor = pe->nMinorLinkerVersion;
                xx_rt_snprintf(version, sizeof(version), "%u.%u.%u", major, minor, (unsigned)item->nVersion);
            } else
                xx_rt_snprintf(version, sizeof(version), "%s.%u", rule->basic.version, (unsigned)item->nVersion);
            if (xx_rt_strcmp(version, target->version) >= 0) {
                target->name = name;
                target->info = target == &basic ? "Native" : rule->basic.info;
                xx_rt_snprintf(target->version, sizeof(target->version), "%s", version);
            }
        }
    }
    if (basic.name)
        *compiler = basic;
    else if (!compiler->name)
        *compiler = assembler;
    return true;
}

static const char *studio_version(const char *compiler, const char *linker)
{
    /* Version labels from the Microsoft handler in nfd_pe_compilers.cpp. */
    static const struct {
        const char *version, *studio;
    } compiler_labels[] = {
        {"12.00.8168", "6.0"},
        {"12.00.8804", "6.0 SP5-SP6"},
        {"12.00.8447", "6.0 SP5"},
        {"13.00.9176", "Windows XP SP1 DDK"},
        {"13.00.9466", "2002(.NET) 7.0.9466"},
        {"13.10.3052", "2003"},
        {"13.10.3077", "2003(.NET) 7.0.1.3088"},
        {"13.10.4035", "Windows Server 2003 SP1 DDK"},
        {"13.10.6030", "2003(.NET) SP1 (kb918007)"},
        {"14.00.40310", "Windows Server 2003 SP1 DDK (for AMD64)"},
        {"14.00.40607", "2005 Beta 1 [8.0]"},
        {"14.00.50215", "2005 Beta 2 [8.0]"},
        {"14.00.50320", "2005 [8.0]"},
        {"14.00.50727", "2005 SP1"},
        {"15.00.20706", "2008 Beta 2 [9.0]"},
        {"15.00.21022", "2008 (9.0.21022.8 RTM)"},
        {"15.00.30411", "2008 with Feature Pack"},
        {"15.00.30729", "2008 SP1 (9.0.30729.1 SP)"},
        {"16.00.20506", "2010 Beta 1"},
        {"16.00.21003", "2010 Beta 2"},
        {"16.00.30319", "2010 (10.0.30319.1 RTMRel)"},
        {"16.00.40219", "2010 SP1 kb 983509 (10.0.40219.1 SP1Rel)"},
        {"17.00.50727", "2012 Premium (11.0.50727.1 RTMREL)"},
        {"17.00.51025", "2012 November CTP [11.0]"},
        {"17.00.51106", "2012 Update 1 (17.00.51106.1 Update 1)"},
        {"17.00.60315", "2012 Update 2 (17.00.60315.1 Update 2)"},
        {"17.00.60610", "2012 Update 3 (17.00.60610.1 Update 3)"},
        {"17.00.61030", "2012 Premium Update 4 (11.0.61030.00 Update 4)"},
        {"18.00.20617", "2013 Preview [12.0]"},
        {"18.00.20827", "2013 RC [12.0]"},
        {"18.00.21005", "2013 RTM"},
        {"18.00.21114", "2013 November CTP [12.0]"},
        {"18.00.30324", "2013 Update2 RC [12.0]"},
        {"18.00.30501", "2013 12.0.30501.00 Update 2"},
        {"18.00.30723", "2013 12.0.30723.00 Update 3"},
        {"18.00.31101", "2013 12.0.31101.00 Update 4"},
        {"18.00.40629", "2013 12.0.40629.00 Update 5"},
    };
    static const struct {
        const char *version, *studio;
    } linker_labels[] = {
        {"4.00", "4.0"},
        {"4.20", "4.2"},
        {"5.00", "5.0"},
        {"6.00", "6.0"},
        {"7.00", "2002"},
        {"7.10", "2003"},
        {"8.00", "2005"},
        {"9.00", "2008"},
        {"10.00", "2010"},
        {"11.00", "2012"},
        {"12.00", "2013"},
        {"14.00", "2015"},
        {"14.10", "2017 version 15.0-15.2"},
        {"14.11", "2017 version 15.3-15.4"},
        {"14.12", "2017 version 15.5"},
        {"14.13", "2017 version 15.6"},
        {"14.14", "2017 version 15.7"},
        {"14.15", "2017 version 15.8"},
        {"14.16", "2017 version 15.9"},
        {"14.20", "2019 version 16.0"},
        {"14.21", "2019 version 16.1"},
        {"14.22", "2019 version 16.2"},
        {"14.23", "2019 version 16.3"},
        {"14.24", "2019 version 16.4"},
        {"14.25", "2019 version 16.5"},
        {"14.26", "2019 version 16.6"},
        {"14.27", "2019 version 16.7"},
        {"14.28", "2019 version 16.8-16.9"},
        {"14.29", "2019 version 16.11"},
        {"14.30", "2022 version 17.0"},
        {"14.31", "2022 version 17.1"},
        {"14.32", "2022 version 17.2"},
        {"14.33", "2022 version 17.3"},
        {"14.34", "2022 version 17.4"},
        {"14.35", "2022 version 17.5"},
        {"14.36", "2022 version 17.6"},
        {"14.37", "2022 version 17.7"},
        {"14.38", "2022 version 17.8"},
        {"14.39", "2022 version 17.9"},
        {"14.40", "2022 version 17.10"},
        {"14.41", "2022 version 17.11"},
        {"14.42", "2022 version 17.12"},
        {"14.43", "2022 version 17.13"},
        {"14.44", "2022 version 17.14"},
        {"14.50", "2026 version 18.00-18.03"},
        {"14.51", "2026 version 18.04"},
    };
    size_t i;
    for (i = 0; i < sizeof(compiler_labels) / sizeof(compiler_labels[0]); ++i) {
        if (pe_equal(compiler, compiler_labels[i].version)) return compiler_labels[i].studio;
    }
    for (i = 0; i < sizeof(linker_labels) / sizeof(linker_labels[0]); ++i) {
        size_t length = xx_rt_strlen(linker_labels[i].version);
        if (!xx_rt_strncmp(linker, linker_labels[i].version, length) && (!linker[length] || linker[length] == '.')) return linker_labels[i].studio;
    }
    return "";
}

static const xx_pe_inspect_section *section_named(const xx_pe_inspection *pe, const char *name)
{
    int i;
    for (i = 0; i < pe->nSectionCount; ++i) {
        if (pe_equal(pe->pSections[i].sName, name)) return pe->pSections + i;
    }
    return NULL;
}

static bool section_text(nfd_pe_scan *scan, const xx_pe_inspect_section *section, const char *text)
{
    return section && section->nMappedSize > 0 &&
           xx_io_find_ansi_string_in_range(scan->state->device, section->nMappedOffset, section->nMappedSize, text, scan->pd) >= 0;
}

/* Return only printable metadata inside the given section, with a bounded
 * length even if the input lacks a terminator. */
bool xx_nfd_pe_after_marker(nfd_pe_scan *scan, const xx_pe_inspect_section *section, const char *marker, char *out, size_t capacity)
{
    int64_t found, left;
    size_t count, i;
    if (!capacity || !section || section->nMappedSize <= 0) return false;
    found = xx_io_find_ansi_string_in_range(scan->state->device, section->nMappedOffset, section->nMappedSize, marker, scan->pd);
    if (found < 0) return false;
    found += (int64_t)xx_rt_strlen(marker);
    left = section->nMappedOffset + section->nMappedSize - found;
    if (left <= 0) return false;
    count = left < (int64_t)capacity ? (size_t)left : capacity - 1;
    if (!xx_io_read_at(scan->state->device, found, out, count)) return false;
    for (i = 0; i < count && out[i] >= 32 && out[i] <= 126; ++i) {
    }
    out[i] = 0;
    return true;
}

static bool microsoft(nfd_pe_scan *scan)
{
    const xx_pe_inspection *pe = &scan->image.pe;
    const nfd_pe_match *ms = xx_nfd_pe_match(scan, "MICROSOFTLINKER");
    const nfd_pe_match *generic = xx_nfd_pe_match(scan, "GENERICLINKER");
    const nfd_pe_match *cpp = xx_nfd_pe_match(scan, "VISUALCCPP");
    const nfd_pe_match *turbo = xx_nfd_pe_match(scan, "TURBOLINKER");
    rich_tool linker = {0}, compiler = {0};
    const char *vb = NULL;
    int i;
    if (!rich_tools(scan, &linker, &compiler)) return false;
    if ((ms && ms->header && !generic) || (generic && scan->image.bIsNet)) linker.name = "MICROSOFTLINKER";
    if (generic && scan->image.bIsNet && !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "VISUALCSHARP", "", "")) return false;
    if (!scan->image.bIsNet) {
        if (has_import(pe, "MSVBVM60.DLL"))
            vb = "6.0";
        else if (has_import(pe, "MSVBVM50.DLL"))
            vb = "5.0";
        else if (has_import(pe, "VB40032.DLL"))
            vb = "4.0";
    }
    if (vb && !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "VISUALBASIC", vb, "")) return false;
    if (cpp && cpp->entry && !pe_equal(compiler.name, "VISUALCCPP")) {
        compiler.name = "VISUALCCPP";
        compiler.info = "";
        xx_rt_snprintf(compiler.version, sizeof(compiler.version), "%s", cpp->entry->version);
    }
    if (scan->state->options->deep_scan && section_text(scan, scan->data, "CMFCComObject")) {
        if (!pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "MFC", "", "Static")) return false;
        if (!compiler.name) compiler.name = "VISUALCCPP";
    }
    for (i = 0; i < pe->nImportCount; ++i) {
        const char *name = pe->pImports[i].pName;
        if (starts_folded(name, "mfc") && name[3] >= '0' && name[3] <= '9') {
            unsigned version = (unsigned)xx_rt_strtol(name + 3, NULL, 10);
            char label[32];
            if (version == 0 || version > 9999) continue;
            xx_rt_snprintf(label, sizeof(label), "%u.%u0", version / 10, version % 10);
            if (!pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "MFC", label, xx_rt_strstr(name, "U.DLL") ? "Unicode" : "")) return false;
            if (!compiler.name) compiler.name = "VISUALCCPP";
            break;
        }
    }
    if (pe_equal(compiler.name, "VISUALCCPP")) linker.name = "MICROSOFTLINKER";
    if (linker.name || (turbo && turbo->header)) {
        if (!linker.version[0])
            xx_rt_snprintf(linker.version, sizeof(linker.version), "%u.%02u", (unsigned)pe->nMajorLinkerVersion, (unsigned)pe->nMinorLinkerVersion);
        if (!pe_put(scan, XX_NFD_GROUP_LINKER, "LINKER", linker.name ? linker.name : "TURBOLINKER", linker.version, linker.info)) return false;
    }
    if (compiler.name && !(vb && pe_equal(compiler.name, "VISUALBASIC")) &&
        !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", compiler.name, compiler.version, compiler.info))
        return false;
    if (pe_equal(compiler.name, "VISUALCCPP")) {
        return pe_put(scan, XX_NFD_GROUP_TOOL, "TOOL", "MICROSOFTVISUALSTUDIO", studio_version(compiler.version, linker.version), "");
    }
    if (pe_equal(compiler.name, "MASM") && pe_equal(compiler.version, "6.14.8444") && pe_equal(linker.version, "5.12.8078"))
        return pe_put(scan, XX_NFD_GROUP_TOOL, "TOOL", "MASM32", "8-11", "");
    return true;
}

static bool tiny_c(const xx_pe_inspection *pe)
{
    int count = pe->bIs64 ? 3 : 2;
    if (pe->nMajorLinkerVersion != 6 || pe->nMinorLinkerVersion || (pe->nSectionCount != count && pe->nSectionCount != count + 2)) return false;
    if (!pe_equal(pe->pSections[0].sName, ".text") || !pe_equal(pe->pSections[1].sName, ".data")) return false;
    if (pe->bIs64 && !pe_equal(pe->pSections[2].sName, ".pdata")) return false;
    if (pe->nSectionCount > count && (!pe_equal(pe->pSections[count].sName, ".stab") || !pe_equal(pe->pSections[count + 1].sName, ".stabstr"))) return false;
    return has_import(pe, "msvcrt.dll");
}

static bool watcom(nfd_pe_scan *scan)
{
    const xx_pe_inspection *pe = &scan->image.pe;
    const nfd_pe_match *linker = xx_nfd_pe_match(scan, "WATCOMLINKER");
    const nfd_pe_match *compiler = xx_nfd_pe_match(scan, "WATCOMCCPP");
    const xx_nfd_basic_info *header = linker ? linker->header : NULL;
    const xx_nfd_basic_info *entry = compiler ? compiler->entry : NULL;
    const char *name = "WATCOMCCPP", *version = entry ? entry->version : "";
    char linker_version[16] = {0}, year[5] = {0};
    int64_t offset = pe->nEntryPointOffset;
    if (offset >= 0 && offset < scan->state->region->size) {
        int64_t length = scan->state->region->size - offset;
        bool open;
        if (length > 0x100) length = 0x100;
        open = xx_io_find_ansi_string_in_range(scan->state->device, offset, length, "Open Watcom", scan->pd) >= 0;
        if (open || xx_io_find_ansi_string_in_range(scan->state->device, offset, length, "WATCOM", scan->pd) >= 0) {
            const char *prefix = open ? " 2002-" : ". 1988-";
            int64_t at = xx_io_find_ansi_string_in_range(scan->state->device, offset, length, prefix, scan->pd);
            name = open ? "OPENWATCOMCCPP" : "WATCOMCCPP";
            version = open ? "2002" : "1988";
            if (at >= 0 && scan->state->region->size - at >= (int64_t)xx_rt_strlen(prefix) + 4) {
                if (!xx_io_read_at(scan->state->device, at + (int64_t)xx_rt_strlen(prefix), year, 4)) return false;
                if (year[0] >= '0' && year[0] <= '9' && year[1] >= '0' && year[1] <= '9' && year[2] >= '0' && year[2] <= '9' && year[3] >= '0' &&
                    year[3] <= '9')
                    version = year;
            }
        }
    }
    if (!header && !entry && !version[0]) return true;
    if (header) xx_rt_snprintf(linker_version, sizeof(linker_version), "%u.%02u", (unsigned)pe->nMajorLinkerVersion, (unsigned)pe->nMinorLinkerVersion);
    return pe_put(scan, XX_NFD_GROUP_LINKER, "LINKER", "WATCOMLINKER", linker_version, header ? header->info : "") &&
           pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", name, version, "");
}

static bool native_tools(nfd_pe_scan *scan)
{
    static const char *const qt_dlls[] = {"QtCore4.dll", "QtCored4.dll", "Qt5Core.dll", "Qt5Cored.dll", "Qt6Core.dll", "Qt6Cored.dll"};
    static const char *const qt_versions[] = {"4.X", "5.X", "6.X"};
    const xx_pe_inspection *pe = &scan->image.pe;
    const nfd_pe_match *qt = xx_nfd_pe_match(scan, "QT");
    const nfd_pe_match *gcc = xx_nfd_pe_match(scan, "GCC");
    const nfd_pe_match *generic = xx_nfd_pe_match(scan, "GENERICLINKER");
    const nfd_pe_match *rust = xx_nfd_pe_match(scan, "RUST");
    const xx_pe_inspect_section *crashpad = section_named(pe, "CPADinfo");
    const char *tool = NULL;
    const char *tool_version = "";
    size_t i;
    int j;
    if (tiny_c(pe) && !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "TINYC", "", pe->nSectionCount > 3 ? "debug" : "")) return false;
    if (section_named(pe, ".stab") && section_named(pe, ".stabstr") && !pe_put(scan, XX_NFD_GROUP_DEBUG_DATA, "DEBUGDATA", "STABSDEBUGINFO", "", ""))
        return false;
    for (i = 0; i < sizeof(qt_dlls) / sizeof(qt_dlls[0]); ++i) {
        if (!has_import(pe, qt_dlls[i])) continue;
        if (!pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "QT", qt_versions[i / 2], (i & 1) ? "Debug" : "")) return false;
        break;
    }
    if (i == sizeof(qt_dlls) / sizeof(qt_dlls[0]) && qt && qt->section &&
        !xx_nfd_put_basic(scan->state, XX_NFD_GROUP_LIBRARY, qt->section, NULL, NULL, scan->pd))
        return false;
    if (has_import(pe, "msys-1.0.dll")) {
        tool = "MSYS";
        tool_version = "1.0";
    } else if ((gcc && gcc->entry) || xx_nfd_pe_match(scan, "MINGW") || has_import(pe, "libgcc_s_dw2-1.dll") ||
               (scan->state->options->deep_scan && section_text(scan, scan->rdata, "Mingw-w64 runtime failure:"))) {
        tool = "MINGW";
        if (pe->nMajorLinkerVersion == 2) {
            switch (pe->nMinorLinkerVersion) {
                case 23: tool_version = "4.7.0-4.8.0"; break;
                case 24: tool_version = "4.8.2-4.9.2"; break;
                case 25: tool_version = "5.3.0"; break;
                case 29:
                case 30: tool_version = "7.3.0"; break;
            }
        }
    }
    for (j = 0; j < pe->nImportCount; ++j) {
        if (starts_folded(pe->pImports[j].pName, "cygwin")) {
            tool = "CYGWIN";
            tool_version = "";
            break;
        }
    }
    if (tool) {
        if (!pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "GCC", "", "") || !pe_put(scan, XX_NFD_GROUP_TOOL, "TOOL", tool, tool_version, "")) return false;
        if (xx_nfd_pe_match(scan, "GENERICLINKER")) {
            char version[20];
            xx_rt_snprintf(version, sizeof(version), "%u.%u", (unsigned)pe->nMajorLinkerVersion, (unsigned)pe->nMinorLinkerVersion);
            if (!pe_put(scan, XX_NFD_GROUP_LINKER, "LINKER", "GNULINKER", version, "")) return false;
        }
    }
    if (xx_nfd_pe_match(scan, "GO") && !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "GO", "1.X", "")) return false;
    if (xx_nfd_pe_match(scan, "EXCELSIORJET") &&
        (!pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "EXCELSIORJET", "", "") || !pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "JAVA", "", "Native")))
        return false;
    if (crashpad && crashpad->nMappedSize >= 12 && xx_io_get_u32(scan->state->device, crashpad->nMappedOffset, false) == 0x43506164) {
        char version[24];
        xx_rt_snprintf(version, sizeof(version), "%u.0", (unsigned)xx_io_get_u32(scan->state->device, crashpad->nMappedOffset + 8, false));
        if (!pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "CHROMIUMCRASHPAD", version, "")) return false;
    }
    if (section_named(pe, ".buildid") || (scan->state->options->deep_scan && section_text(scan, scan->rdata, "LLD PDB."))) {
        char version[24];
        xx_rt_snprintf(version, sizeof(version), "%u.%u", (unsigned)pe->nMajorLinkerVersion, (unsigned)pe->nMinorLinkerVersion);
        if (!pe_put(scan, XX_NFD_GROUP_LINKER, "LINKER", "LLD", version, "")) return false;
    }
    if (scan->state->options->deep_scan && scan->rdata) {
        /* The Rust entry-point pattern also occurs in MSVC programs. */
        if (rust && rust->entry && pe->pDirRVA[XX_PE_INSPECT_DIR_TLS] &&
            xx_pe_inspect_section_number_by_rva(&scan->image.pe, pe->pDirRVA[XX_PE_INSPECT_DIR_TLS]) >= 0 &&
            section_text(scan, scan->rdata, "Local\\RustBacktraceMutex") && !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "RUST", "", ""))
            return false;
        if (generic && generic->header && generic->header->variant == 1 &&
            !nfd_exe_zig(scan->state, scan->rdata->nMappedOffset, scan->rdata->nMappedSize, scan->pd))
            return false;
        if ((section_text(scan, scan->rdata, "io.nim") || section_text(scan, scan->rdata, "fatal.nim")) &&
            !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "NIM", "", ""))
            return false;
    }
    if (scan->state->options->deep_scan && scan->data) {
        char version[160];
        char *end;
        if (xx_nfd_pe_after_marker(scan, scan->data, "FPC ", version, sizeof(version))) {
            end = xx_rt_strstr(version, " - ");
            if (end) *end = 0;
            if (!pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "FPC", version, "")) return false;
            if (xx_nfd_pe_after_marker(scan, scan->data, "Lazarus LCL: ", version, sizeof(version)) ||
                xx_nfd_pe_after_marker(scan, scan->rdata, "Lazarus LCL: ", version, sizeof(version))) {
                end = xx_rt_strchr(version, ' ');
                if (end) *end = 0;
                if (!pe_put(scan, XX_NFD_GROUP_TOOL, "TOOL", "LAZARUS", version, "")) return false;
            }
        } else if (section_text(scan, scan->data, "\x0eRuntime error ") && !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "FPC", "", ""))
            return false;
        if (xx_nfd_pe_after_marker(scan, scan->data, "@(#) FLEXlm ", version, 51)) {
            end = xx_rt_strchr(version, ' ');
            if (end) *end = 0;
            if (!pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "FLEXLM", version[0] == 'v' ? version + 1 : version, "")) return false;
        }
    }
    return true;
}

static bool installers_and_resources(nfd_pe_scan *scan)
{
    const xx_pe_inspection *pe = &scan->image.pe;
    xx_io_device *device = scan->state->device;
    int64_t security = pe->pDirRVA[XX_PE_INSPECT_DIR_SECURITY];
    uint32_t size = pe->pDirSize[XX_PE_INSPECT_DIR_SECURITY];
    int i;
    if (security > 0 && size >= 8 && nfd_exe_range(scan->state, security, size) && xx_io_get_u32(device, security, false) >= 8 &&
        xx_io_get_u32(device, security, false) <= size && xx_io_get_u16(device, security + 4, false) == 0x200 &&
        xx_io_get_u16(device, security + 6, false) == 2 && !pe_put(scan, XX_NFD_GROUP_SIGN_TOOL, "SIGNTOOL", "WINAUTH", "2.0", "PKCS #7"))
        return false;
    if ((xx_rt_strstr(pe->pManifest ? pe->pManifest : "", "AdvancedInstallerSetup") ||
         (scan->state->options->deep_scan && section_text(scan, scan->rdata, "Software\\Caphyon\\Advanced Installer"))) &&
        !pe_put(scan, XX_NFD_GROUP_INSTALLER, "INSTALLER", "ADVANCEDINSTALLER", "", ""))
        return false;
    if (pe->pManifest && xx_rt_strstr(pe->pManifest, "sfxcab.exe") && !pe_put(scan, XX_NFD_GROUP_SFX, "SFX", "CAB", "", "")) return false;
    for (i = 0; i < pe->nResourceCount; ++i) {
        const xx_pe_inspect_resource *res = pe->pResources + i;
        if (res->nTypeId == 10 && pe_equal(res->pName, "SCRIPT") && !pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "AUTOIT", "3.XX", "")) return false;
    }
    for (i = 0; i < pe->nVersionCount; ++i) {
        const xx_pe_inspect_version_record *item = pe->pVersionRecords + i;
        if (pe_equal(item->pKey, "FileDescription") && pe_equal(item->pValue, "Compiled AutoIt Script")) {
            char version[24];
            xx_rt_snprintf(version, sizeof(version), "%u.%u", (unsigned)(pe->nFileVersionMS >> 16), (unsigned)(pe->nFileVersionMS & 0xffff));
            if (!pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "AUTOIT", version, "")) return false;
        }
    }
    return true;
}

static bool table_results(nfd_pe_scan *scan)
{
    size_t i;
    for (i = 0; i < scan->count; ++i) {
        const nfd_pe_match *match = scan->matches + i;
        const xx_nfd_basic_info *basic = match->entry ? match->entry : match->header;
        const char *name = match->name;
        xx_nfd_result_group group;
        if (xx_pd_is_stopped(scan->pd)) return false;
        if (match->overlay) {
            const xx_nfd_basic_info *overlay = match->overlay;
            if (pe_equal(overlay->record_type, "INSTALLERDATA")) {
                if (!pe_put(scan, XX_NFD_GROUP_INSTALLER, "INSTALLER", name, overlay->version, overlay->info)) return false;
            } else if (pe_equal(overlay->record_type, "SFXDATA")) {
                if (!pe_put(scan, XX_NFD_GROUP_SFX, "SFX", name, overlay->version, overlay->info)) return false;
            }
        }
        if (match->resource && !pe_equal(match->resource->record_type, "PROTECTOR") && !pe_equal(match->resource->record_type, "JOINER"))
            basic = match->resource;
        if (!basic && match->section && pe_equal(match->section->record_type, "INSTALLER")) basic = match->section;
        if (!basic && match->entry_section && match->section) basic = match->entry_section;
        if (!basic && match->imports && (match->resource || match->section || match->overlay || pe_equal(name, "ARMADILLO"))) basic = match->imports;
        if (!basic || pe_equal(name, "GENERIC") || pe_equal(name, "GENERICLINKER") || pe_equal(name, "MICROSOFTLINKER") || pe_equal(name, "TURBOLINKER") ||
            pe_equal(name, "TINYC") || pe_equal(name, "VISUALCCPP") || pe_equal(name, "GCC") || pe_equal(name, "RUST") || pe_equal(name, "WATCOMLINKER") ||
            pe_equal(name, "WATCOMCCPP"))
            continue;
        if (match->header && (pe_equal(name, "GOLINK") || pe_equal(name, "FASM"))) {
            const xx_pe_inspection *pe = &scan->image.pe;
            char version[16];
            xx_rt_snprintf(version, sizeof(version), "%u.%u", (unsigned)pe->nMajorLinkerVersion, (unsigned)pe->nMinorLinkerVersion);
            if (pe_equal(name, "GOLINK")) {
                if (!pe_put(scan, XX_NFD_GROUP_LINKER, "LINKER", name, version, "") || !pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", "GOASM", "", ""))
                    return false;
            } else if (!pe_put(scan, XX_NFD_GROUP_COMPILER, "COMPILER", name, version, ""))
                return false;
            continue;
        }
        if (pe_equal(basic->record_type, "PACKER") || pe_equal(basic->record_type, "PROTECTOR") || pe_equal(basic->record_type, "JOINER")) {
            if (scan->image.bIsNet || pe_equal(name, "AHPACKER")) continue;
            if (!match->imports && !match->entry_section && !pe_equal(name, "MPRESS") &&
                !(match->entry && (match->header || match->section || match->resource)))
                continue;
            if (pe_equal(name, "UPX") && !match->entry) continue;
            if (pe_equal(name, "NSPACK") && !match->header && !match->entry) continue;
            if (pe_equal(basic->record_type, "PACKER"))
                group = XX_NFD_GROUP_PACKER;
            else if (pe_equal(basic->record_type, "JOINER"))
                group = XX_NFD_GROUP_JOINER;
            else
                group = XX_NFD_GROUP_PROTECTOR;
        } else if (pe_equal(basic->record_type, "COMPILER"))
            group = XX_NFD_GROUP_COMPILER;
        else if (pe_equal(basic->record_type, "LINKER"))
            group = XX_NFD_GROUP_LINKER;
        else if (pe_equal(basic->record_type, "LIBRARY"))
            group = XX_NFD_GROUP_LIBRARY;
        else if (pe_equal(basic->record_type, "TOOL"))
            group = XX_NFD_GROUP_TOOL;
        else if (pe_equal(basic->record_type, "SFX"))
            group = XX_NFD_GROUP_SFX;
        else if (pe_equal(basic->record_type, "INSTALLER"))
            group = XX_NFD_GROUP_INSTALLER;
        else if (pe_equal(basic->record_type, "FORMAT"))
            group = XX_NFD_GROUP_FORMAT;
        else
            continue;
        if (!xx_nfd_put_basic(scan->state, group, basic, NULL, NULL, scan->pd)) return false;
    }
    return true;
}

static bool heuristic_protection(nfd_pe_scan *scan)
{
    const xx_pe_inspection *pe = &scan->image.pe;
    const nfd_pe_match *upx = xx_nfd_pe_match(scan, "UPX");
    bool last, empty, high = false, first_high = false;
    bool found_entry = false;
    char info[112];
    size_t i;
    if (!scan->state->options->heuristic_scan || !pe->nSectionCount) return true;
    for (i = 0; i < scan->state->record_count; ++i) {
        xx_nfd_result_group group = scan->state->records[i].group;
        if (group == XX_NFD_GROUP_PACKER || group == XX_NFD_GROUP_SFX || group == XX_NFD_GROUP_PROTECTOR || group == XX_NFD_GROUP_INSTALLER ||
            group == XX_NFD_GROUP_NET_OBFUSCATOR || group == XX_NFD_GROUP_NET_COMPRESSOR || group == XX_NFD_GROUP_DONGLE)
            return true;
    }
    if (!pe->pSections[0].nMappedSize && upx && upx->imports && !upx->imports->variant) {
        return xx_nfd_pending_put(scan->state, XX_NFD_GROUP_PACKER, "UNK_UPXLIKE", "Packer", xx_nfd_record_name("UNK_UPXLIKE"), "", "", true, false, false,
                                  scan->pd);
    }
    /* A matching entry point without the corresponding import pattern is
     * only eligible when the caller has enabled heuristic results. */
    for (i = 0; i < scan->count; ++i) {
        const xx_nfd_basic_info *entry = scan->matches[i].entry;
        xx_nfd_result_group group;
        if (!entry || pe_equal(entry->record_name, "GENERIC") || pe_equal(entry->record_name, "AHPACKER")) continue;
        if (pe_equal(entry->record_type, "PACKER"))
            group = XX_NFD_GROUP_PACKER;
        else if (pe_equal(entry->record_type, "PROTECTOR"))
            group = XX_NFD_GROUP_PROTECTOR;
        else
            continue;
        if (!xx_nfd_pending_put(scan->state, group, entry->record_name, xx_nfd_record_type_name(entry->record_type), xx_nfd_record_name(entry->record_name),
                                entry->version, entry->info, true, false, false, scan->pd))
            return false;
        found_entry = true;
    }
    if (found_entry) return true;
    if (section_named(pe, ".aspack") && section_named(pe, ".adata"))
        return xx_nfd_pending_put(scan->state, XX_NFD_GROUP_PACKER, "ASPACK", "Packer", xx_nfd_record_name("ASPACK"), "2.12-2.XX", "", true, false, false,
                                  scan->pd);
    last = pe->nSectionCount >= 2 && scan->entry == &pe->pSections[pe->nSectionCount - 1];
    empty = !pe->pSections[0].nMappedSize;
    /* Managed resources alone can account for high entropy. Require a
     * second, structural indicator before considering it on CLI images. */
    if (!scan->image.bIsNet || last || empty) {
        high = xx_entropy_calculate_device(scan->state->device, 0, scan->state->region->size) >= 6.5;
        if (!high && !empty && !xx_pd_is_stopped(scan->pd)) {
            first_high = xx_entropy_calculate_device(scan->state->device, pe->pSections[0].nMappedOffset, pe->pSections[0].nMappedSize) >= 6.5;
        }
    }
    if (!last && !empty && !high && !first_high) return true;
    xx_rt_snprintf(info, sizeof(info), "%s%s%s%s%s", last ? "Last section entry point" : "", last && empty ? ", " : "", empty ? "Empty first section" : "",
                   (last || empty) && (high || first_high) ? ", " : "",
                   high         ? "High entropy"
                   : first_high ? "High entropy first section"
                                : "");
    return xx_nfd_pending_put(scan->state, XX_NFD_GROUP_PROTECTOR, "GENERIC", "Protector", xx_nfd_record_name("GENERIC"), "", info, true, false, false,
                              scan->pd);
}

bool xx_nfd_pe_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    nfd_pe_scan scan = {0};
    bool ok;
    scan.state = state;
    scan.pd = pd;
    /* The managed reader includes the complete PE inspection. It rejects
     * a missing CLI directory before walking native imports and resources. */
    if (!xx_dotnet_inspect_analyze_from_device(&scan.image, state->device, 0, pd)) {
        if (xx_pd_is_stopped(pd) || (pd && pd->last_error)) return false;
        if (!xx_pe_inspect_analyze_from_device(&scan.image.pe, state->device, 0, pd)) return !xx_pd_is_stopped(pd) && (!pd || !pd->last_error);
    }
    state->file_type = scan.image.pe.bIs64 ? XX_FILE_TYPE_PE64 : XX_FILE_TYPE_PE32;
    ok = scan_signatures(&scan) && operating_system(&scan) && table_results(&scan) && microsoft(&scan) && watcom(&scan) &&
         (scan.image.bIsNet ? xx_nfd_dotnet_scan(&scan) : native_tools(&scan)) && installers_and_resources(&scan) && heuristic_protection(&scan);
    xx_rt_free(scan.matches);
    xx_dotnet_inspect_free(&scan.image);
    return ok && !xx_pd_is_stopped(pd);
}
