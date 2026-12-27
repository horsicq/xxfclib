/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Derived from SpecAbstract/modules/nfd_dotnet.cpp and nfd_pe_cryptors.cpp.
 */
#include "xx_nfd_engine_pe.h"
#include "xxfclib/data/xx_data.h"

/* There are separate PE and CLI marker tables. Resolve their evidence once
 * and keep the PE version if both passes identify the same tool. */
typedef struct managed_marker {
    const xx_nfd_string_row *rule;
    struct managed_marker *next;
    bool candidate;
    bool confirmed;
} managed_marker;

typedef struct managed_evidence {
    managed_marker *markers;
    managed_marker *by_initial[256];
    size_t count;
    bool codeveil_string;
    bool skater;
} managed_evidence;

static bool column_text(const xx_dotnet_metadata_column *col, const char *text) { return col->valid && !col->truncated && pe_equal(col->text, text); }

/* MethodList partitions MethodDef by declaring type. Search for the last
 * type with a starting RID no greater than the method's one-based RID. */
static bool method_owner(xx_dotnet_inspection *image, uint32_t rid, const char *method, xx_dotnet_metadata_row *owner)
{
    uint32_t low = 1, high = image->cli.pRows[XX_DOTNET_MDT_TypeDef] + 1;
    if (!rid || !xx_dotnet_inspect_decode_row(image, XX_DOTNET_MDT_MethodDef, rid, owner) || !column_text(&owner->columns[3], method)) return false;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;
        if (!xx_dotnet_inspect_decode_row(image, XX_DOTNET_MDT_TypeDef, mid, owner) || !owner->columns[5].valid) return false;
        if (owner->columns[5].raw <= rid)
            low = mid + 1;
        else
            high = mid;
    }
    return low > 1 && xx_dotnet_inspect_decode_row(image, XX_DOTNET_MDT_TypeDef, low - 1, owner) && owner->columns[5].valid && owner->columns[5].raw;
}

static bool attribute_owner(xx_dotnet_inspection *image, uint32_t token, xx_dotnet_metadata_row *owner)
{
    const uint32_t rid = token & UINT32_C(0x00ffffff);
    unsigned table;
    if (!rid) return false;
    if ((token >> 24) == XX_DOTNET_MDT_MethodDef) return method_owner(image, rid, ".ctor", owner);
    if ((token >> 24) != XX_DOTNET_MDT_MemberRef || !xx_dotnet_inspect_decode_row(image, XX_DOTNET_MDT_MemberRef, rid, owner) ||
        !column_text(&owner->columns[1], ".ctor") || !owner->columns[0].valid)
        return false;
    token = owner->columns[0].token;
    table = token >> 24;
    return (table == XX_DOTNET_MDT_TypeRef || table == XX_DOTNET_MDT_TypeDef) &&
           xx_dotnet_inspect_decode_row(image, table, token & UINT32_C(0x00ffffff), owner);
}

static void confirm_marker(managed_evidence *evidence, const char *name)
{
    managed_marker *marker;
    if (pe_equal(name, "RustemSoft.Skater")) evidence->skater = true;
    for (marker = evidence->by_initial[(unsigned char)name[0]]; marker; marker = marker->next) {
        if (pe_equal(marker->rule->basic.record_type, "NETOBFUSCATOR") && !pe_equal(marker->rule->basic.record_name, "CODEVEIL") &&
            pe_equal(marker->rule->string, name))
            marker->confirmed = true;
    }
}

static void confirm_entry(xx_dotnet_inspection *image, managed_evidence *evidence)
{
    xx_dotnet_metadata_row owner;
    uint32_t token = image->cli.nEntryPointToken;
    size_t i;
    if ((image->cli.nFlags & 0x10U) || (token >> 24) != XX_DOTNET_MDT_MethodDef || !method_owner(image, token & UINT32_C(0x00ffffff), "Main", &owner)) return;
    for (i = 0; i < evidence->count; ++i) {
        managed_marker *marker = &evidence->markers[i];
        const char *name = marker->rule->basic.record_name;
        if (pe_equal(name, "DOTNETZ")) {
            marker->confirmed = column_text(&owner.columns[1], "NetzStarter") && column_text(&owner.columns[2], "netz");
        } else if (pe_equal(name, "SIXXPACK") || pe_equal(name, "NSPACK")) {
            marker->confirmed = column_text(&owner.columns[1], marker->rule->string);
        }
    }
}

