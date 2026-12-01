/* Copyright (c) 2026 hors<horsicq@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/* xx_scan_result_format.c - result priority, translation and output formatting. */

#include "xxfclib/scan/xx_scan.h"
#include "xxfclib/scan/xx_scan_console.h"
#include "xxfclib/terminal/xx_terminal.h"
#include "xxfclib/formats/xx_format.h"
#include "xxfclib/buf/xx_buf.h"
#include "xxfclib/rt/xx_rt.h"
#include <limits.h>

static char *xx_scan_strdup(const char *text)
{
    size_t size = xx_rt_strlen(text) + 1;
    char *copy = (char *)xx_rt_malloc(size);
    if (copy) xx_rt_memcpy(copy, text, size);
    return copy;
}

static int xx_scan_stricmp_ascii(const char *left, const char *right)
{
    unsigned char a;
    unsigned char b;
    do {
        a = (unsigned char)*left++;
        b = (unsigned char)*right++;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return a < b ? -1 : 1;
    } while (a);
    return 0;
}

static char *lowercase_without_marks(const char *pType)
{
    xx_buf_t buf;
    size_t i = 0;

    xx_buf_init(&buf);
    if (!pType) pType = "";

    for (i = 0; pType[i]; i++) {
        char nChar = pType[i];

        if ((nChar == '~') || (nChar == '!')) {
            continue;
        }

        if ((nChar >= 'A') && (nChar <= 'Z')) {
            nChar = (char)(nChar - 'A' + 'a');
        }

        xx_buf_append_char(&buf, nChar);
    }

    return xx_buf_detach(&buf, NULL);
}

int xx_scan_type_to_prio(const char *pType)
{
    char *pClean = lowercase_without_marks(pType);
    int nResult = 1000;

    if ((xx_rt_strcmp(pClean, "operation system") == 0) || (xx_rt_strcmp(pClean, "virtual machine") == 0)) nResult = 10;
    else if (xx_rt_strcmp(pClean, "format") == 0) nResult = 12;
    else if ((xx_rt_strcmp(pClean, "platform") == 0) || (xx_rt_strcmp(pClean, "dos extender") == 0)) nResult = 14;
    else if (xx_rt_strcmp(pClean, "linker") == 0) nResult = 20;
    else if (xx_rt_strcmp(pClean, "compiler") == 0) nResult = 30;
    else if (xx_rt_strcmp(pClean, "language") == 0) nResult = 40;
    else if (xx_rt_strcmp(pClean, "library") == 0) nResult = 50;
    else if ((xx_rt_strcmp(pClean, "tool") == 0) || (xx_rt_strcmp(pClean, "pe tool") == 0) || (xx_rt_strcmp(pClean, "sign tool") == 0) ||
             (xx_rt_strcmp(pClean, "apk tool") == 0))
        nResult = 60;
    else if ((xx_rt_strcmp(pClean, "protector") == 0) || (xx_rt_strcmp(pClean, "cryptor") == 0) || (xx_rt_strcmp(pClean, "crypter") == 0)) nResult = 70;
    else if ((xx_rt_strcmp(pClean, ".net obfuscator") == 0) || (xx_rt_strcmp(pClean, "apk obfuscator") == 0) || (xx_rt_strcmp(pClean, "jar obfuscator") == 0))
        nResult = 80;
    else if ((xx_rt_strcmp(pClean, "dongle protection") == 0) || (xx_rt_strcmp(pClean, "protection") == 0)) nResult = 90;
    else if ((xx_rt_strcmp(pClean, "packer") == 0) || (xx_rt_strcmp(pClean, ".net compressor") == 0)) nResult = 100;
    else if (xx_rt_strcmp(pClean, "joiner") == 0) nResult = 110;
    else if ((xx_rt_strcmp(pClean, "sfx") == 0) || (xx_rt_strcmp(pClean, "installer") == 0)) nResult = 120;
    else if ((xx_rt_strcmp(pClean, "virus") == 0) || (xx_rt_strcmp(pClean, "malware") == 0) || (xx_rt_strcmp(pClean, "trojan") == 0) ||
             (xx_rt_strcmp(pClean, "corrupted data") == 0) || (xx_rt_strcmp(pClean, "personal data") == 0) || (xx_rt_strcmp(pClean, "author") == 0))
        nResult = 70;
    else if (xx_rt_strcmp(pClean, "debug data") == 0) nResult = 200;

    xx_rt_free(pClean);

    return nResult;
}

