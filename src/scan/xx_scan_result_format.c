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

static void append_record(xx_buf_t *pBuf, const xx_scan_record *pRecord, const xx_scan_options *pOptions)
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

/* The heading of a scan pass, as XScanEngine::createTypeString builds it. */
static void append_group_title(xx_buf_t *buf, const xx_scan_result *result, const xx_scan_record *record, const xx_scan_options *options)
{
    const char *space = options->format_result ? " " : "";
    char sOffset[32];
    char sSize[32];

    if (!record || record->scan_part == XX_SCAN_PART_INPUT) {
        xx_buf_append_str(buf, record_file_type(result, record));
        return;
    }
    if (record->scan_part == XX_SCAN_PART_ARCHIVE) {
        const char *method = record->archive_method ? record->archive_method : record->archive_compressed ? "Deflate" : "Store";
        if (record->archive_member || record->archive_method || record->archive_compressed)
            xx_buf_appendf(buf, "Stream%s[%s]: %s", space, method, record_file_type(result, record));
        else
            xx_buf_appendf(buf, "Stream: %s", record_file_type(result, record));
        if (record->archive_member && record->archive_member[0]) xx_buf_appendf(buf, "%s(\"%s\")", space, record->archive_member);
        scan_value_to_hex_ex((uint64_t)record->archive_offset, sOffset, sizeof(sOffset));
        scan_value_to_hex_ex((uint64_t)record->archive_size, sSize, sizeof(sSize));
    } else {
        xx_buf_appendf(buf, "%s: %s", record->scan_part == XX_SCAN_PART_OVERLAY ? "Overlay" : "Resource", record_file_type(result, record));
        scan_value_to_hex_ex((uint64_t)record->offset, sOffset, sizeof(sOffset));
        scan_value_to_hex_ex((uint64_t)record->size, sSize, sizeof(sSize));
    }
    xx_buf_appendf(buf, options->format_result ? " [Offset = 0x%s, Size = 0x%s]" : "[Offset=0x%s,Size=0x%s]", sOffset, sSize);
}