static bool confirm_metadata(nfd_pe_scan *scan, managed_evidence *evidence)
{
    xx_dotnet_inspection *image = &scan->image;
    xx_dotnet_metadata_row row;
    uint32_t rid;
    confirm_entry(image, evidence);
    for (rid = 1; rid <= image->cli.pRows[XX_DOTNET_MDT_CustomAttribute]; ++rid) {
        uint32_t parent;
        char qualified[2 * XX_DOTNET_METADATA_TEXT_CAPACITY];
        if (xx_pd_is_stopped(scan->pd)) return false;
        if (!xx_dotnet_inspect_decode_row(image, XX_DOTNET_MDT_CustomAttribute, rid, &row) || !row.columns[0].valid || !row.columns[1].valid) continue;
        /* Only module or assembly attributes apply to this image as a whole.
         * A TypeDef for an attribute class alone is insufficient. */
        parent = row.columns[0].token;
        if (parent != 1 && parent != ((XX_DOTNET_MDT_Assembly << 24) | 1)) continue;
        if (!attribute_owner(image, row.columns[1].token, &row)) continue;
        if (!row.columns[1].valid || row.columns[1].truncated || !row.columns[1].text[0]) continue;
        confirm_marker(evidence, row.columns[1].text);
        if (!row.columns[2].valid || row.columns[2].truncated || !row.columns[2].text[0]) continue;
        /* A namespace is not an applied attribute. For example, an unrelated
         * class in SmartAssembly.Attributes is not PoweredByAttribute. */
        xx_rt_snprintf(qualified, sizeof(qualified), "%s.%s", row.columns[2].text, row.columns[1].text);
        confirm_marker(evidence, qualified);
    }
    for (rid = 1; rid <= image->cli.pRows[XX_DOTNET_MDT_ModuleRef]; ++rid) {
        const char *name;
        size_t length;
        if (xx_pd_is_stopped(scan->pd)) return false;
        if (!xx_dotnet_inspect_decode_row(image, XX_DOTNET_MDT_ModuleRef, rid, &row) || !row.columns[0].valid || row.columns[0].truncated) continue;
        name = row.columns[0].text;
        length = xx_rt_strlen(name);
        if (length >= 4 && name[length - 4] == '.' && xx_rt_ascii_tolower(name[length - 3]) == 'd' && xx_rt_ascii_tolower(name[length - 2]) == 'l' &&
            xx_rt_ascii_tolower(name[length - 1]) == 'l')
            confirm_marker(evidence, name);
    }
    return true;
}

/* Retain table order for reporting while looking up both passes' markers
 * in a single walk over #Strings. */
static void index_markers(managed_evidence *evidence, const xx_nfd_table *table)
{
    const xx_nfd_string_row *strings = (const xx_nfd_string_row *)table->rows;
    size_t i;
    for (i = 0; i < table->row_count; ++i) {
        unsigned char initial = (unsigned char)strings[i].string[0];
        managed_marker *marker = &evidence->markers[evidence->count++];
        marker->rule = &strings[i];
        marker->next = evidence->by_initial[initial];
        evidence->by_initial[initial] = marker;
    }
}

static bool codeveil_match(const xx_nfd_table *table, const char *text, size_t size)
{
    const xx_nfd_string_row *users = (const xx_nfd_string_row *)table->rows;
    size_t i;
    for (i = 0; i < table->row_count; ++i) {
        if (xx_nfd_string_match(&users[i], text, size) && pe_equal(users[i].basic.record_name, "CODEVEIL")) return true;
    }
    return false;
}

static bool managed_strings(nfd_pe_scan *scan, managed_evidence *evidence, const xx_nfd_table *unicode, const xx_nfd_table *cli_unicode)
{
    bool need_codeveil = false;
    int j;
    for (j = 0; j < scan->image.nNetAnsiCount; ++j) {
        const char *text = scan->image.ppNetAnsiStrings[j];
        managed_marker *marker = evidence->by_initial[(unsigned char)text[0]];
        size_t size;
        if (xx_pd_is_stopped(scan->pd)) return false;
        if (!marker) continue;
        size = xx_rt_strlen(text);
        for (; marker; marker = marker->next) {
            if (marker->candidate || !xx_nfd_string_match(marker->rule, text, size)) continue;
            marker->candidate = true;
            if (pe_equal(marker->rule->basic.record_name, "CODEVEIL")) need_codeveil = true;
        }
    }
    if (!need_codeveil) return true;
    for (j = 0; j < scan->image.nNetUnicodeCount && !evidence->codeveil_string; ++j) {
        const char *text = scan->image.ppNetUnicodeStrings[j];
        size_t size = xx_rt_strlen(text);
        if (xx_pd_is_stopped(scan->pd)) return false;
        evidence->codeveil_string = codeveil_match(unicode, text, size) || codeveil_match(cli_unicode, text, size);
    }
    return true;
}

