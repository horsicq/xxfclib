/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Record maps, language inference and result ownership from nfd_binary_results.cpp.
 */

#include "xx_nfd_engine_internal.h"
#include "../scan/xx_scan_internal.h"
#include "xxfclib/rt/xx_rt.h"

#include <limits.h>

static char *nfd_strdup(const char *text)
{
    size_t size;
    char *copy;
    if (!text) text = "";
    size = xx_rt_strlen(text) + 1;
    copy = (char *)xx_rt_malloc(size);
    if (copy) xx_rt_memcpy(copy, text, size);
    return copy;
}

static void pending_free(xx_nfd_pending_record *record)
{
    if (!record) return;
    xx_rt_free(record->name_token);
    xx_rt_free(record->type);
    xx_rt_free(record->name);
    xx_rt_free(record->version);
    xx_rt_free(record->info);
    xx_rt_memset(record, 0, sizeof(*record));
}

bool xx_nfd_pending_put(xx_nfd_binary_state *state, xx_nfd_result_group group, const char *name_token, const char *type, const char *name, const char *version,
                        const char *info, bool heuristic, bool aggressive, bool unknown, xx_pd_struct *pd)
{
    xx_nfd_pending_record record;
    xx_nfd_pending_record *items;
    size_t i;
    if (!state || !name_token) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Invalid NFD record");
        return false;
    }
    for (i = 0; i < state->record_count; ++i) {
        if (state->records[i].group == group && xx_rt_strcmp(state->records[i].name_token, name_token) == 0) {
            break;
        }
    }
    xx_rt_memset(&record, 0, sizeof(record));
    record.group = group;
    record.name_order = xx_nfd_record_name_order(name_token);
    record.name_token = nfd_strdup(name_token);
    record.type = nfd_strdup(type ? type : "Unknown");
    record.name = nfd_strdup(name ? name : "Unknown");
    record.version = nfd_strdup(version);
    record.info = nfd_strdup(info);
    record.is_heuristic = heuristic;
    record.is_aggressive = aggressive;
    record.is_unknown = unknown;
    if (!record.name_token || !record.type || !record.name || !record.version || !record.info) {
        pending_free(&record);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NFD record");
        return false;
    }
    if (i < state->record_count) {
        pending_free(&state->records[i]);
        state->records[i] = record;
        return true;
    }
    if (state->record_count == state->record_capacity) {
        size_t capacity = state->record_capacity ? state->record_capacity * 2 : 16;
        if (capacity < state->record_capacity || capacity > SIZE_MAX / sizeof(*items)) goto no_memory;
        items = (xx_nfd_pending_record *)xx_rt_realloc(state->records, capacity * sizeof(*items));
        if (!items) goto no_memory;
        state->records = items;
        state->record_capacity = capacity;
    }
    state->records[state->record_count++] = record;
    return true;
no_memory:
    pending_free(&record);
    xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot grow NFD records");
    return false;
}

bool xx_nfd_put_basic(xx_nfd_binary_state *state, xx_nfd_result_group group, const xx_nfd_basic_info *basic, const char *version, const char *info,
                      xx_pd_struct *pd)
{
    return xx_nfd_pending_put(state, group, basic->record_name, xx_nfd_record_type_name(basic->record_type), xx_nfd_record_name(basic->record_name),
                              version ? version : basic->version, info ? info : basic->info, false, false, false, pd);
}