static const struct {
    const char *pKey;
    const char *pTranslated;
} g_typeNames[] = {{"Unknown", "Unknown"},
                   {"APK obfuscator", "APK Obfuscator"},
                   {"APK Tool", "APK Tool"},
                   {"Archive", "Archive"},
                   {"Author", "Author"},
                   {"Certificate", "Certificate"},
                   {"Compiler", "Compiler"},
                   {"Compressor", "Compressor"},
                   {"Converter", "Converter"},
                   {"Corrupted data", "Corrupted data"},
                   {"Creator", "Creator"},
                   {"Crypter", "Crypter"},
                   {"Cryptor", "Cryptor"},
                   {"Data", "Data"},
                   {"Database", "Database"},
                   {"Debug data", "Debug data"},
                   {"Document", "Document"},
                   {"Dongle protection", "Dongle Protection"},
                   {"DOS extender", "DOS Extender"},
                   {"Format", "Format"},
                   {"Generic", "Generic"},
                   {"Image", "Image"},
                   {"Installer", "Installer"},
                   {"Installer data", "Installer data"},
                   {"JAR obfuscator", "JAR Obfuscator"},
                   {"Joiner", "Joiner"},
                   {"Language", "Language"},
                   {"Library", "Library"},
                   {"Licensing", "Licensing"},
                   {"Linker", "Linker"},
                   {"Loader", "Loader"},
                   {"Malware", "Malware"},
                   {".NET compressor", ".NET Compressor"},
                   {".NET obfuscator", ".NET Obfuscator"},
                   {"Obfuscator", "Obfuscator"},
                   {"Operation system", "Operation system"},
                   {"Overlay", "Overlay"},
                   {"Package", "Package"},
                   {"Packer", "Packer"},
                   {"Personal data", "Personal data"},
                   {"PE Tool", "PE Tool"},
                   {"Platform", "Platform"},
                   {"Player", "Player"},
                   {"Producer", "Producer"},
                   {"Protection", "Protection"},
                   {"Protector", "Protector"},
                   {"Protector data", "Protector data"},
                   {"ROM", "ROM"},
                   {"SFX", "SFX"},
                   {"SFX data", "SFX data"},
                   {"Sign tool", "Sign tool"},
                   {"Source code", "Source code"},
                   {"Stub", "Stub"},
                   {"Tool", "Tool"},
                   {"Trojan", "Trojan"},
                   {"Virtual machine", "Virtual machine"},
                   {"Virus", "Virus"},
                   {NULL, NULL}};

char *xx_scan_translate_type(const char *pType)
{
    const char *pInput = pType ? pType : "";
    char *pResult = NULL;
    int i = 0;

    /* Strip the heuristic markers exactly like XScanEngine::translateType. */
    if ((xx_rt_strlen(pInput) > 1) && (pInput[0] == '~')) {
        pInput++;
    }

    if ((xx_rt_strlen(pInput) > 1) && (pInput[0] == '!')) {
        pInput++;
    }

    for (i = 0; g_typeNames[i].pKey; i++) {
        if (xx_scan_stricmp_ascii(g_typeNames[i].pKey, pInput) == 0) {
            pResult = xx_scan_strdup(g_typeNames[i].pTranslated);
            break;
        }
    }

    if (pResult == NULL) {
        pResult = xx_scan_strdup(pInput);
    }

    if (pResult[0] && (pResult[0] >= 'a') && (pResult[0] <= 'z')) {
        pResult[0] = (char)(pResult[0] - 'a' + 'A');
    }

    return pResult;
}

