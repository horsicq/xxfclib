/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * PyInstaller CArchive wire fields are documented by bootloader/src/pyi_archive.h.
 */
#ifndef XFU_NATIVE_PYINSTALLER_REPACK_H
#define XFU_NATIVE_PYINSTALLER_REPACK_H

#include <xxfclib/data/xx_data.h>
#include <xxfclib/formats/executable/pyc/xx_pyc.h>
#include <xxfclib/formats/executable/pyinstaller_one_executable/xx_pyinstaller_one_executable.h>

#define XFU_PYI_PYC_HEADER 16U

typedef struct xfu_pyi_repack_input {
    char *script_name;
    uint8_t type;
} xfu_pyi_repack_input;

typedef struct xfu_pyi_repack_entry {
    uint8_t *record;
    const xfu_native_member *data;
    uint32_t offset;
} xfu_pyi_repack_entry;

typedef struct xfu_pyi_repack_name {
    const char *name;
    size_t index;
    bool input;
} xfu_pyi_repack_name;

static bool xfu_pyi_repack_span(uint64_t at, uint64_t size, uint64_t limit)
{
    return at <= limit && size <= limit - at;
}

/* A certificate is a signature over the content we change. Only accept an
 * unsigned executable and require every PE section to precede the package. */
static bool xfu_pyi_repack_bootloader(xx_io_device *input, uint64_t package, uint32_t *target)
{
    uint8_t dos[64], coff[24], optional[152], section[40];
    uint32_t nt, entry, headers, directory, security;
    uint16_t sections, optional_size, flags;
    uint64_t at;
    bool entry_mapped = false;
    unsigned i;

    if (!xfu_pyi_repack_span(0U, sizeof(dos), package) || !xx_io_read_at(input, 0, dos, sizeof(dos)) || memcmp(dos, "MZ", 2U)) return false;
    nt = xx_data_get_le32(dos + 0x3cU);
    if (nt < sizeof(dos) || !xfu_pyi_repack_span(nt, sizeof(coff), package) || !xx_io_read_at(input, nt, coff, sizeof(coff)) ||
        memcmp(coff, "PE\0\0", 4U)) return false;
    sections = xx_data_get_le16(coff + 6U);
    optional_size = xx_data_get_le16(coff + 20U);
    flags = xx_data_get_le16(coff + 22U);
    at = (uint64_t)nt + sizeof(coff);
    if (!sections || sections > 96U || !(flags & 2U) || (flags & 0x2000U) || optional_size < 96U ||
        !xfu_pyi_repack_span(at, optional_size, package) ||
        !xx_io_read_at(input, (int64_t)at, optional, optional_size < sizeof(optional) ? optional_size : sizeof(optional))) return false;
    switch (xx_data_get_le16(optional)) {
        case 0x10bU: directory = 92U; security = 128U; break;
        case 0x20bU: directory = 108U; security = 144U; break;
        default: return false;
    }
    if (optional_size < directory + 4U) return false;
    if (xx_data_get_le32(optional + directory) >= 5U &&
        (optional_size < security + 8U || xx_data_get_le64(optional + security))) return false;
    entry = xx_data_get_le32(optional + 16U);
    headers = xx_data_get_le32(optional + 60U);
    at += optional_size;
    if (!entry || headers > package || !xfu_pyi_repack_span(at, (uint64_t)sections * sizeof(section), headers)) return false;
    for (i = 0; i < sections; ++i, at += sizeof(section)) {
        uint32_t address, raw, size;
        if (!xx_io_read_at(input, (int64_t)at, section, sizeof(section))) return false;
        address = xx_data_get_le32(section + 12U);
        size = xx_data_get_le32(section + 16U);
        raw = xx_data_get_le32(section + 20U);
        if (size && (raw < headers || !xfu_pyi_repack_span(raw, size, package))) return false;
        if (entry >= address && entry - address < size && (xx_data_get_le32(section + 36U) & 0x20000000U)) entry_mapped = true;
    }
    *target = ((uint32_t)xx_data_get_le16(coff + 4U) << 16U) | xx_data_get_le16(optional);
    return entry_mapped && (*target >> 16U);
}