static void append_group_header(xx_buf_t *buf, const xx_scan_result *result, const xx_scan_record *record, const xx_scan_options *options)
{
    append_group_title(buf, result, record, options);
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
        append_group_header(&buf, pResult, NULL, pOptions);
        xx_buf_append_char(&buf, '\n');
    }

    for (i = 0; i < pResult->nCount; i++) {
        int depth;
        if (!first_record_in_group(pResult, i)) continue;
        depth = record_depth(pResult, &pResult->pRecords[i]);
        append_indent(&buf, depth);
        append_group_header(&buf, pResult, &pResult->pRecords[i], pOptions);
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
            append_group_header(&header, result, &result->pRecords[i], options);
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

/* The tree ScanItemModel builds for its structured formats: every scan pass is
 * a node holding its detections and the passes over its parts (overlay,
 * resources, archive members), all in the order of the records. */
typedef struct {
    xx_scan_result *result;
    xx_scan_options *options;
    int *heads;   /* first record of the pass a record belongs to */
    int *parents; /* for a first record, that of the enclosing pass, or -1 */
    char separator;
} result_tree;

#define RESULT_TREE_DEPTH_MAX 64

static bool result_tree_init(result_tree *tree, xx_scan_result *result, xx_scan_options *options)
{
    size_t count = result->nCount > 0 ? (size_t)result->nCount : 1;
    int i, j;

    xx_rt_memset(tree, 0, sizeof(*tree));
    tree->result = result;
    tree->options = options;
    tree->heads = (int *)xx_rt_malloc(count * sizeof(int));
    tree->parents = (int *)xx_rt_malloc(count * sizeof(int));
    if (!tree->heads || !tree->parents) {
        xx_rt_free(tree->heads);
        xx_rt_free(tree->parents);
        return false;
    }
    for (i = 0; i < result->nCount; ++i) {
        const xx_scan_record *record = &result->pRecords[i];
        int depth = 0;

        tree->heads[i] = i;
        tree->parents[i] = -1;
        /* The records of a pass are normally adjacent, so look back. */
        for (j = i - 1; j >= 0; --j) {
            if (same_record_group(&result->pRecords[j], record)) {
                tree->heads[i] = tree->heads[j];
                break;
            }
        }
        if (tree->heads[i] != i || !record->parent_id) continue;
        /* Passes over the same bytes share a scan_id; the parts belong to the
         * main interpretation, which is scanned last. A parent_id naming no
         * earlier record stays at the top level. */
        for (j = i - 1; j >= 0; --j) {
            if (result->pRecords[j].scan_id == record->parent_id) {
                tree->parents[i] = tree->heads[j];
                break;
            }
        }
        for (j = tree->parents[i]; j >= 0; j = tree->parents[j]) ++depth;
        if (depth > RESULT_TREE_DEPTH_MAX) tree->parents[i] = -1;
    }
    return true;
}

static void result_tree_free(result_tree *tree)
{
    xx_rt_free(tree->heads);
    xx_rt_free(tree->parents);
}

/* Records a child of node "head" (-1: the root) may be, from index "i" on;
 * -1 when there are no more. A child is a visible detection or another pass. */
static int result_tree_next(const result_tree *tree, int head, int i)
{
    for (; i < tree->result->nCount; ++i) {
        if (head >= 0 && tree->heads[i] == head) {
            if (!(tree->result->pRecords[i].is_unknown && tree->options->hide_unknown)) return i;
        } else if (tree->heads[i] == i && tree->parents[i] == head) {
            return i;
        }
    }
    return -1;
}

static char *group_title(const result_tree *tree, const xx_scan_record *record)
{
    xx_buf_t title;

    xx_buf_init(&title);
    append_group_title(&title, tree->result, record, tree->options);
    return xx_buf_detach(&title, NULL);
}

static char *record_string(const result_tree *tree, const xx_scan_record *record)
{
    xx_buf_t line;

    xx_buf_init(&line);
    append_record(&line, record, tree->options);
    return xx_buf_detach(&line, NULL);
}

static const char *record_part_name(const xx_scan_record *record)
{
    if (!record) return "Header";
    /* XScanEngine labels archive members FILEPART_STREAM ("Stream"). */
    return record->scan_part == XX_SCAN_PART_ARCHIVE    ? "Stream"
           : record->scan_part == XX_SCAN_PART_RESOURCE ? "Resource"
           : record->scan_part == XX_SCAN_PART_OVERLAY  ? "Overlay"
                                                        : "Header";
}

/* Where the part lies in its parent, the offset its heading shows. */
static int64_t record_part_offset(const xx_scan_record *record)
{
    if (!record || record->file_type == XX_FILE_TYPE_UNKNOWN) return 0;
    return record->scan_part == XX_SCAN_PART_ARCHIVE ? record->archive_offset : record->offset;
}

static int64_t record_part_size(const result_tree *tree, const xx_scan_record *record)
{
    if (!record || record->file_type == XX_FILE_TYPE_UNKNOWN) return tree->result->nFileSize;
    return record->size;
}

static void json_member(xx_buf_t *pBuf, int nIndent, const char *pKey, const char *pValue)
{
    append_indent(pBuf, nIndent);
    xx_buf_appendf(pBuf, "\"%s\": ", pKey);
    json_string(pBuf, pValue);
}

/* A detection, or a pass with nothing to show, which ScanItemModel leaves as a
 * bare leaf holding only its heading. */
static void json_leaf(xx_buf_t *pBuf, int nIndent, const xx_scan_record *pRecord, const char *pString, bool bNotAligned)
{
    append_indent(pBuf, nIndent);
    xx_buf_append_str(pBuf, "{\n");
    json_member(pBuf, nIndent + 1, "info", pRecord ? pRecord->info : "");
    xx_buf_append_str(pBuf, ",\n");
    json_member(pBuf, nIndent + 1, "name", pRecord ? pRecord->name : "");
    xx_buf_append_str(pBuf, ",\n");
    json_member(pBuf, nIndent + 1, "string", pString);
    xx_buf_append_str(pBuf, ",\n");
    if (bNotAligned) {
        append_indent(pBuf, nIndent + 1);
        xx_buf_append_str(pBuf, "\"zip_not_aligned\": true,\n");
    }
    /* The raw signature type, including case and heuristic markers; only the
     * rendered string translates it. */
    json_member(pBuf, nIndent + 1, "type", pRecord ? pRecord->type : "");
    xx_buf_append_str(pBuf, ",\n");
    json_member(pBuf, nIndent + 1, "version", pRecord ? pRecord->version : "");
    xx_buf_append_char(pBuf, '\n');
    append_indent(pBuf, nIndent);
    xx_buf_append_char(pBuf, '}');
}

static void json_group(xx_buf_t *pBuf, const result_tree *pTree, int nHead, int nIndent)
{
    const xx_scan_record *pHeader = nHead >= 0 ? &pTree->result->pRecords[nHead] : NULL;
    bool bNotAligned = record_zip_not_aligned(pTree->result, pHeader);
    int nItem = nHead >= 0 ? result_tree_next(pTree, nHead, nHead) : -1;
    bool bFirst = true;

    if (nItem < 0) {
        char *pTitle = group_title(pTree, pHeader);
        json_leaf(pBuf, nIndent, NULL, pTitle, bNotAligned);
        xx_rt_free(pTitle);
        return;
    }

    append_indent(pBuf, nIndent);
    xx_buf_append_str(pBuf, "{\n");
    json_member(pBuf, nIndent + 1, "filetype", record_file_type(pTree->result, pHeader));
    xx_buf_append_str(pBuf, ",\n");
    json_member(pBuf, nIndent + 1, "info", "");
    xx_buf_append_str(pBuf, ",\n");
    append_indent(pBuf, nIndent + 1);
    xx_buf_appendf(pBuf, "\"offset\": \"%lld\",\n", (long long)record_part_offset(pHeader));
    json_member(pBuf, nIndent + 1, "parentfilepart", record_part_name(pHeader));
    xx_buf_append_str(pBuf, ",\n");
    /* Not in DiE, which names the member only in its headings. */
    if (pHeader->scan_part == XX_SCAN_PART_ARCHIVE && pHeader->archive_member) {
        json_member(pBuf, nIndent + 1, "archive_member", pHeader->archive_member);
        xx_buf_append_str(pBuf, ",\n");
        append_indent(pBuf, nIndent + 1);
        xx_buf_appendf(pBuf, "\"archive_size\": \"%lld\",\n", (long long)pHeader->archive_size);
        append_indent(pBuf, nIndent + 1);
        xx_buf_appendf(pBuf, "\"archive_compressed\": %s,\n", pHeader->archive_compressed ? "true" : "false");
    }
    if (bNotAligned) {
        append_indent(pBuf, nIndent + 1);
        xx_buf_append_str(pBuf, "\"zip_not_aligned\": true,\n");
    }
    append_indent(pBuf, nIndent + 1);
    xx_buf_appendf(pBuf, "\"size\": \"%lld\",\n", (long long)record_part_size(pTree, pHeader));
    append_indent(pBuf, nIndent + 1);
    xx_buf_append_str(pBuf, "\"values\": [\n");
    for (; nItem >= 0; nItem = result_tree_next(pTree, nHead, nItem + 1)) {
        if (!bFirst) xx_buf_append_str(pBuf, ",\n");
        bFirst = false;
        if (pTree->heads[nItem] == nHead) {
            char *pString = record_string(pTree, &pTree->result->pRecords[nItem]);
            json_leaf(pBuf, nIndent + 2, &pTree->result->pRecords[nItem], pString, false);
            xx_rt_free(pString);
        } else {
            json_group(pBuf, pTree, nItem, nIndent + 2);
        }
    }
    xx_buf_append_char(pBuf, '\n');
    append_indent(pBuf, nIndent + 1);
    xx_buf_append_str(pBuf, "]\n");
    append_indent(pBuf, nIndent);
    xx_buf_append_char(pBuf, '}');
}

/* Reproduces DiE's QJsonDocument output. */
char *xx_scan_format_json(xx_scan_result *pResult, xx_scan_options *pOptions)
{
    result_tree tree;
    xx_buf_t buf;
    int nItem;
    bool bFirst = true;

    if (!result_tree_init(&tree, pResult, pOptions)) return NULL;
    xx_buf_init(&buf);
    xx_buf_append_str(&buf, "{\n    \"detects\": [\n");
    if (pResult->nCount <= 0) json_group(&buf, &tree, -1, 2);
    for (nItem = result_tree_next(&tree, -1, 0); nItem >= 0; nItem = result_tree_next(&tree, -1, nItem + 1)) {
        if (!bFirst) xx_buf_append_str(&buf, ",\n");
        bFirst = false;
        json_group(&buf, &tree, nItem, 2);
    }
    xx_buf_append_str(&buf, "\n    ]\n}\n");
    result_tree_free(&tree);
    return xx_buf_detach(&buf, NULL);
}

static void xml_named_attribute(xx_buf_t *pBuf, const char *pName, const char *pValue)
{
    xx_buf_appendf(pBuf, " %s=\"", pName);
    xml_attribute(pBuf, pValue);
    xx_buf_append_char(pBuf, '"');
}

static void xml_leaf(xx_buf_t *pBuf, int nIndent, const xx_scan_record *pRecord, const char *pString, bool bNotAligned)
{
    append_indent(pBuf, nIndent);
    xx_buf_append_str(pBuf, "<detect");
    xml_named_attribute(pBuf, "type", pRecord ? pRecord->type : "");
    xml_named_attribute(pBuf, "name", pRecord ? pRecord->name : "");
    xml_named_attribute(pBuf, "version", pRecord ? pRecord->version : "");
    xml_named_attribute(pBuf, "info", pRecord ? pRecord->info : "");
    if (bNotAligned) xx_buf_append_str(pBuf, " zip_not_aligned=\"true\"");
    xx_buf_append_char(pBuf, '>');
    xml_text(pBuf, pString);
    xx_buf_append_str(pBuf, "</detect>\n");
}

static void xml_group(xx_buf_t *pBuf, const result_tree *pTree, int nHead, int nIndent)
{
    const xx_scan_record *pHeader = nHead >= 0 ? &pTree->result->pRecords[nHead] : NULL;
    bool bNotAligned = record_zip_not_aligned(pTree->result, pHeader);
    int nItem = nHead >= 0 ? result_tree_next(pTree, nHead, nHead) : -1;
    char *pTitle = group_title(pTree, pHeader);

    if (nItem < 0) {
        xml_leaf(pBuf, nIndent, NULL, pTitle, bNotAligned);
        xx_rt_free(pTitle);
        return;
    }

    append_indent(pBuf, nIndent);
    xx_buf_append_str(pBuf, "<file-part");
    xml_named_attribute(pBuf, "type", pTitle);
    xml_named_attribute(pBuf, "parentfilepart", record_part_name(pHeader));
    xml_named_attribute(pBuf, "filetype", record_file_type(pTree->result, pHeader));
    xx_buf_appendf(pBuf, " info=\"\" offset=\"%lld\" size=\"%lld\"", (long long)record_part_offset(pHeader), (long long)record_part_size(pTree, pHeader));
    if (bNotAligned) xx_buf_append_str(pBuf, " zip_not_aligned=\"true\"");
    xx_buf_append_str(pBuf, ">\n");
    xx_rt_free(pTitle);
    for (; nItem >= 0; nItem = result_tree_next(pTree, nHead, nItem + 1)) {
        if (pTree->heads[nItem] == nHead) {
            char *pString = record_string(pTree, &pTree->result->pRecords[nItem]);
            xml_leaf(pBuf, nIndent + 1, &pTree->result->pRecords[nItem], pString, false);
            xx_rt_free(pString);
        } else {
            xml_group(pBuf, pTree, nItem, nIndent + 1);
        }
    }
    append_indent(pBuf, nIndent);
    xx_buf_append_str(pBuf, "</file-part>\n");
}

/* DiE uses the heading of a pass as its element name. It is data, not an XML
 * name: "Mach-O FAT" and "Overlay: ZIP [...]" contain characters that XML
 * names cannot contain, so it goes in the "type" attribute here. */
char *xx_scan_format_xml(xx_scan_result *pResult, xx_scan_options *pOptions)
{
    result_tree tree;
    xx_buf_t buf;
    int nItem;

    if (!result_tree_init(&tree, pResult, pOptions)) return NULL;
    xx_buf_init(&buf);
    xx_buf_append_str(&buf, "\n<Result>\n");
    if (pResult->nCount <= 0) xml_group(&buf, &tree, -1, 1);
    for (nItem = result_tree_next(&tree, -1, 0); nItem >= 0; nItem = result_tree_next(&tree, -1, nItem + 1)) xml_group(&buf, &tree, nItem, 1);
    xx_buf_append_str(&buf, "</Result>\n");
    result_tree_free(&tree);
    return xx_buf_detach(&buf, NULL);
}

/* Five fields, the last being the assembled result string. */
static void csv_row(xx_buf_t *pBuf, char nSeparator, const xx_scan_record *pRecord, const char *pString)
{
    xx_buf_append_str(pBuf, pRecord && pRecord->type ? pRecord->type : "");
    xx_buf_append_char(pBuf, nSeparator);
    xx_buf_append_str(pBuf, pRecord && pRecord->name ? pRecord->name : "");
    xx_buf_append_char(pBuf, nSeparator);
    xx_buf_append_str(pBuf, pRecord && pRecord->version ? pRecord->version : "");
    xx_buf_append_char(pBuf, nSeparator);
    xx_buf_append_str(pBuf, pRecord && pRecord->info ? pRecord->info : "");
    xx_buf_append_char(pBuf, nSeparator);
    xx_buf_append_str(pBuf, pString ? pString : "");
    xx_buf_append_char(pBuf, '\n');
}

static void csv_group(xx_buf_t *pBuf, const result_tree *pTree, int nHead)
{
    const xx_scan_record *pHeader = nHead >= 0 ? &pTree->result->pRecords[nHead] : NULL;
    int nItem = nHead >= 0 ? result_tree_next(pTree, nHead, nHead) : -1;

    if (record_zip_not_aligned(pTree->result, pHeader)) csv_row(pBuf, pTree->separator, NULL, zip_layout_warning);
    if (nItem < 0) {
        char *pTitle = group_title(pTree, pHeader);
        csv_row(pBuf, pTree->separator, NULL, pTitle);
        xx_rt_free(pTitle);
        return;
    }
    for (; nItem >= 0; nItem = result_tree_next(pTree, nHead, nItem + 1)) {
        if (pTree->heads[nItem] == nHead) {
            char *pString = record_string(pTree, &pTree->result->pRecords[nItem]);
            csv_row(pBuf, pTree->separator, &pTree->result->pRecords[nItem], pString);
            xx_rt_free(pString);
        } else {
            csv_group(pBuf, pTree, nItem);
        }
    }
}

char *xx_scan_format_csv(xx_scan_result *pResult, xx_scan_options *pOptions, char nSeparator)
{
    result_tree tree;
    xx_buf_t buf;
    int nItem;

    if (!result_tree_init(&tree, pResult, pOptions)) return NULL;
    tree.separator = nSeparator;
    xx_buf_init(&buf);
    if (pResult->nCount <= 0) csv_group(&buf, &tree, -1);
    for (nItem = result_tree_next(&tree, -1, 0); nItem >= 0; nItem = result_tree_next(&tree, -1, nItem + 1)) csv_group(&buf, &tree, nItem);
    result_tree_free(&tree);
    return xx_buf_detach(&buf, NULL);
}
