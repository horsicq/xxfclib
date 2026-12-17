/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Included by native_extra_formats.c after the shared writer helpers.
 * Emits PyInstaller CArchive data records and the 88-byte archive cookie.
 */
#ifndef XFU_NATIVE_PYINSTALLER_WRITER_H
#define XFU_NATIVE_PYINSTALLER_WRITER_H

#define XFU_PYI_NAME_MAX 4096U
#define XFU_PYI_ENTRY_FIXED 18U
#define XFU_PYI_TOC_MAX (16U * 1024U * 1024U)
#define XFU_PYI_ENTRIES_MAX 262144U

static bool xfu_pyi_reserved_name(const char *component, size_t length)
{
    size_t stem = 0;
    unsigned char last;
    if (xx_archive_reserved_component_legacy(component, length)) return true;
    while (stem < length && component[stem] != '.') ++stem;
    while (stem && component[stem - 1U] == ' ') --stem;
    if (stem != 5U || (unsigned char)component[3] != 0xc2U) return false;
    last = (unsigned char)component[4];
    return (last == 0xb9U || last == 0xb2U || last == 0xb3U) &&
           (!xx_str_nicmp(component, "COM", 3U) || !xx_str_nicmp(component, "LPT", 3U));
}

static bool xfu_pyi_safe_name(const char *name)
{
    const char *component = name;
    const char *at;
    if (!name || strlen(name) > XFU_PYI_NAME_MAX || strchr(name, '\\') ||
        !xx_archive_name_policy_ok(name, XX_NAME_LEGACY_COMPONENTS)) return false;
    for (at = name;; ++at) {
        if (*at == 0x7f) return false;
        if (!*at || *at == '/') {
            if (at[-1] == '.' || at[-1] == ' ' || xfu_pyi_reserved_name(component, (size_t)(at - component))) return false;
            if (!*at) return true;
            component = at + 1;
        }
    }
}

static size_t xfu_pyi_entry_size(size_t name_size)
{
    return (XFU_PYI_ENTRY_FIXED + name_size + 1U + 15U) & ~(size_t)15U;
}

static bool xfu_pyinstaller_carchive_pack(const xfu_request *request, const xfu_native_member *members, xx_io_device *output, xx_pd_struct *pd)
{
    unsigned char cookie[88] = {'M', 'E', 'I', 0x0c, 0x0b, 0x0a, 0x0b, 0x0e};
    uint64_t data_size = 0;
    size_t i, toc_size = 0, entries = 0;
    uint32_t offset = 0;

    for (i = 0; i < request->file_count; ++i) {
        const xfu_native_member *member = &members[i];
        if (extra_cancelled(request, pd)) return false;
        if (member->directory) continue;
        if (!xfu_pyi_safe_name(member->name)) {
            extra_log(request, "%s: PyInstaller CArchive cannot store this member name portably", member->path);
            return false;
        }
        if (member->size < 0 || (uint64_t)member->size > UINT32_MAX - data_size) {
            extra_log(request, "%s: PyInstaller CArchive exceeds its 32-bit size limit", member->path);
            return false;
        }
        data_size += (uint64_t)member->size;
        toc_size += xfu_pyi_entry_size(strlen(member->name));
        if (++entries > XFU_PYI_ENTRIES_MAX || toc_size > XFU_PYI_TOC_MAX || data_size + toc_size + sizeof(cookie) > UINT32_MAX) {
            extra_log(request, "%s: PyInstaller CArchive exceeds its size or entry count limit", member->path);
            return false;
        }
    }
    if (!entries) {
        extra_log(request, "PyInstaller CArchive requires at least one file");
        return false;
    }

    for (i = 0; i < request->file_count; ++i) {
        const xfu_native_member *member = &members[i];
        extra_source source = {0};
        if (extra_cancelled(request, pd)) return false;
        if (member->directory) continue;
        source.member = member;
        source.path = member->path;
        source.size = (uint64_t)member->size;
        if (!extra_copy(&source, output, request, pd)) return false;
    }

    for (i = 0; i < request->file_count; ++i) {
        const xfu_native_member *member = &members[i];
        unsigned char record[XFU_PYI_ENTRY_FIXED + XFU_PYI_NAME_MAX + 16U] = {0};
        size_t name_size, entry_size;
        uint32_t size;
        if (extra_cancelled(request, pd)) return false;
        if (member->directory) continue;
        name_size = strlen(member->name);
        entry_size = xfu_pyi_entry_size(name_size);
        size = (uint32_t)member->size;
        extra_put32be(record, (uint32_t)entry_size);
        extra_put32be(record + 4U, offset);
        extra_put32be(record + 8U, size);
        extra_put32be(record + 12U, size);
        record[17] = 'x'; /* Generic data, stored. */
        memcpy(record + XFU_PYI_ENTRY_FIXED, member->name, name_size);
        if (!extra_write(output, record, entry_size)) return false;
        offset += size;
    }

    extra_put32be(cookie + 8U, (uint32_t)(data_size + toc_size + sizeof(cookie)));
    extra_put32be(cookie + 12U, (uint32_t)data_size);
    extra_put32be(cookie + 16U, (uint32_t)toc_size);
    /* Modern cookie readers expect a Python version and a nonempty library
     * field. These placeholders identify data with no interpreter dependency. */
    extra_put32be(cookie + 20U, 300U);
    memcpy(cookie + 24U, "data-only", sizeof("data-only"));
    return extra_write(output, cookie, sizeof(cookie));
}

#include "native_pyinstaller_repack.h"

#endif