static const char *infer_language(const xx_nfd_pending_record *record)
{
    static const struct {
        const char *name;
        const char *language;
        bool check_objective_c;
    } rules[] = {
        {"ALIBABACLANG", "CCPP", true},
        {"ALIPAYCLANG", "CCPP", true},
        {"ALPINECLANG", "CCPP", true},
        {"ANDROIDCLANG", "CCPP", true},
        {"APPLEJDK", "JAVA", false},
        {"APPLELLVM", "CCPP", true},
        {"APPORTABLECLANG", "CCPP", true},
        {"ARMASSEMBLER", "ASSEMBLER", false},
        {"ARMC", "C", false},
        {"ARMCCPP", "CCPP", false},
        {"ARMNEONCCPP", "CCPP", false},
        {"ARMTHUMBCCPP", "CCPP", false},
        {"ARMTHUMBMACROASSEMBLER", "ASSEMBLER", false},
        {"ASSEMBLER", "ASSEMBLER", false},
        {"AUTOIT", "AUTOIT", false},
        {"BASIC", "BASIC", false},
        {"BASIC4ANDROID", "BASIC", false},
        {"BORLANDCCPP", "CCPP", false},
        {"BORLANDCPP", "CPP", false},
        {"BORLANDCPPBUILDER", "CPP", false},
        {"BORLANDDELPHI", "OBJECTPASCALDELPHI", false},
        {"BORLANDDELPHIDOTNET", "OBJECTPASCALDELPHI", false},
        {"BORLANDOBJECTPASCALDELPHI", "OBJECTPASCALDELPHI", false},
        {"BYTEDANCESECCOMPILER", "CCPP", true},
        {"C", "C", false},
        {"CCPP", "CCPP", false},
        {"CLANG", "CCPP", true},
        {"CODEGEARCPP", "CPP", false},
        {"CODEGEARCPPBUILDER", "CPP", false},
        {"CODEGEARDELPHI", "OBJECTPASCALDELPHI", false},
        {"CODEGEAROBJECTPASCALDELPHI", "OBJECTPASCALDELPHI", false},
        {"CPP", "CPP", false},
        {"CSHARP", "CSHARP", false},
        {"D", "D", false},
        {"DEBIANCLANG", "CCPP", true},
        {"DMD", "D", false},
        {"DMD32", "D", false},
        {"DOTNET", "CSHARP", false},
        {"DYNASM", "ASSEMBLER", false},
        {"EMBARCADEROCPP", "CPP", false},
        {"EMBARCADEROCPPBUILDER", "CPP", false},
        {"EMBARCADERODELPHI", "OBJECTPASCALDELPHI", false},
        {"EMBARCADERODELPHIDOTNET", "OBJECTPASCALDELPHI", false},
        {"EMBARCADEROOBJECTPASCALDELPHI", "OBJECTPASCALDELPHI", false},
        {"FASM", "X86ASSEMBLER", false},
        {"FORTRAN", "FORTRAN", false},
        {"FPC", "OBJECTPASCAL", false},
        {"GCC", "CCPP", true},
        {"GNUASSEMBLER", "ASSEMBLER", false},
        {"GO", "GO", false},
        {"GOASM", "X86ASSEMBLER", false},
        {"IBMJDK", "JAVA", false},
        {"IBMPCPASCAL", "OBJECTPASCAL", false},
        {"ILASM", "ASSEMBLER", false},
        {"JAVA", "JAVA", false},
        {"JDK", "JAVA", false},
        {"JSCRIPT", "ECMASCRIPT", false},
        {"JVM", "JAVA", false},
        {"KOTLIN", "KOTLIN", false},
        {"LAYHEYFORTRAN90", "FORTRAN", false},
        {"LAZARUS", "OBJECTPASCAL", false},
        {"LCCLNK", "C", false},
        {"LCCWIN", "C", false},
        {"LDC", "D", false},
        {"MASM", "X86ASSEMBLER", false},
        {"MASM32", "X86ASSEMBLER", false},
        {"MICROSOFTC", "C", false},
        {"MICROSOFTCPP", "CPP", false},
        {"MINGW", "CCPP", false},
        {"MSYS", "CCPP", false},
        {"MSYS2", "CCPP", false},
        {"NASM", "X86ASSEMBLER", false},
        {"NIM", "NIM", false},
        {"OBJECTIVEC", "OBJECTIVEC", false},
        {"OBJECTPASCAL", "OBJECTPASCAL", false},
        {"OPENJDK", "JAVA", false},
        {"OPENWATCOMCCPP", "CCPP", false},
        {"PERL", "PERL", false},
        {"PHP", "PHP", false},
        {"PLEXCLANG", "CCPP", true},
        {"POWERBASIC", "BASIC", false},
        {"PUREBASIC", "BASIC", false},
        {"PYINSTALLER", "PYTHON", false},
        {"PYTHON", "PYTHON", false},
        {"QML", "QML", false},
        {"ROSASM", "ASSEMBLER", false},
        {"RUBY", "RUBY", false},
        {"RUST", "RUST", false},
        {"SWIFT", "SWIFT", false},
        {"THUMBC", "C", false},
        {"TINYC", "C", false},
        {"TURBOBASIC", "BASIC", false},
        {"TURBOC", "C", false},
        {"TURBOCPP", "CPP", false},
        {"UBUNTUCLANG", "CCPP", true},
        {"VBNET", "BASIC", false},
        {"VIRTUALPASCAL", "OBJECTPASCAL", false},
        {"VISUALBASIC", "BASIC", false},
        {"VISUALCCPP", "CCPP", false},
        {"WATCOMC", "C", false},
        {"WATCOMCCPP", "CCPP", false},
        {"ZIG", "ZIG", false},
    };
    size_t i;
    for (i = 0; i < sizeof(rules) / sizeof(*rules); ++i) {
        if (xx_rt_strcmp(record->name_token, rules[i].name)) continue;
        if (rules[i].check_objective_c && xx_rt_strstr(record->info, "Objective-C")) return "OBJECTIVEC";
        return rules[i].language;
    }
    return NULL;
}