static void append_record(xx_buf_t *pBuf, xx_scan_record *pRecord, xx_scan_options *pOptions)
{
    if (pRecord->is_heuristic) {
        xx_buf_append_str(pBuf, "(Heur)");

        if (pOptions->format_result) {
            xx_buf_append_char(pBuf, ' ');
        }
    } else if (pRecord->is_aggressive_heuristic) {
        xx_buf_append_str(pBuf, "(A-Heur)");

        if (pOptions->format_result) {
            xx_buf_append_char(pBuf, ' ');
        }
    }

    if (pOptions->show_type) {
        char *pType = xx_scan_translate_type(pRecord->type);

        xx_buf_append_str(pBuf, pType);
        xx_buf_append_str(pBuf, ": ");
        xx_rt_free(pType);
    }

    xx_buf_append_str(pBuf, pRecord->name ? pRecord->name : "");

    if (pOptions->show_version && pRecord->version && pRecord->version[0]) {
        if (pOptions->format_result) {
            xx_buf_append_char(pBuf, ' ');
        }

        xx_buf_append_char(pBuf, '(');
        xx_buf_append_str(pBuf, pRecord->version);
        xx_buf_append_char(pBuf, ')');
    }

    if (pOptions->show_info && pRecord->info && pRecord->info[0]) {
        if (pOptions->format_result) {
            xx_buf_append_char(pBuf, ' ');
        }

        xx_buf_append_char(pBuf, '[');
        xx_buf_append_str(pBuf, pRecord->info);
        xx_buf_append_char(pBuf, ']');
    }
}

/* Each pass owns its file-type header, even when several interpretations of
 * the same bytes are merged. Unset metadata remains compatible with callers
 * constructing the older, single-part model by hand. */
static const char *record_file_type(const xx_scan_result *result, const xx_scan_record *record)
{
    if (!record || record->file_type == XX_FILE_TYPE_UNKNOWN) return xx_scan_file_type_name(result->file_type);
    switch (record->file_type) {
        case XX_FILE_TYPE_BINARY: return "Binary";
        case XX_FILE_TYPE_MACHO32: return "Mach-O32";
        case XX_FILE_TYPE_MACHO64: return "Mach-O64";
        case XX_FILE_TYPE_MACHOFAT: return "Mach-O FAT";
        case XX_FILE_TYPE_ISO9660: return "ISO 9660";
        case XX_FILE_TYPE_FAT: return "FAT";
        case XX_FILE_TYPE_ATARI_ST_MSA: return "MSA";
        case XX_FILE_TYPE_AMIGAHUNK: return "Amiga Hunk";
        case XX_FILE_TYPE_ATARIST: return "GEMDOS";
        case XX_FILE_TYPE_JAVA_CLASS: return "Java Class";
        case XX_FILE_TYPE_PYC: return "Python Bytecode";
        case XX_FILE_TYPE_DOS16M: return "DOS/16M";
        case XX_FILE_TYPE_DOS4G: return "DOS/4G";
        case XX_FILE_TYPE_DOTNET: return ".NET";
        case XX_FILE_TYPE_JPEG: return "JPEG";
        case XX_FILE_TYPE_PNG: return "PNG";
        default: return xx_format_file_type_to_string(record->file_type);
    }
}

static const char zip_layout_warning[] = "ZIP not aligned (overlapping member data)";

static bool record_zip_not_aligned(const xx_scan_result *result, const xx_scan_record *record)
{
    return record ? record->zip_not_aligned : result->zip_not_aligned;
}

static int same_record_group(const xx_scan_record *left, const xx_scan_record *right)
{
    return left->file_type == right->file_type && left->offset == right->offset && left->size == right->size && left->scan_id == right->scan_id &&
           left->parent_id == right->parent_id && left->scan_part == right->scan_part &&
           (left->scan_part != XX_SCAN_PART_ARCHIVE ||
            (left->archive_offset == right->archive_offset && left->archive_size == right->archive_size && left->archive_compressed == right->archive_compressed &&
             xx_rt_strcmp(left->archive_member ? left->archive_member : "", right->archive_member ? right->archive_member : "") == 0));
}