static unsigned xfu_pyi_repack_fold(unsigned char c)
{
    if (c == '\\') return '/';
    return c >= 'A' && c <= 'Z' ? (unsigned)c + ('a' - 'A') : c;
}

static int xfu_pyi_repack_name_cmp(const char *left, const char *right, size_t limit)
{
    for (; limit; --limit, ++left, ++right) {
        unsigned l = xfu_pyi_repack_fold((unsigned char)*left), r = xfu_pyi_repack_fold((unsigned char)*right);
        if (!l || l != r) return (int)l - (int)r;
    }
    return 0;
}

static int xfu_pyi_repack_order(const void *a, const void *b)
{
    const xfu_pyi_repack_name *left = (const xfu_pyi_repack_name *)a, *right = (const xfu_pyi_repack_name *)b;
    return xfu_pyi_repack_name_cmp(left->name, right->name, SIZE_MAX);
}

static const xfu_pyi_repack_name *xfu_pyi_repack_find(const xfu_pyi_repack_name *names, size_t count, const char *prefix, size_t length)
{
    size_t first = 0U, last = count;
    while (first < last) {
        size_t mid = first + (last - first) / 2U;
        int cmp = xfu_pyi_repack_name_cmp(names[mid].name, prefix, length);
        if (cmp < 0) first = mid + 1U;
        else last = mid;
    }
    return first < count && xfu_pyi_repack_name_cmp(names[first].name, prefix, length) == 0 ? &names[first] : NULL;
}

static bool xfu_pyi_repack_match(const xfu_request *request, const xfu_native_member *members, const xfu_pyi_repack_input *inputs,
                                 const char *library, xfu_pyi_repack_entry *entries,
                                 xfu_pyi_repack_name *names, size_t count, bool *is_replacement, xx_pd_struct *pd)
{
    size_t at;
    qsort(names, count, sizeof(*names), xfu_pyi_repack_order);
    for (at = 0; at < count;) {
        const xfu_pyi_repack_name *input = NULL, *stored = NULL;
        size_t next, input_count = 0, stored_count = 0;
        if (extra_cancelled(request, pd)) return false;
        for (next = at; next < count && !xfu_pyi_repack_order(&names[at], &names[next]); ++next) {
            if (names[next].input) {
                input = &names[next];
                ++input_count;
            } else {
                stored = &names[next];
                ++stored_count;
            }
        }
        if (input) {
            const char *leaf = strrchr(input->name, '/');
            const char *separator;
            char child_prefix[XFU_PYI_NAME_MAX + 2U];
            size_t length = strlen(input->name);
            const xfu_native_member *member = &members[input->index];
            leaf = leaf ? leaf + 1U : input->name;
            if (input_count != 1U || stored_count > 1U || (stored && (entries[stored->index].record[17] != 'x' || inputs[input->index].type != 'x')) ||
                !xfu_pyi_repack_name_cmp(leaf, library, SIZE_MAX)) goto collision;
            memcpy(child_prefix, input->name, length);
            child_prefix[length] = '/';
            if (xfu_pyi_repack_find(names, count, child_prefix, length + 1U)) goto collision;
            for (separator = strchr(input->name, '/'); separator; separator = strchr(separator + 1U, '/')) {
                size_t prefix_size = (size_t)(separator - input->name);
                const xfu_pyi_repack_name *ancestor = xfu_pyi_repack_find(names, count, input->name, prefix_size);
                if (ancestor && !ancestor->name[prefix_size]) goto collision;
            }
            if (stored) {
                entries[stored->index].data = member;
                is_replacement[input->index] = true;
            }
            goto next_name;
collision:
            extra_log(request, "%s: PyInstaller member name collides with another archive entry", member->path);
            return false;
        }
next_name:
        at = next;
    }
    return true;
}