static bool has_record(const xx_nfd_binary_state *state, xx_nfd_result_group group, const char *token)
{
    size_t i;
    for (i = 0; i < state->record_count; ++i) {
        if (state->records[i].group == group && (!token || !xx_rt_strcmp(state->records[i].name_token, token))) return true;
    }
    return false;
}

static void remove_record(xx_nfd_binary_state *state, xx_nfd_result_group group, const char *token)
{
    size_t i;
    for (i = 0; i < state->record_count; ++i) {
        if (state->records[i].group == group && !xx_rt_strcmp(state->records[i].name_token, token)) {
            pending_free(&state->records[i]);
            --state->record_count;
            if (i < state->record_count) state->records[i] = state->records[state->record_count];
            return;
        }
    }
}

static bool add_language(xx_nfd_binary_state *state, const char *language, bool heuristic, bool aggressive, xx_pd_struct *pd)
{
    return xx_nfd_pending_put(state, XX_NFD_GROUP_LANGUAGE, language, "Language", xx_nfd_record_name(language), "", "", heuristic, aggressive, false, pd);
}

static bool resolve_records(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    size_t i, count;
    bool container = has_record(state, XX_NFD_GROUP_ARCHIVE, NULL) || has_record(state, XX_NFD_GROUP_DATABASE, "SQLITE") ||
                     has_record(state, XX_NFD_GROUP_FORMAT, "BinHex") || has_record(state, XX_NFD_GROUP_FORMAT, "UUE");
    if (container) remove_record(state, XX_NFD_GROUP_FORMAT, "PLAIN");
    if (container || has_record(state, XX_NFD_GROUP_FORMAT, "PDF")) {
        for (i = state->record_count; i > 0; --i) {
            xx_nfd_pending_record *record = &state->records[i - 1];
            if (record->group == XX_NFD_GROUP_TEXT) remove_record(state, record->group, record->name_token);
        }
    }
    count = state->record_count;
    for (i = 0; i < count; ++i) {
        const xx_nfd_pending_record *record = &state->records[i];
        const char *language;
        if (record->group != XX_NFD_GROUP_LINKER && record->group != XX_NFD_GROUP_COMPILER && record->group != XX_NFD_GROUP_LIBRARY &&
            record->group != XX_NFD_GROUP_TOOL && record->group != XX_NFD_GROUP_PACKER)
            continue;
        language = infer_language(record);
        if (language && !add_language(state, language, record->is_heuristic, record->is_aggressive, pd)) return false;
    }
    if (has_record(state, XX_NFD_GROUP_LANGUAGE, "C") && has_record(state, XX_NFD_GROUP_LANGUAGE, "CPP") && !add_language(state, "CCPP", false, false, pd))
        return false;
    if (has_record(state, XX_NFD_GROUP_LANGUAGE, "CCPP")) {
        remove_record(state, XX_NFD_GROUP_LANGUAGE, "C");
        remove_record(state, XX_NFD_GROUP_LANGUAGE, "CPP");
    }
    return true;
}

static int pending_compare(const xx_nfd_pending_record *left, const xx_nfd_pending_record *right)
{
    /* The serializer resolves parents from preceding records. */
    if ((left->file_type == XX_FILE_TYPE_DOTNET) != (right->file_type == XX_FILE_TYPE_DOTNET))
        return left->file_type == XX_FILE_TYPE_DOTNET ? 1 : -1;
    if (left->group != right->group) return left->group < right->group ? -1 : 1;
    if (left->name_order != right->name_order) return left->name_order < right->name_order ? -1 : 1;
    return 0;
}

static void pending_sort(xx_nfd_pending_record *records, size_t count)
{
    size_t i;
    for (i = 1; i < count; ++i) {
        xx_nfd_pending_record value = records[i];
        size_t j = i;
        while (j && pending_compare(&value, &records[j - 1]) < 0) {
            records[j] = records[j - 1];
            --j;
        }
        records[j] = value;
    }
}

