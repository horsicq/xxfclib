/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Document and class-file detectors, derived from the corresponding NFD modules.
 */

#include "xx_nfd_engine_internal.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/formats/document/pdf/xxpdf.h"
#include "xxfclib/formats/image/jpeg/xx_jpeg.h"
#include "xxfclib/formats/executable/java_class/xx_java_class.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/strings/xx_string.h"

static bool put_format(xx_nfd_binary_state *state, const char *token, const char *version, const char *info, xx_pd_struct *pd)
{
    return xx_nfd_pending_put(state, XX_NFD_GROUP_FORMAT, token, "Format", xx_nfd_record_name(token), version, info, false, false, false, pd);
}

static bool pdf_tools(xx_nfd_binary_state *state, xx_pdf *pdf, const char *key, xx_pd_struct *pd)
{
    xx_list_s list;
    size_t i;
    bool ok;
    if (!xx_list_init(&list, sizeof(char *), NULL)) return false;
    ok = xx_pdf_get_values_by_key(pdf, key, true, 20, &list, pd);
    for (i = 0; i < list.count; ++i) {
        char *value = *(char **)xx_list_at(&list, i);
        /* Creator supersedes Producer at the same ordinal in NFD's tool map. */
        if (ok && value && *value && i < 10) {
            char token[] = "UNKNOWN0";
            token[7] = (char)('0' + i);
            ok = xx_nfd_pending_put(state, XX_NFD_GROUP_TOOL, token, "Tool", "_Unknown", value, "", false, false, false, pd);
        }
        xx_str_free(value);
    }
    xx_list_cleanup(&list);
    return ok;
}

static bool scan_pdf(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    xx_pdf pdf;
    bool ok = true;
    char *info = NULL, *encryption = NULL, *details = NULL;
    xx_pdf_init(&pdf, state->device, 0);
    if (!xx_pdf_analyze(&pdf, pd)) {
        if (!xx_pd_is_stopped(pd)) ok = xx_nfd_binary_scan(state, pd);
        goto done;
    }
    info = xx_pdf_get_info(&pdf, pd);
    if (info && xx_pdf_is_encrypted(&pdf)) {
        /* The shared inspector adds its own metadata label after permissions. */
        static const char extra[] = "; Metadata: encrypted";
        char *at = xx_rt_strstr(info, extra);
        if (at) {
            char *tail = at + sizeof(extra) - 1;
            xx_rt_memmove(at, tail, xx_rt_strlen(tail) + 1);
        }
        {
            size_t length = xx_rt_strlen(info) + sizeof("Encrypted, ");
            details = (char *)xx_rt_malloc(length);
            if (!details) {
                xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate PDF details");
                ok = false;
                goto done;
            }
            xx_rt_snprintf(details, length, "Encrypted%s%s", *info ? ", " : "", info);
        }
    }
    ok = put_format(state, "PDF", xx_pdf_get_version(&pdf), details ? details : info, pd);
    if (!ok || xx_pd_is_stopped(pd)) goto done;
    if (xx_pdf_is_encrypted(&pdf)) {
        encryption = xx_pdf_get_encryption(&pdf, pd);
        if (encryption && *encryption)
            ok = xx_nfd_pending_put(state, XX_NFD_GROUP_PROTECTOR, "UNKNOWN", "Protector", "Unknown", encryption, "Encrypted", false, false, false, pd);
    } else {
        ok = pdf_tools(state, &pdf, "/Producer", pd) && pdf_tools(state, &pdf, "/Creator", pd);
    }
done:
    xx_rt_free(details);
    xx_str_free(info);
    xx_str_free(encryption);
    xx_pdf_destroy(&pdf);
    return ok;
}

static bool scan_jpeg(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    xx_jpeg jpeg;
    bool ok = true;
    xx_jpeg_init(&jpeg, state->device, 0);
    if (xx_jpeg_check_is_valid(&jpeg.format, pd) && xx_jpeg_analyze(&jpeg, pd)) {
        char info[48] = {0};
        if (jpeg.width && jpeg.height) xx_rt_snprintf(info, sizeof(info), "%ux%u", (unsigned)jpeg.width, (unsigned)jpeg.height);
        ok = put_format(state, "JPEG", xx_jpeg_get_version(&jpeg), info, pd);
    }
    xx_jpeg_destroy(&jpeg);
    return ok;
}