static void scan_value_to_hex_ex(uint64_t val, char *buf, size_t buf_size)
{
    int width = 2;
    if (val >= 0xFFFFFFFFull) width = 16;
    else if (val >= 0xFFFFull) width = 8;
    else if (val >= 0xFFull) width = 4;
    xx_rt_snprintf(buf, buf_size, "%0*llx", width, (unsigned long long)val);
}

static void append_group_header(xx_buf_t *buf, const xx_scan_result *result, const xx_scan_record *record)
{
    if (record && record->scan_part == XX_SCAN_PART_ARCHIVE) {
        char sOffset[32];
        char sSize[32];
        const char *method = record->archive_method ? record->archive_method : record->archive_compressed ? "Deflate" : "Store";
        scan_value_to_hex_ex((uint64_t)record->archive_offset, sOffset, sizeof(sOffset));
        scan_value_to_hex_ex((uint64_t)record->archive_size, sSize, sizeof(sSize));
        if (record->archive_member && record->archive_member[0]) {
            xx_buf_appendf(buf, "Stream [%s]: %s (\"%s\") [Offset = 0x%s, Size = 0x%s]", method, record_file_type(result, record), record->archive_member, sOffset,
                           sSize);
        } else {
            xx_buf_appendf(buf, "Stream [%s]: %s [Offset = 0x%s, Size = 0x%s]", method, record_file_type(result, record), sOffset, sSize);
        }
    } else if (record && (record->scan_part == XX_SCAN_PART_OVERLAY || record->scan_part == XX_SCAN_PART_RESOURCE)) {
        char sOffset[32];
        char sSize[32];
        scan_value_to_hex_ex((uint64_t)record->offset, sOffset, sizeof(sOffset));
        scan_value_to_hex_ex((uint64_t)record->size, sSize, sizeof(sSize));
        xx_buf_appendf(buf, "%s: %s [Offset = 0x%s, Size = 0x%s]", record->scan_part == XX_SCAN_PART_OVERLAY ? "Overlay" : "Resource", record_file_type(result, record),
                       sOffset, sSize);
    } else {
        xx_buf_append_str(buf, record_file_type(result, record));
    }
    if (record_zip_not_aligned(result, record)) xx_buf_appendf(buf, " [%s]", zip_layout_warning);
}

static int first_record_in_group(const xx_scan_result *result, int index)
{
    int i;
    for (i = 0; i < index; ++i) {
        if (same_record_group(&result->pRecords[i], &result->pRecords[index])) return 0;
    }
    return 1;
}

/* Only ancestors present in this result add a level. A parent_id naming no
 * record here (a caller-supplied ID on a direct engine scan) stays at the top
 * level, as in the GUI result tree. */
static int record_depth(const xx_scan_result *result, const xx_scan_record *record)
{
    int depth = 0;
    uint64_t current_parent = record ? record->parent_id : 0;
    while (current_parent != 0) {
        int found = 0;
        int k;
        for (k = 0; k < result->nCount; ++k) {
            if (result->pRecords[k].scan_id == current_parent) {
                current_parent = result->pRecords[k].parent_id;
                found = 1;
                break;
            }
        }
        if (!found || ++depth > 20) break;
    }
    return depth;
}

static void append_indent(xx_buf_t *buf, int count)
{
    int k;
    for (k = 0; k < count; ++k) {
        xx_buf_append_str(buf, "    ");
    }
}