static bool finish_result(xx_nfd_binary_state *state, xx_scan_result *result, xx_pd_struct *pd)
{
    size_t i;
    int parent_count;
    uint64_t managed_id = 0;
    if (!resolve_records(state, pd)) return false;
    result->file_type = state->file_type;
    if (!state->record_count && !xx_nfd_pending_put(state, XX_NFD_GROUP_FORMAT, "UNKNOWN", "Unknown", "Unknown", "", "", false, false, true, pd)) return false;
    pending_sort(state->records, state->record_count);
    if (state->record_count > (size_t)INT_MAX || state->record_count > SIZE_MAX / sizeof(*result->pRecords)) goto no_memory;
    result->pRecords = (xx_scan_record *)xx_rt_calloc(state->record_count, sizeof(*result->pRecords));
    if (!result->pRecords) goto no_memory;
    parent_count = result->nCapacity = result->nCount = (int)state->record_count;
    for (i = 0; i < state->record_count; ++i) {
        xx_scan_record *output = &result->pRecords[i];
        xx_nfd_pending_record *input = &state->records[i];
        output->engine_id = XX_SCAN_ENGINE_NFD;
        output->file_type = input->file_type ? input->file_type : state->file_type;
        output->offset = 0;
        output->size = state->region->size;
        output->type = input->type;
        input->type = NULL;
        output->name = input->name;
        input->name = NULL;
        output->version = input->version;
        input->version = NULL;
        output->info = input->info;
        input->info = NULL;
        output->priority = xx_scan_type_to_prio(output->type);
        output->is_heuristic = input->is_heuristic;
        output->is_aggressive_heuristic = input->is_aggressive;
        output->is_unknown = input->is_unknown;
        output->scan_id = state->region->scan_id;
        output->parent_id = state->region->parent_id;
        output->scan_part = state->region->part;
        if (input->file_type == XX_FILE_TYPE_DOTNET) {
            if (!managed_id) {
                managed_id = xx_scan_new_id();
                parent_count = (int)i;
            }
            output->scan_id = managed_id;
            output->parent_id = state->region->scan_id;
            /* A child of a stream has the same part type, with offsets
             * relative to the uncompressed PE and no second member. */
            if (output->scan_part == XX_SCAN_PART_ARCHIVE) output->archive_size = output->size;
        } else if (state->options && state->options->archive_member) {
            output->archive_member = nfd_strdup(state->options->archive_member);
            if (!output->archive_member) goto no_memory;
            output->archive_offset = state->options->archive_offset;
            output->archive_size = state->options->archive_size;
            output->archive_compressed = state->options->archive_compressed;
            output->archive_method = state->options->archive_method;
        }
        xx_rt_free(input->name_token);
        input->name_token = NULL;
    }
    if (result->sort) {
        xx_scan_sort_records(result->pRecords, parent_count);
        if (managed_id) xx_scan_sort_records(result->pRecords + parent_count, result->nCount - parent_count);
    }
    return true;
no_memory:
    xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NFD scan result records");
    return false;
}

static void state_cleanup(xx_nfd_binary_state *state)
{
    size_t i;
    if (!state) return;
    for (i = 0; i < state->record_count; ++i)
        pending_free(&state->records[i]);
    xx_rt_free(state->records);
    xx_rt_free(state->headers);
    xx_rt_free(state->header_text);
    state->records = NULL;
    state->headers = NULL;
    state->header_text = NULL;
}

static bool dispatch(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    switch (state->file_type) {
        case XX_FILE_TYPE_PE:
        case XX_FILE_TYPE_PE32:
        case XX_FILE_TYPE_PE64:
        case XX_FILE_TYPE_DOTNET: return xx_nfd_pe_scan(state, pd);
        case XX_FILE_TYPE_ELF:
        case XX_FILE_TYPE_ELF32:
        case XX_FILE_TYPE_ELF64: return xx_nfd_elf_scan(state, pd);
        case XX_FILE_TYPE_MACHO:
        case XX_FILE_TYPE_MACHO32:
        case XX_FILE_TYPE_MACHO64: return xx_nfd_mach_scan(state, pd);
        case XX_FILE_TYPE_MSDOS:
        case XX_FILE_TYPE_NE:
        case XX_FILE_TYPE_LE:
        case XX_FILE_TYPE_LX:
        case XX_FILE_TYPE_COM:
        case XX_FILE_TYPE_AMIGAHUNK: return xx_nfd_legacy_scan(state, pd);
        case XX_FILE_TYPE_ZIP:
        case XX_FILE_TYPE_ZIP64:
        case XX_FILE_TYPE_JAR:
        case XX_FILE_TYPE_APK:
        case XX_FILE_TYPE_APKS:
        case XX_FILE_TYPE_IPA: return xx_nfd_zip_scan(state, pd);
        case XX_FILE_TYPE_PDF:
        case XX_FILE_TYPE_JPEG:
        case XX_FILE_TYPE_CFBF:
        case XX_FILE_TYPE_MSI_PACKAGE:
        case XX_FILE_TYPE_JAVA_CLASS:
        case XX_FILE_TYPE_DEX: return xx_nfd_formats_scan(state, pd);
        default: return xx_nfd_binary_scan(state, pd);
    }
}

bool xx_nfd_scan(xx_nfd_binary_state *state, xx_scan_result *result, xx_pd_struct *pd)
{
    bool ok = dispatch(state, pd) && !xx_pd_is_stopped(pd) && finish_result(state, result, pd);
    state_cleanup(state);
    return ok;
}