static bool xfu_pyi_repack_copy(xx_io_device *input, xx_io_device *output, uint64_t start, uint64_t size, const xfu_request *request, xx_pd_struct *pd)
{
    uint8_t buffer[65536];
    if (xx_io_seek64(input, (int64_t)start, SEEK_SET) != 0) return false;
    while (size) {
        size_t take = size < sizeof(buffer) ? (size_t)size : sizeof(buffer);
        ssize_t got;
        if (extra_cancelled(request, pd)) return false;
        got = xx_io_read(input, buffer, take);
        if (got <= 0 || (size_t)got > take || !extra_write(output, buffer, (size_t)got)) return false;
        size -= (uint64_t)got;
    }
    return true;
}

static bool xfu_pyi_repack_copy_member(const xfu_native_member *member, xx_io_device *output, const xfu_request *request, xx_pd_struct *pd)
{
    extra_source source = {0};
    source.member = member;
    source.path = member->path;
    source.size = (uint64_t)member->size;
    return extra_copy(&source, output, request, pd);
}

static bool xfu_pyi_repack_dll(xx_io_device *input, uint64_t size, uint32_t target)
{
    uint8_t dos[64], coff[26];
    uint32_t nt;
    uint16_t sections, optional, flags;
    if (size < sizeof(dos) || !xx_io_read_at(input, 0, dos, sizeof(dos)) || memcmp(dos, "MZ", 2U)) return false;
    nt = xx_data_get_le32(dos + 0x3cU);
    if (nt < sizeof(dos) || !xfu_pyi_repack_span(nt, sizeof(coff), size) || !xx_io_read_at(input, nt, coff, sizeof(coff)) ||
        memcmp(coff, "PE\0\0", 4U)) return false;
    sections = xx_data_get_le16(coff + 6U);
    optional = xx_data_get_le16(coff + 20U);
    flags = xx_data_get_le16(coff + 22U);
    return sections && sections <= 96U && optional >= 96U && (flags & 0x2002U) == 0x2002U &&
           (((uint32_t)xx_data_get_le16(coff + 4U) << 16U) | xx_data_get_le16(coff + 24U)) == target &&
           xfu_pyi_repack_span((uint64_t)nt + 24U, optional + (uint64_t)sections * 40U, size);
}

static bool xfu_pyi_repack_pyc(xx_io_device *input, int64_t size, uint32_t version, const uint8_t magic[4], xx_pd_struct *pd)
{
    xx_pyc pyc;
    uint8_t header[4];
    unsigned minor = 0;
    const char *at;
    bool valid = false;
    if (size <= XFU_PYI_PYC_HEADER || !xx_io_read_at(input, 0, header, sizeof(header)) || memcmp(header, magic, sizeof(header))) return false;
    xx_pyc_init(&pyc, input, 0);
    if (!xx_pyc_check_is_valid(&pyc.format, pd) || pyc.header_size != XFU_PYI_PYC_HEADER || pyc.flags == 2U ||
        pyc.format.format_size != size || pyc.version[0] != '3' || pyc.version[1] != '.') goto done;
    for (at = pyc.version + 2U; *at >= '0' && *at <= '9' && minor < 100U; ++at) minor = minor * 10U + (unsigned)(*at - '0');
    if (at != pyc.version + 2U && minor < 100U) valid = version == 300U + minor || (minor < 10U && version == 30U + minor);
done:
    xx_pyc_destroy(&pyc);
    return valid;
}