char *xx_scan_format_text(xx_scan_result *pResult, xx_scan_options *pOptions)
{
    xx_buf_t buf;
    int i = 0;
    int j;

    xx_buf_init(&buf);
    if (!pResult->nCount) {
        append_group_header(&buf, pResult, NULL);
        xx_buf_append_char(&buf, '\n');
    }

    for (i = 0; i < pResult->nCount; i++) {
        int depth;
        if (!first_record_in_group(pResult, i)) continue;
        depth = record_depth(pResult, &pResult->pRecords[i]);
        append_indent(&buf, depth);
        append_group_header(&buf, pResult, &pResult->pRecords[i]);
        xx_buf_append_char(&buf, '\n');
        for (j = i; j < pResult->nCount; ++j) {
            if (!same_record_group(&pResult->pRecords[i], &pResult->pRecords[j])) continue;
            if (pResult->pRecords[j].is_unknown && pOptions->hide_unknown) continue;
            append_indent(&buf, depth + 1);
            append_record(&buf, &pResult->pRecords[j], pOptions);
            xx_buf_append_char(&buf, '\n');
        }
    }

    return xx_buf_detach(&buf, NULL);
}

xxfc_status_t xx_scan_print_text(xx_scan_result *result, xx_scan_options *options, const xx_terminal_state *terminal, const xx_scan_color_options *colors)
{
    xx_scan_color_options defaults;
    xxfc_status_t status;
    int i, j;
    if (!result || !options || !terminal) return XXFC_ERR_NULL_PARAM;
    if (result->nCount < 0 || (result->nCount && !result->pRecords)) return XXFC_ERR_INVALID_ARG;
    if (!colors) {
        xx_scan_color_options_init(&defaults, 0);
        colors = &defaults;
    }
    status = XXFC_OK;
    if (!result->nCount) {
        status = xx_terminal_print(terminal, xx_scan_file_type_name(result->file_type));
        if (status == XXFC_OK && result->zip_not_aligned) {
            status = xx_terminal_print(terminal, " [ZIP not aligned (overlapping member data)]");
        }
        if (status == XXFC_OK) status = xx_terminal_print(terminal, "\n");
    }
    for (i = 0; status == XXFC_OK && i < result->nCount; ++i) {
        int depth;
        if (!first_record_in_group(result, i)) continue;
        depth = record_depth(result, &result->pRecords[i]);
        {
            xx_buf_t header;
            char *text;
            xx_buf_init(&header);
            append_indent(&header, depth);
            append_group_header(&header, result, &result->pRecords[i]);
            text = xx_buf_detach(&header, NULL);
            if (!text) return XXFC_ERR_OUT_OF_MEMORY;
            status = xx_terminal_print(terminal, text);
            xx_rt_free(text);
        }
        if (status == XXFC_OK) status = xx_terminal_print(terminal, "\n");
        for (j = i; status == XXFC_OK && j < result->nCount; ++j) {
            xx_scan_record *record = &result->pRecords[j];
            xx_scan_color_record color;
            xx_buf_t buf;
            char *text;
            size_t size;
            int k;
            if (!same_record_group(&result->pRecords[i], record)) continue;
            if (record->is_unknown && options->hide_unknown) continue;
            xx_buf_init(&buf);
            append_record(&buf, record, options);
            text = xx_buf_detach(&buf, &size);
            if (!text) return XXFC_ERR_OUT_OF_MEMORY;
            color = xx_scan_type_to_color_record(record->type, colors);
            for (k = 0; k < depth + 1 && status == XXFC_OK; ++k) {
                status = xx_terminal_print(terminal, "    ");
            }
            if (status == XXFC_OK) status = xx_terminal_write_color(terminal, text, size, color.foreground, color.background);
            xx_rt_free(text);
            if (status == XXFC_OK) status = xx_terminal_print(terminal, "\n");
        }
    }
    return status;
}

/* How many records the structured formats will actually emit. */
static int visible_count(xx_scan_result *pResult, xx_scan_options *pOptions)
{
    int nResult = 0;
    int i = 0;

    for (i = 0; i < pResult->nCount; i++) {
        if (pResult->pRecords[i].is_unknown && pOptions->hide_unknown) {
            continue;
        }

        nResult++;
    }

    return nResult;
}