/* NFD_DOTNET::confirmMetadata resolves obfuscators by tool name. Each
 * corroborated CLI rule replaces the previous version and info. */
static const xx_nfd_basic_info *confirmed_rule(const managed_evidence *evidence, const managed_marker *marker)
{
    const xx_nfd_basic_info *basic = &marker->rule->basic;
    size_t i;
    if (!marker->candidate) return NULL;
    if (!pe_equal(basic->record_type, "NETOBFUSCATOR") || pe_equal(basic->record_name, "CODEVEIL")) return marker->confirmed ? basic : NULL;
    for (i = evidence->count; i > 0; --i) {
        const managed_marker *other = &evidence->markers[i - 1];
        const xx_nfd_basic_info *rule = &other->rule->basic;
        if (other->confirmed && pe_equal(rule->file_type, "CLI_ASSEMBLY") && pe_equal(rule->record_type, basic->record_type) &&
            pe_equal(rule->record_name, basic->record_name))
            return rule;
    }
    return NULL;
}

static bool report_managed(nfd_pe_scan *scan, const xx_nfd_basic_info *basic)
{
    const char *name = basic->record_name;
    const char *version = basic->version;
    const char *info = basic->info;
    char text[128];
    xx_nfd_result_group group = XX_NFD_GROUP_NET_OBFUSCATOR;
    if (pe_equal(basic->record_type, "NETCOMPRESSOR"))
        group = XX_NFD_GROUP_NET_COMPRESSOR;
    else if (pe_equal(basic->record_type, "PACKER"))
        group = XX_NFD_GROUP_PACKER;
    else if (pe_equal(basic->record_type, "COMPILER"))
        group = XX_NFD_GROUP_COMPILER;
    else if (pe_equal(basic->record_type, "LIBRARY"))
        group = XX_NFD_GROUP_LIBRARY;
    else if (pe_equal(basic->record_type, "TOOL"))
        group = XX_NFD_GROUP_TOOL;
    if (pe_equal(name, "CONFUSER") && scan->state->options->deep_scan) {
        if (xx_nfd_pe_after_marker(scan, scan->code, "Confuser v", text, sizeof(text)))
            version = text;
        else if (xx_nfd_pe_after_marker(scan, scan->code, "ConfuserEx v", text, sizeof(text))) {
            name = "CONFUSEREX";
            version = text;
        }
    } else if (pe_equal(name, "SMARTASSEMBLY") && xx_nfd_pe_after_marker(scan, scan->code, "Powered by SmartAssembly ", text, sizeof(text))) {
        version = text;
    } else if (pe_equal(name, "FISHNET")) {
        version = "1.X";
    }
    return pe_put(scan, group, basic->record_type, name, version, info);
}

static bool managed_reported(const nfd_pe_scan *scan, const char *name)
{
    size_t i;
    for (i = 0; i < scan->state->record_count; ++i) {
        const xx_nfd_pending_record *record = &scan->state->records[i];
        const char *token = record->name_token;
        if (record->group == XX_NFD_GROUP_PROTECTOR) continue; /* Native and managed CodeVeil are different record types. */
        if (pe_equal(token, name) || (pe_equal(name, "CONFUSER") && pe_equal(token, "CONFUSEREX"))) return true;
    }
    return false;
}

