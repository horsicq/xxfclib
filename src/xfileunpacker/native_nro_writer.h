/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XFU_NATIVE_NRO_WRITER_H
#define XFU_NATIVE_NRO_WRITER_H

#include <xxfclib/formats/executable/nintendo_nro/xx_nintendo_nro.h>
#include <xxfclib/data/xx_data.h>
#include "native_nro_romfs.h"

typedef struct extra_nro_segment {
    uint64_t file_offset;
    uint32_t offset, file_size, memory_size, padded_size;
} extra_nro_segment;

static bool extra_nro_extent(uint64_t offset, uint64_t size, uint64_t limit)
{
    return offset <= limit && size <= limit - offset;
}

static uint32_t extra_nro_page_size(uint32_t size)
{
    return (size + 0xfffU) & ~UINT32_C(0xfff);
}

static bool extra_nro_elf_note(xx_io_device *input, uint64_t total, uint64_t offset, uint64_t size, uint8_t build_id[32], bool *found,
                               const xfu_request *request, xx_pd_struct *pd)
{
    uint8_t header[12], name[4], id[32] = {0};
    uint64_t end;
    if (!extra_nro_extent(offset, size, total) || size > 1024U * 1024U) return false;
    end = offset + size;
    while (offset < end) {
        uint32_t name_size, desc_size;
        uint64_t desc, next;
        if (extra_cancelled(request, pd) || !extra_nro_extent(offset, sizeof(header), end) ||
            !xx_io_read_at(input, (int64_t)offset, header, sizeof(header))) return false;
        name_size = xx_data_get_le32(header);
        desc_size = xx_data_get_le32(header + 4U);
        offset += sizeof(header);
        desc = offset + (((uint64_t)name_size + 3U) & ~UINT64_C(3));
        next = desc + (((uint64_t)desc_size + 3U) & ~UINT64_C(3));
        if (next > end) return false;
        if (xx_data_get_le32(header + 8U) == 3U && name_size == sizeof(name) && desc_size) {
            if (!xx_io_read_at(input, (int64_t)offset, name, sizeof(name))) return false;
            if (memcmp(name, "GNU\0", sizeof(name)) == 0) {
                memset(id, 0, sizeof(id));
                if (!xx_io_read_at(input, (int64_t)desc, id, desc_size < sizeof(id) ? desc_size : sizeof(id)) ||
                    (*found && memcmp(id, build_id, sizeof(id)) != 0)) return false;
                memcpy(build_id, id, sizeof(id));
                *found = true;
            }
        }
        offset = next;
    }
    return true;
}

/* Layout references: switchbrew/switch-tools src/elf2nro.c and libnx's
 * nx/switch.ld and nx/source/runtime/switch_crt0.s. The input already supplies
 * the Switch homebrew startup and relocation data. Conversion only changes
 * the file layout and fills the startup's reserved NRO header. */