static bool xfu_pyi_repack_copy_new(const xfu_native_member *member, uint8_t type, uint32_t target, uint32_t version,
                                   const uint8_t magic[4], xx_io_device *output, const xfu_request *request, xx_pd_struct *pd)
{
    uint64_t skip = type == 's' ? XFU_PYI_PYC_HEADER : 0U;
    xx_io_device *input;
    bool valid, ok;
    if (type == 'x') return xfu_pyi_repack_copy_member(member, output, request, pd);
    input = xfu_native_open_member(member);
    if (!input) return false;
    valid = type == 's' ? xfu_pyi_repack_pyc(input, member->size, version, magic, pd) : xfu_pyi_repack_dll(input, (uint64_t)member->size, target);
    if (!valid && !extra_cancelled(request, pd)) {
        extra_log(request, "%s: expected %s", member->path,
                  type == 's' ? "complete Python bytecode matching the embedded PYZ" : "a PE DLL for the bootloader's architecture");
    }
    ok = valid && xfu_pyi_repack_copy(input, output, skip, (uint64_t)member->size - skip, request, pd);
    return xx_io_close(input) == 0 && ok;
}

static bool xfu_pyinstaller_executable_repack(const xfu_request *request, const xfu_native_member *members, xx_io_device *output, xx_pd_struct *pd)
{
    uint8_t cookie[88], pyz_header[12] = {0}, *toc = NULL;
    xx_io_device *input = NULL;
    xx_pyinstaller_one_executable archive;
    xfu_pyi_repack_entry *entries = NULL;
    xfu_pyi_repack_name *names = NULL;
    xfu_pyi_repack_input *inputs = NULL;
    bool *is_replacement = NULL;
    uint64_t package, data_size = 0, file_size, toc_size, new_toc_size;
    size_t existing, count = 0U, pos = 0U, i, additions = 0U;
    uint32_t target;
    size_t pyz_count = 0U;
    bool has_script = false, ok = false;

    if (!request->file_count || request->file_count > XFU_PYI_ENTRIES_MAX || members[0].directory || members[0].walked || members[0].size < 88 ||
        !(input = xfu_native_open_member(&members[0]))) {
        extra_log(request, "PyInstaller executable repack requires the original executable as its first input");
        return false;
    }
    file_size = (uint64_t)members[0].size;
    xx_pyinstaller_one_executable_init(&archive, input, 0);
    if (!xx_pyinstaller_one_executable_handle_base_info(&archive.format, pd) || archive.cookie_size != sizeof(cookie) ||
        archive.package_offset <= 0 || archive.cookie_offset < archive.package_offset || (uint64_t)archive.cookie_offset + sizeof(cookie) != file_size ||
        !xx_io_read_at(input, archive.cookie_offset, cookie, sizeof(cookie)) || !xfu_pyi_repack_bootloader(input, (uint64_t)archive.package_offset, &target)) goto invalid;
    package = (uint64_t)archive.package_offset;
    toc_size = new_toc_size = xx_data_get_be32(cookie + 16U);
    existing = (size_t)archive.number_of_entries;
    if (!existing || existing > XFU_PYI_ENTRIES_MAX || !toc_size || toc_size > XFU_PYI_TOC_MAX) goto invalid;
    entries = (xfu_pyi_repack_entry *)calloc(existing, sizeof(*entries));
    names = (xfu_pyi_repack_name *)calloc(existing + request->file_count, sizeof(*names));
    inputs = (xfu_pyi_repack_input *)calloc(request->file_count, sizeof(*inputs));
    is_replacement = (bool *)calloc(request->file_count, sizeof(*is_replacement));
    toc = (uint8_t *)malloc((size_t)toc_size);
    if (!entries || !names || !inputs || !is_replacement || !toc || !xx_io_read_at(input, archive.cookie_offset - (int64_t)toc_size, toc, (size_t)toc_size)) goto done;

    for (i = 0; i < existing; ++i) {
        uint8_t *record = toc + pos;
        uint32_t length;
        const char *name;
        if (extra_cancelled(request, pd) || toc_size - pos < XFU_PYI_ENTRY_FIXED + 1U) goto done;
        length = xx_data_get_be32(record);
        if (length < XFU_PYI_ENTRY_FIXED + 1U || length > toc_size - pos ||
            !memchr(record + XFU_PYI_ENTRY_FIXED, 0, length - XFU_PYI_ENTRY_FIXED)) goto invalid;
        entries[i].record = record;
        name = (const char *)record + XFU_PYI_ENTRY_FIXED;
        if (record[17] == 's' && xx_data_get_be32(record + 12U)) has_script = true;
        if (record[17] == 'z') {
            uint32_t packed = xx_data_get_be32(record + 8U);
            ++pyz_count;
            if (pyz_count == 1U && !record[16] && packed >= sizeof(pyz_header) &&
                (!xx_io_read_at(input, archive.package_offset + xx_data_get_be32(record + 4U), pyz_header, sizeof(pyz_header)) ||
                 xx_data_get_be32(pyz_header + 8U) < sizeof(pyz_header) || xx_data_get_be32(pyz_header + 8U) >= packed)) {
                memset(pyz_header, 0, sizeof(pyz_header));
            }
        }
        if (record[17] == 'd') {
            const char *colon = strrchr(name, ':');
            if (colon) name = colon + 1U;
        }
        if (record[17] != 'o' && *name) names[count++] = (xfu_pyi_repack_name){name, i, false};
        pos += length;
    }
    if (!has_script || pos != toc_size) goto invalid;
    for (i = 1U; i < request->file_count; ++i) {
        const char *name = members[i].name;
        const char *extension;
        if (extra_cancelled(request, pd)) goto done;
        if (members[i].directory) continue;
        if (!xfu_pyi_safe_name(members[i].name) || members[i].size < 0 || (uint64_t)members[i].size > UINT32_MAX) {
            extra_log(request, "%s: PyInstaller executable cannot store this data member", members[i].path);
            goto done;
        }
        extension = strrchr(name, '.');
        inputs[i].type = 'x';
        if (extension && !xfu_pyi_repack_name_cmp(extension, ".pyc", SIZE_MAX)) {
            const char *leaf = strrchr(name, '/');
            size_t length;
            leaf = leaf ? leaf + 1U : name;
            length = (size_t)(extension - leaf);
            if (!length || members[i].size <= XFU_PYI_PYC_HEADER || pyz_count != 1U || memcmp(pyz_header, "PYZ\0", 4U)) {
                extra_log(request, "%s: PyInstaller script needs an extensionless name and one uncompressed embedded PYZ", members[i].path);
                goto done;
            }
            inputs[i].script_name = (char *)malloc(length + 1U);
            if (!inputs[i].script_name) goto done;
            memcpy(inputs[i].script_name, leaf, length);
            inputs[i].script_name[length] = 0;
            name = inputs[i].script_name;
            if (!xfu_pyi_safe_name(name)) goto done;
            inputs[i].type = 's';
        } else if (extension && (!xfu_pyi_repack_name_cmp(extension, ".dll", SIZE_MAX) || !xfu_pyi_repack_name_cmp(extension, ".pyd", SIZE_MAX))) {
            inputs[i].type = 'b';
        }
        names[count++] = (xfu_pyi_repack_name){name, i, true};
    }
    if (!xfu_pyi_repack_match(request, members, inputs, archive.python_library, entries, names, count, is_replacement, pd)) goto done;
    for (i = 0; i < existing; ++i) {
        uint64_t size = entries[i].data ? (uint64_t)entries[i].data->size : xx_data_get_be32(entries[i].record + 8U);
        if (size > UINT32_MAX - data_size) goto too_large;
        entries[i].offset = (uint32_t)data_size;
        data_size += size;
    }
    for (i = 1U; i < request->file_count; ++i) {
        uint64_t size;
        if (members[i].directory || is_replacement[i]) continue;
        size = (uint64_t)members[i].size - (inputs[i].type == 's' ? XFU_PYI_PYC_HEADER : 0U);
        if (size > UINT32_MAX - data_size) goto too_large;
        data_size += size;
        new_toc_size += xfu_pyi_entry_size(strlen(inputs[i].script_name ? inputs[i].script_name : members[i].name));
        ++additions;
    }
    if (existing + additions > XFU_PYI_ENTRIES_MAX || new_toc_size > XFU_PYI_TOC_MAX || data_size + new_toc_size + sizeof(cookie) > UINT32_MAX) goto too_large;

    if (!xfu_pyi_repack_copy(input, output, 0U, package, request, pd)) goto done;
    for (i = 0; i < existing; ++i) {
        uint8_t *record = entries[i].record;
        uint32_t stored_size = xx_data_get_be32(record + 8U);
        if (entries[i].data) {
            uint32_t size = (uint32_t)entries[i].data->size;
            if (!xfu_pyi_repack_copy_member(entries[i].data, output, request, pd)) goto done;
            extra_put32be(record + 8U, size);
            extra_put32be(record + 12U, size);
            record[16] = 0;
        } else if (stored_size && !xfu_pyi_repack_copy(input, output, package + xx_data_get_be32(record + 4U), stored_size, request, pd)) goto done;
        extra_put32be(record + 4U, entries[i].offset);
    }
    for (i = 1U; i < request->file_count; ++i)
        if (!members[i].directory && !is_replacement[i] &&
            !xfu_pyi_repack_copy_new(&members[i], inputs[i].type, target, archive.python_version, pyz_header + 4U, output, request, pd)) goto done;

    if (extra_cancelled(request, pd) || !extra_write(output, toc, (size_t)toc_size)) goto done;
    pos = entries[existing - 1U].offset + xx_data_get_be32(entries[existing - 1U].record + 8U);
    for (i = 1U; i < request->file_count; ++i) {
        uint8_t record[XFU_PYI_ENTRY_FIXED + XFU_PYI_NAME_MAX + 16U] = {0};
        const xfu_native_member *member = &members[i];
        const char *name = inputs[i].script_name ? inputs[i].script_name : member->name;
        uint32_t size;
        size_t k, name_size, entry_size;
        if (member->directory || is_replacement[i]) continue;
        size = (uint32_t)member->size - (inputs[i].type == 's' ? XFU_PYI_PYC_HEADER : 0U);
        name_size = strlen(name);
        entry_size = xfu_pyi_entry_size(name_size);
        extra_put32be(record, (uint32_t)entry_size);
        extra_put32be(record + 4U, (uint32_t)pos);
        extra_put32be(record + 8U, size);
        extra_put32be(record + 12U, size);
        record[17] = inputs[i].type;
        for (k = 0; k < name_size; ++k) record[XFU_PYI_ENTRY_FIXED + k] = name[k] == '/' ? '\\' : (uint8_t)name[k];
        if (extra_cancelled(request, pd) || !extra_write(output, record, entry_size)) goto done;
        pos += size;
    }
    extra_put32be(cookie + 8U, (uint32_t)(data_size + new_toc_size + sizeof(cookie)));
    extra_put32be(cookie + 12U, (uint32_t)data_size);
    extra_put32be(cookie + 16U, (uint32_t)new_toc_size);
    ok = extra_write(output, cookie, sizeof(cookie));
    goto done;
too_large:
    extra_log(request, "PyInstaller executable exceeds its CArchive size or entry count limit");
    goto done;
invalid:
    if (!extra_cancelled(request, pd)) extra_log(request, "%s: expected an unsigned PyInstaller 2.1+ Windows executable with a valid CArchive", members[0].path);
done:
    if (inputs) {
        for (i = 1U; i < request->file_count; ++i) free(inputs[i].script_name);
        free(inputs);
    }
    free(entries);
    free(names);
    free(is_replacement);
    free(toc);
    xx_pyinstaller_one_executable_destroy(&archive);
    if (xx_io_close(input) != 0) ok = false;
    return ok;
}

#endif