static xxfc_status_t structured_buffer_sink(void *pContext, const char *pData, size_t nSize)
{
    xx_buf_append((xx_buf_t *)pContext, pData, nSize);
    return XXFC_OK;
}

static void json_string(xx_buf_t *pBuf, const char *pString)
{
    xx_terminal_writer writer;

    xx_terminal_writer_init(&writer, structured_buffer_sink, pBuf);
    (void)xx_terminal_writer_json_string(&writer, pString);
}

static void xml_attribute(xx_buf_t *pBuf, const char *pString)
{
    xx_terminal_writer writer;

    xx_terminal_writer_init(&writer, structured_buffer_sink, pBuf);
    (void)xx_terminal_writer_xml_attribute(&writer, pString);
}

static void xml_text(xx_buf_t *pBuf, const char *pString)
{
    xx_terminal_writer writer;

    xx_terminal_writer_init(&writer, structured_buffer_sink, pBuf);
    (void)xx_terminal_writer_xml_text(&writer, pString);
}

/* Lowercase display label used by the XML and delimited formatters. */
static char *format_type_lower(const char *pType)
{
    char *pResult = xx_scan_translate_type(pType);
    size_t i = 0;

    for (i = 0; pResult[i]; i++) {
        if ((pResult[i] >= 'A') && (pResult[i] <= 'Z')) {
            pResult[i] = (char)(pResult[i] - 'A' + 'a');
        }
    }

    return pResult;
}

/* Reproduces DiE's QJsonDocument output, including one header for every
 * independent pass. Groups keep their first encounter order, and detections
 * keep their order within the group even when callers interleave records. */