static bool extra_nro_parse_elf(xx_io_device *input, uint64_t total, extra_nro_segment segments[3], uint8_t header[XX_NRO_ENTRY_OFFSET],
                                const xfu_request *request, xx_pd_struct *pd)
{
    uint8_t elf[64], record[64], mod_magic[4];
    uint64_t phoff, shoff;
    uint32_t phnum, shnum, entry, module, image = 0, bss;
    bool found_id = false, found_load[3] = {false};
    size_t i;

    if (!extra_nro_extent(0, sizeof(elf), total) || !xx_io_read_at(input, 0, elf, sizeof(elf)) ||
        memcmp(elf, "\x7f" "ELF\2\1\1", 7U) || xx_data_get_le16(elf + 16U) != 3U || xx_data_get_le16(elf + 18U) != 183U ||
        xx_data_get_le32(elf + 20U) != 1U || xx_data_get_le64(elf + 24U) != 0U || xx_data_get_le16(elf + 52U) != sizeof(elf)) return false;
    phoff = xx_data_get_le64(elf + 32U);
    shoff = xx_data_get_le64(elf + 40U);
    phnum = xx_data_get_le16(elf + 56U);
    shnum = xx_data_get_le16(elf + 60U);
    if (phnum < 3U || phnum > 256U || phoff < sizeof(elf) || xx_data_get_le16(elf + 54U) != 56U ||
        !extra_nro_extent(phoff, (uint64_t)phnum * 56U, total) ||
        (shnum && (shoff < sizeof(elf) || xx_data_get_le16(elf + 58U) != sizeof(record) ||
                   !extra_nro_extent(shoff, (uint64_t)shnum * sizeof(record), total))) || (!shnum && shoff != 0U)) return false;
    for (i = 0; i < phnum; ++i) {
        uint32_t type, flags;
        uint64_t file_offset, offset, file_size, memory_size, align;
        size_t part;
        if (extra_cancelled(request, pd) || !xx_io_read_at(input, (int64_t)(phoff + i * 56U), record, 56U)) return false;
        type = xx_data_get_le32(record);
        file_offset = xx_data_get_le64(record + 8U);
        file_size = xx_data_get_le64(record + 32U);
        if (type == 3U) return false; /* A Switch homebrew ELF has no host interpreter. */
        if (type == 4U && !extra_nro_elf_note(input, total, file_offset, file_size, header + 0x40U, &found_id, request, pd)) return false;
        if (type != 1U) continue;
        flags = xx_data_get_le32(record + 4U);
        part = flags == 5U ? 0U : flags == 4U ? 1U : flags == 6U ? 2U : 3U;
        offset = xx_data_get_le64(record + 16U);
        memory_size = xx_data_get_le64(record + 40U);
        align = xx_data_get_le64(record + 48U);
        if (part >= 3U || found_load[part] || offset > XX_NRO_MAX_MEMORY_SIZE || (offset & 0xfffU) || !file_size ||
            file_size > memory_size || memory_size > XX_NRO_MAX_MEMORY_SIZE || (part != 2U && file_size != memory_size) ||
            !extra_nro_extent(file_offset, file_size, total) || (align > 1U && ((align & (align - 1U)) || file_offset % align != offset % align))) return false;
        found_load[part] = true;
        segments[part].file_offset = file_offset;
        segments[part].offset = (uint32_t)offset;
        segments[part].file_size = (uint32_t)file_size;
        segments[part].padded_size = extra_nro_page_size((uint32_t)file_size);
        segments[part].memory_size = (uint32_t)memory_size;
    }
    for (i = 0; i < 3U; ++i) {
        if (!found_load[i] || segments[i].offset != image || segments[i].padded_size > XX_NRO_MAX_MEMORY_SIZE - image) return false;
        for (size_t j = 0; j < i; ++j) {
            if (segments[i].file_offset < segments[j].file_offset + segments[j].file_size &&
                segments[j].file_offset < segments[i].file_offset + segments[i].file_size) return false;
        }
        image += segments[i].padded_size;
        xx_data_set_le32(header + 0x20U + i * 8U, segments[i].offset);
        xx_data_set_le32(header + 0x24U + i * 8U, segments[i].padded_size);
    }
    bss = extra_nro_page_size(segments[2].memory_size) - segments[2].padded_size;
    if (bss > XX_NRO_MAX_MEMORY_SIZE - image || segments[0].file_size < XX_NRO_ENTRY_OFFSET + 4U ||
        !xx_io_read_at(input, (int64_t)segments[0].file_offset, record, 16U)) return false;
    memcpy(header, record, 16U);
    entry = xx_data_get_le32(header);
    if ((entry & UINT32_C(0xfc000000)) != UINT32_C(0x14000000)) return false;
    entry = (entry & UINT32_C(0x03ffffff)) * 4U;
    if (entry < XX_NRO_ENTRY_OFFSET || entry > segments[0].file_size - 4U) return false;
    for (i = 0x10U; i < XX_NRO_ENTRY_OFFSET; i += sizeof(record)) {
        size_t length = XX_NRO_ENTRY_OFFSET - i < sizeof(record) ? XX_NRO_ENTRY_OFFSET - i : sizeof(record);
        if (!xx_io_read_at(input, (int64_t)(segments[0].file_offset + i), record, length)) return false;
        for (size_t j = 0; j < length; ++j) if (record[j]) return false;
    }
    module = xx_data_get_le32(header + 4U);
    if (module) {
        for (i = 0; i < 3U; ++i) {
            if (module >= segments[i].offset && extra_nro_extent(module - segments[i].offset, 28U, segments[i].file_size)) break;
        }
        if (module < XX_NRO_ENTRY_OFFSET || (module & 3U) || i == 3U ||
            !xx_io_read_at(input, (int64_t)(segments[i].file_offset + module - segments[i].offset), mod_magic, sizeof(mod_magic)) ||
            memcmp(mod_magic, "MOD0", sizeof(mod_magic)) != 0) return false;
    }
    for (i = 0; i < shnum; ++i) {
        if (extra_cancelled(request, pd) || !xx_io_read_at(input, (int64_t)(shoff + i * sizeof(record)), record, sizeof(record))) return false;
        if (xx_data_get_le32(record + 4U) == 7U &&
            !extra_nro_elf_note(input, total, xx_data_get_le64(record + 24U), xx_data_get_le64(record + 32U), header + 0x40U, &found_id, request, pd)) return false;
    }
    memcpy(header + XX_NRO_HEADER_OFFSET, "NRO0", 4U);
    xx_data_set_le32(header + 0x18U, image);
    xx_data_set_le32(header + 0x38U, bss);
    return true;
}