bool xx_nfd_cfbf_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    static const unsigned char magic[] = {0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};
    unsigned char head[8];
    const int64_t size = state->region->size;
    xx_io_device *device = state->device;
    bool ok;
    uint16_t first;
    if (size < 8 || !xx_io_read_at(device, 0, head, sizeof(head)) || xx_rt_memcmp(head, magic, 8)) return true;
    first = size >= 0x202 ? xx_io_get_u16(device, 0x200, false) : 0;
    if (!first && size >= 0x1002 && xx_io_get_u16(device, 0x1000, false) == 0xfffd)
        ok = xx_nfd_pending_put(state, XX_NFD_GROUP_FORMAT, "MICROSOFTINSTALLER", "Installer", xx_nfd_record_name("MICROSOFTINSTALLER"), "", "", false, false,
                                false, pd);
    else if (first == 0xa5ec)
        ok = put_format(state, "MICROSOFTOFFICEWORD", "97-2003", "", pd);
    else
        ok = put_format(state, "MICROSOFTCOMPOUND", "", "MSO 97-2003 or MSI", pd);
    if (ok && state->options->deep_scan) {
        int64_t offset = xx_io_find_ansi_string_in_range(device, 0, size, "AI_PACKAGING_TOOL", pd);
        if (offset >= 0) {
            char tail[65] = {0};
            const char *version = "";
            int64_t left = size - offset - 17;
            if (left > 0 && !xx_io_read_at(device, offset + 17, tail, left < 64 ? (size_t)left : 64)) return false;
            if (!xx_rt_strncmp(tail, "Advanced Installer ", 19)) {
                char *end = xx_rt_strchr(tail + 19, ' ');
                if (end) *end = 0;
                version = tail + 19;
            }
            ok = xx_nfd_pending_put(state, XX_NFD_GROUP_INSTALLER, "ADVANCEDINSTALLER", "Installer", xx_nfd_record_name("ADVANCEDINSTALLER"), version, "",
                                    false, false, false, pd);
        }
    }
    return ok;
}

bool xx_nfd_java_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    unsigned major, minor;
    char version[48];
    xx_java_class file;
    bool valid;
    /* A fat Mach-O header shares the Java magic. Validate the constant pool
     * and indexes before using the next four bytes as a Java version. */
    xx_java_class_init(&file, state->device, 0);
    valid = xx_java_class_check_is_valid(&file.format, pd);
    xx_java_class_destroy(&file);
    if (!valid) return !xx_pd_is_stopped(pd);
    minor = xx_io_get_u16(state->device, 4, true);
    major = xx_io_get_u16(state->device, 6, true);
    if (major < 45 || major > 74) return true;
    xx_rt_snprintf(version, sizeof(version), major < 49 ? "JDK 1.%u" : major == 49 ? "Java SE %u.0" : "Java SE %u", major - 44);
    if (minor) {
        size_t used = xx_rt_strlen(version);
        xx_rt_snprintf(version + used, sizeof(version) - used, ".%u", minor);
    }
    return put_format(state, "JAVACOMPILEDCLASS", version, "", pd);
}

bool xx_nfd_formats_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    switch (state->file_type) {
        case XX_FILE_TYPE_JPEG: return scan_jpeg(state, pd);
        case XX_FILE_TYPE_PDF: return scan_pdf(state, pd);
        case XX_FILE_TYPE_JAVA_CLASS: return xx_nfd_java_scan(state, pd);
        case XX_FILE_TYPE_DEX: return xx_nfd_dex_scan(state, pd);
        case XX_FILE_TYPE_CFBF:
        case XX_FILE_TYPE_MSI_PACKAGE: return xx_nfd_cfbf_scan(state, pd);
        default: return false;
    }
}