char *xx_scan_format_json(xx_scan_result *pResult, xx_scan_options *pOptions)
{
    xx_buf_t buf;
    int i, j;
    int nGroups = 0;

    xx_buf_init(&buf);
    xx_buf_append_str(&buf, "{\n    \"detects\": [\n");

    for (i = 0; i < pResult->nCount || (i == 0 && !pResult->nCount); ++i) {
        xx_scan_record *header = pResult->nCount ? &pResult->pRecords[i] : NULL;
        int nVisible = 0;
        int nWritten = 0;
        if (header && !first_record_in_group(pResult, i)) continue;
        for (j = i; j < pResult->nCount; ++j) {
            if (same_record_group(header, &pResult->pRecords[j]) && !(pResult->pRecords[j].is_unknown && pOptions->hide_unknown)) ++nVisible;
        }
        if (nGroups++) xx_buf_append_str(&buf, ",\n");

        /* ScanItemModel leaves a hidden-only group's header as a bare leaf. */
        if (!nVisible && (!header || header->scan_part != XX_SCAN_PART_ARCHIVE)) {
            xx_buf_append_str(&buf, "        {\n            \"info\": \"\",\n            \"name\": \"\",\n            \"string\": ");
            json_string(&buf, record_file_type(pResult, header));
            if (record_zip_not_aligned(pResult, header)) xx_buf_append_str(&buf, ",\n            \"zip_not_aligned\": true");
            xx_buf_append_str(&buf, ",\n            \"type\": \"\",\n            \"version\": \"\"\n        }");
            continue;
        }

        xx_buf_append_str(&buf, "        {\n            \"filetype\": ");
        json_string(&buf, record_file_type(pResult, header));
        xx_buf_append_str(&buf, ",\n            \"info\": \"\",\n");
        xx_buf_appendf(&buf, "            \"offset\": \"%lld\",\n            \"parentfilepart\": \"%s\",\n",
                       (long long)(header->file_type == XX_FILE_TYPE_UNKNOWN ? 0 : header->offset),
                       /* XScanEngine labels archive members FILEPART_STREAM ("Stream"), in 4.0.0 too. */
                       header->scan_part == XX_SCAN_PART_ARCHIVE    ? "Stream"
                       : header->scan_part == XX_SCAN_PART_RESOURCE ? "Resource"
                       : header->scan_part == XX_SCAN_PART_OVERLAY  ? "Overlay"
                                                                    : "Header");
        if (header->scan_part == XX_SCAN_PART_ARCHIVE) {
            xx_buf_append_str(&buf, "            \"archive_member\": ");
            json_string(&buf, header->archive_member);
            xx_buf_appendf(&buf,
                           ",\n            \"archive_offset\": \"%lld\",\n            \"archive_size\": \"%lld\",\n"
                           "            \"archive_compressed\": %s,\n            \"offsetbasis\": \"%s\",\n",
                           (long long)header->archive_offset, (long long)header->archive_size, header->archive_compressed ? "true" : "false",
                           header->archive_compressed ? "member" : "input");
        }
        if (header->zip_not_aligned) xx_buf_append_str(&buf, "            \"zip_not_aligned\": true,\n");
        xx_buf_appendf(&buf, "            \"size\": \"%lld\",\n            \"values\": [\n",
                       (long long)(header->file_type == XX_FILE_TYPE_UNKNOWN ? pResult->nFileSize : header->size));
        for (j = i; j < pResult->nCount; ++j) {
            xx_scan_record *pRecord = &pResult->pRecords[j];
            xx_buf_t line;
            if (!same_record_group(header, pRecord)) continue;
            if (pRecord->is_unknown && pOptions->hide_unknown) continue;
            if (nWritten++) xx_buf_append_str(&buf, ",\n");
            xx_buf_init(&line);
            append_record(&line, pRecord, pOptions);
            xx_buf_append_str(&buf, "                {\n                    \"info\": ");
            json_string(&buf, pRecord->info);
            xx_buf_append_str(&buf, ",\n                    \"name\": ");
            json_string(&buf, pRecord->name);
            xx_buf_append_str(&buf, ",\n                    \"string\": ");
            json_string(&buf, line.data ? line.data : "");
            xx_buf_append_str(&buf, ",\n                    \"type\": ");
            /* ScanItemModel writes the raw signature type, including case
             * and heuristic markers; only the rendered string translates. */
            json_string(&buf, pRecord->type);
            xx_buf_append_str(&buf, ",\n                    \"version\": ");
            json_string(&buf, pRecord->version);
            xx_buf_append_str(&buf, "\n                }");
            xx_buf_free(&line);
        }
        xx_buf_append_str(&buf, "\n            ]\n        }");
    }
    xx_buf_append_str(&buf, "\n    ]\n}\n");
    return xx_buf_detach(&buf, NULL);
}

/* A file type is data, not an XML element name: values such as "Mach-O FAT"
 * and "DOS/16M" contain characters that XML names cannot contain. */