static bool managed_results(nfd_pe_scan *scan, managed_evidence *evidence)
{
    size_t i;
    bool needs_confirmation = false;
    const xx_nfd_basic_info *compiler = NULL;
    for (i = 0; i < evidence->count; ++i) {
        managed_marker *marker = &evidence->markers[i];
        const xx_nfd_basic_info *basic = &marker->rule->basic;
        if (!marker->candidate) continue;
        /* Borland.Vcl.Types supplies the Delphi tool, without a VCL record. */
        if (pe_equal(basic->record_name, "VCL")) continue;
        if (pe_equal(basic->record_name, "CODEVEIL"))
            marker->confirmed = evidence->codeveil_string;
        else if (pe_equal(basic->record_name, "VBNET") || pe_equal(basic->record_name, "JSCRIPT")) {
            /* The Microsoft handler gives JScript precedence over VB.NET. */
            if (pe_equal(basic->file_type, "PE") && (!compiler || pe_equal(basic->record_name, "JSCRIPT"))) compiler = basic;
        } else if (pe_equal(basic->record_type, "COMPILER") || pe_equal(basic->record_type, "LIBRARY") || pe_equal(basic->record_type, "TOOL"))
            marker->confirmed = true;
        else
            needs_confirmation = true;
    }
    if (compiler && !report_managed(scan, compiler)) return false;
    if ((needs_confirmation || xx_nfd_pe_match(scan, "SKATER")) && !confirm_metadata(scan, evidence)) return false;
    for (i = 0; i < evidence->count; ++i) {
        const managed_marker *marker = &evidence->markers[i];
        const xx_nfd_basic_info *basic;
        if (!pe_equal(marker->rule->basic.file_type, "PE")) continue;
        basic = confirmed_rule(evidence, marker);
        if (!basic || managed_reported(scan, basic->record_name)) continue;
        /* These markers are only emitted by the CLI handler. A separate
         * binary match in the PE pass can still supply the tool version. */
        if (pe_equal(basic->record_name, "SOFTWAREZATOR") || pe_equal(basic->record_name, "MACROBJECT") ||
            pe_equal(basic->record_name, "CRYPTOOBFUSCATORFORNET"))
            continue;
        if (!report_managed(scan, basic)) return false;
    }
    for (i = 0; i < scan->count; ++i) {
        const nfd_pe_match *match = &scan->matches[i];
        const xx_nfd_basic_info *code = match->code;
        if (managed_reported(scan, match->name)) continue;
        if (match->overlay && pe_equal(match->name, "FISHNET")) {
            if (!pe_put(scan, XX_NFD_GROUP_NET_OBFUSCATOR, "NETOBFUSCATOR", "FISHNET", "1.X", "")) return false;
        } else if (code && (pe_equal(code->record_type, "NETOBFUSCATOR") || pe_equal(code->record_type, "NETCOMPRESSOR"))) {
            /* Re-reading a heap string as a code signature cannot
             * corroborate it. Independent binary signatures are sufficient. */
            if (pe_equal(match->name, "DOTNETZ") || pe_equal(match->name, "DEEPSEA") || pe_equal(match->name, "DOTNETSPIDER") ||
                (pe_equal(match->name, "SKATER") && !evidence->skater))
                continue;
            if (!report_managed(scan, code)) return false;
        }
    }
    for (i = 0; i < evidence->count; ++i) {
        const managed_marker *marker = &evidence->markers[i];
        const xx_nfd_basic_info *basic;
        size_t count = scan->state->record_count;
        if (!pe_equal(marker->rule->basic.file_type, "CLI_ASSEMBLY")) continue;
        basic = confirmed_rule(evidence, marker);
        if (!basic) continue;
        if (!pe_equal(basic->record_type, "NETOBFUSCATOR") && !pe_equal(basic->record_type, "NETCOMPRESSOR") && !pe_equal(basic->record_name, "NSPACK"))
            continue;
        if (managed_reported(scan, basic->record_name)) continue;
        if (!report_managed(scan, basic)) return false;
        if (scan->state->record_count > count) scan->state->records[count].file_type = XX_FILE_TYPE_DOTNET;
    }
    return !xx_pd_is_stopped(scan->pd);
}

bool xx_nfd_dotnet_scan(nfd_pe_scan *scan)
{
    const xx_nfd_table *ansi = xx_nfd_find_table("_PE_dot_ansistrings_records", XX_NFD_TABLE_STRING);
    const xx_nfd_table *unicode = xx_nfd_find_table("_PE_dot_unicodestrings_records", XX_NFD_TABLE_STRING);
    const xx_nfd_table *cli_ansi = xx_nfd_find_table("_DOTNET_dot_ansistrings_records", XX_NFD_TABLE_STRING);
    const xx_nfd_table *cli_unicode = xx_nfd_find_table("_DOTNET_dot_unicodestrings_records", XX_NFD_TABLE_STRING);
    managed_evidence evidence = {0};
    bool ok;
    if (!ansi || !unicode || !cli_ansi || !cli_unicode) return false;
    if (!pe_put(scan, XX_NFD_GROUP_LIBRARY, "LIBRARY", "DOTNET", scan->image.pNetVersion, "")) return false;
    evidence.markers = (managed_marker *)xx_rt_calloc(ansi->row_count + cli_ansi->row_count, sizeof(*evidence.markers));
    if (!evidence.markers) {
        xx_pd_set_error(scan->pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NFD managed metadata matches");
        return false;
    }
    index_markers(&evidence, ansi);
    index_markers(&evidence, cli_ansi);
    ok = managed_strings(scan, &evidence, unicode, cli_unicode) && managed_results(scan, &evidence);
    xx_rt_free(evidence.markers);
    return ok;
}