static bool extra_nro_write_elf(xx_io_device *input, xx_io_device *output, const extra_nro_segment segments[3],
                                const uint8_t header[XX_NRO_ENTRY_OFFSET], const xfu_request *request, xx_pd_struct *pd)
{
    uint8_t buffer[65536];
    size_t part;
    if (!extra_write(output, header, XX_NRO_ENTRY_OFFSET)) return false;
    for (part = 0; part < 3U; ++part) {
        uint32_t at = part == 0U ? XX_NRO_ENTRY_OFFSET : 0U;
        while (at < segments[part].file_size) {
            size_t span = segments[part].file_size - at;
            if (span > sizeof(buffer)) span = sizeof(buffer);
            if (extra_cancelled(request, pd) || !xx_io_read_at(input, (int64_t)(segments[part].file_offset + at), buffer, span) ||
                !extra_write(output, buffer, span)) return false;
            at += (uint32_t)span;
        }
        if (!extra_iso_zero(output, segments[part].padded_size - at)) return false;
    }
    return !extra_cancelled(request, pd);
}

/* Rebuild from extracted segments or convert an already linked ELF. Both
 * forms use the same ASET writer. Segment gaps are written as zero bytes. */
static bool extra_nro_write(const xfu_request *request, const extra_source *sources, xx_io_device *output, xx_pd_struct *pd)
{
    static const char *const names[] = {"text.bin", "rodata.bin", "data.bin", "icon.jpg", "control.nacp", "romfs.bin"};
    const extra_source *parts[6] = {NULL};
    const extra_source *elf = NULL, *romfs_root = NULL;
    extra_romfs romfs = {0};
    uint8_t header[XX_NRO_ENTRY_OFFSET] = {0}, assets[0x38] = {'A', 'S', 'E', 'T'};
    extra_nro_segment segments[3] = {0};
    uint64_t image, written = 0, asset_end = sizeof(assets);
    xx_io_device *input = NULL;
    size_t i, part;
    bool ok = false;

    for (i = 0; i < request->file_count; ++i) {
        const char *leaf = strrchr(sources[i].name, '/');
        leaf = leaf ? leaf + 1U : sources[i].name;
        if (sources[i].directory && xx_str_icmp(leaf, "romfs") == 0) {
            if (romfs_root && !extra_romfs_relative(sources[i].name, romfs_root)) {
                if (!extra_romfs_relative(romfs_root->name, &sources[i])) {
                    extra_log(request, "NRO requires at most one romfs directory");
                    return false;
                }
                romfs_root = &sources[i];
            } else if (!romfs_root) romfs_root = &sources[i];
        }
    }
    for (i = 0; i < request->file_count; ++i) {
        const char *leaf = strrchr(sources[i].name, '/');
        const char *extension;
        if (romfs_root && (&sources[i] == romfs_root || extra_romfs_relative(sources[i].name, romfs_root))) continue;
        leaf = leaf ? leaf + 1U : sources[i].name;
        extension = strrchr(leaf, '.');
        if (!sources[i].directory && extension && xx_str_icmp(extension, ".elf") == 0 && !elf) {
            elf = &sources[i];
            continue;
        }
        for (part = 0; part < sizeof(parts) / sizeof(parts[0]); ++part)
            if (xx_str_icmp(leaf, names[part]) == 0) break;
        if (part == sizeof(parts) / sizeof(parts[0]) || parts[part] || sources[i].directory) {
            extra_log(request, "%s: unexpected or duplicate NRO input", sources[i].path);
            return false;
        }
        parts[part] = &sources[i];
    }
    if (romfs_root && parts[5]) {
        extra_log(request, "NRO accepts either a romfs directory or romfs.bin");
        return false;
    }
    if (elf) {
        if (parts[0] || parts[1] || parts[2]) goto invalid;
        input = xfu_native_open_member(elf->member);
        if (!input || !extra_nro_parse_elf(input, elf->size, segments, header, request, pd)) goto invalid;
        image = xx_data_get_le32(header + 0x18U);
    } else {
        bool valid;
        if (!parts[0] || !parts[1] || !parts[2] || parts[0]->size <= sizeof(header)) goto invalid;
        input = xfu_native_open_member(parts[0]->member);
        if (!input) goto invalid;
        valid = xx_io_read_at(input, 0, header, sizeof(header));
        if (xx_io_close(input) != 0) valid = false;
        input = NULL;
        if (!valid || memcmp(header + XX_NRO_HEADER_OFFSET, "NRO0", 4U) != 0 || xx_data_get_le32(header + 0x14U) != 0U) goto invalid;
        image = xx_data_get_le32(header + 0x18U);
        if (image < sizeof(header) || image > XX_NRO_MAX_MEMORY_SIZE) goto invalid;
        for (part = 0; part < 3U; ++part) {
            uint32_t offset = xx_data_get_le32(header + 0x20U + part * 8U);
            uint32_t size = xx_data_get_le32(header + 0x24U + part * 8U);
            if ((!part && offset) || offset < written || !extra_nro_extent(offset, size, image) || size != parts[part]->size) goto invalid;
            segments[part].offset = offset;
            written = (uint64_t)offset + size;
        }
        if (xx_data_get_le32(header + 0x38U) > XX_NRO_MAX_MEMORY_SIZE - parts[2]->size) goto invalid;
    }
    if (romfs_root && !extra_romfs_prepare(&romfs, request, sources, romfs_root, pd)) {
        if (!extra_cancelled(request, pd)) extra_log(request, "%s: invalid RomFS directory layout", romfs_root->path);
        goto done;
    }
    for (part = 3U; part < 6U; ++part) {
        size_t field = 8U + (part - 3U) * 16U;
        uint64_t size = parts[part] ? parts[part]->size : part == 5U ? romfs.size : 0U;
        if (!size) continue;
        if (!extra_nro_extent(asset_end, size, (uint64_t)INT64_MAX - image)) goto invalid;
        extra_pfs0_put_le(assets + field, asset_end, 8U);
        extra_pfs0_put_le(assets + field + 8U, size, 8U);
        asset_end += size;
    }
    if (elf) {
        if (!extra_nro_write_elf(input, output, segments, header, request, pd)) goto done;
    } else {
        written = 0;
        for (part = 0; part < 3U; ++part) {
            if (extra_cancelled(request, pd) || !extra_iso_zero(output, segments[part].offset - written) ||
                !extra_copy(parts[part], output, request, pd)) goto done;
            written = segments[part].offset + parts[part]->size;
        }
        if (extra_cancelled(request, pd) || !extra_iso_zero(output, image - written)) goto done;
    }
    if (asset_end != sizeof(assets)) {
        if (!extra_write(output, assets, sizeof(assets))) goto done;
        for (part = 3U; part < 6U; ++part)
            if (parts[part] && !extra_copy(parts[part], output, request, pd)) goto done;
        if (romfs.size && !extra_romfs_write(&romfs, request, output, pd)) goto done;
    }
    ok = !extra_cancelled(request, pd);
    goto done;

invalid:
    if (!extra_cancelled(request, pd))
        extra_log(request, elf ? "NRO requires a linked AArch64 Switch homebrew ELF with a valid startup and three load segments" :
                                  "NRO requires matching text.bin, rodata.bin, and data.bin segments from a version 0 image");
done:
    if (input && xx_io_close(input) != 0) ok = false;
    extra_romfs_clear(&romfs);
    return ok;
}

#endif