char *xx_scan_format_xml(xx_scan_result *pResult, xx_scan_options *pOptions)
{
    xx_buf_t buf;
    int i = 0;
    const char *pFileType = xx_scan_file_type_name(pResult->file_type);

    xx_buf_init(&buf);

    xx_buf_append_str(&buf, "\n<Result>\n    <file-part type=\"");
    xml_attribute(&buf, pFileType);
    xx_buf_append_str(&buf, "\" parentfilepart=\"Header\" filetype=\"");
    xml_attribute(&buf, pFileType);
    xx_buf_appendf(&buf, "\" info=\"\" offset=\"0\" size=\"%lld\"", (long long)pResult->nFileSize);
    if (pResult->zip_not_aligned) xx_buf_append_str(&buf, " zip_not_aligned=\"true\"");
    xx_buf_append_str(&buf, ">\n");

    if (visible_count(pResult, pOptions) == 0) {
        xx_buf_append_str(&buf, "        <detect type=\"\" name=\"\" version=\"\" info=\"\">");
        xml_text(&buf, pFileType);
        xx_buf_append_str(&buf, "</detect>\n");
    }

    for (i = 0; i < pResult->nCount; i++) {
        xx_scan_record *pRecord = &pResult->pRecords[i];
        xx_buf_t line;
        char *pType = NULL;

        /* XML has no archive group nodes. Keep child flags visible even if
         * their signature records are hidden. */
        if (pRecord->zip_not_aligned && pRecord->parent_id && first_record_in_group(pResult, i)) {
            xx_buf_append_str(&buf, "        <detect type=\"\" name=\"\" version=\"\" info=\"\" zip_not_aligned=\"true\"");
            if (pRecord->archive_member) {
                xx_buf_append_str(&buf, " archive_member=\"");
                xml_attribute(&buf, pRecord->archive_member);
                xx_buf_append_char(&buf, '"');
            }
            xx_buf_append_str(&buf, ">");
            xml_text(&buf, zip_layout_warning);
            xx_buf_append_str(&buf, "</detect>\n");
        }
        if (pRecord->is_unknown && pOptions->hide_unknown) {
            continue;
        }

        pType = format_type_lower(pRecord->type);
        xx_buf_init(&line);
        append_record(&line, pRecord, pOptions);

        xx_buf_append_str(&buf, "        <detect type=\"");
        xml_attribute(&buf, pType);
        xx_buf_append_str(&buf, "\" name=\"");
        xml_attribute(&buf, pRecord->name);
        xx_buf_append_str(&buf, "\" version=\"");
        xml_attribute(&buf, pRecord->version);
        xx_buf_append_str(&buf, "\" info=\"");
        xml_attribute(&buf, pRecord->info);
        xx_buf_append_str(&buf, "\">");
        xml_text(&buf, line.data ? line.data : "");
        xx_buf_append_str(&buf, "</detect>\n");

        xx_buf_free(&line);
        xx_rt_free(pType);
    }

    xx_buf_append_str(&buf, "    </file-part>\n</Result>\n");

    return xx_buf_detach(&buf, NULL);
}

/* A report-only row uses the same five fields as a signature row. */
static void append_csv_report_row(xx_buf_t *buf, char separator, const char *text)
{
    int i;
    for (i = 0; i < 4; ++i) xx_buf_append_char(buf, separator);
    xx_buf_append_str(buf, text);
    xx_buf_append_char(buf, '\n');
}

char *xx_scan_format_csv(xx_scan_result *pResult, xx_scan_options *pOptions, char nSeparator)
{
    xx_buf_t buf;
    int i = 0;

    xx_buf_init(&buf);
    if (pResult->zip_not_aligned) append_csv_report_row(&buf, nSeparator, zip_layout_warning);

    if (visible_count(pResult, pOptions) == 0) {
        append_csv_report_row(&buf, nSeparator, xx_scan_file_type_name(pResult->file_type));
    }

    for (i = 0; i < pResult->nCount; i++) {
        xx_scan_record *pRecord = &pResult->pRecords[i];
        char *pType = NULL;

        if (pRecord->zip_not_aligned && pRecord->parent_id && first_record_in_group(pResult, i)) {
            append_csv_report_row(&buf, nSeparator, zip_layout_warning);
        }
        if (pRecord->is_unknown && pOptions->hide_unknown) {
            continue;
        }

        {
            xx_buf_t line;

            pType = format_type_lower(pRecord->type);
            xx_buf_init(&line);
            append_record(&line, pRecord, pOptions);

            /* Five fields, the last being the assembled result string. */
            xx_buf_append_str(&buf, pType);
            xx_buf_append_char(&buf, nSeparator);
            xx_buf_append_str(&buf, pRecord->name ? pRecord->name : "");
            xx_buf_append_char(&buf, nSeparator);
            xx_buf_append_str(&buf, pRecord->version ? pRecord->version : "");
            xx_buf_append_char(&buf, nSeparator);
            xx_buf_append_str(&buf, pRecord->info ? pRecord->info : "");
            xx_buf_append_char(&buf, nSeparator);
            xx_buf_append_str(&buf, line.data ? line.data : "");
            xx_buf_append_char(&buf, '\n');

            xx_buf_free(&line);
            xx_rt_free(pType);
        }
    }

    return xx_buf_detach(&buf, NULL);
}
