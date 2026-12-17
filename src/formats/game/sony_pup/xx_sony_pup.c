/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * PS3/Vita PUP and SLB2 update packages.
 * https://playstationdev.wiki/ps3/PUP
 * https://www.psdevwiki.com/ps4/SLB2
 * Members are exported as stored. Signatures are not authenticated and
 * encrypted inner objects are not decoded.
 */
#include "xxfclib/formats/game/sony_pup/xx_sony_pup.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"

#define SONY_PUP_MAX_ENTRIES 1024U
#define SONY_PUP_ENTRY_SIZE 0x20U
#define SONY_SLB2_ENTRY_SIZE 0x30U
#define SONY_SLB2_SECTOR_SIZE 0x200U

typedef struct sony_pup_layout {
    xx_file_type_t type;
    uint32_t version;
    uint64_t count, table, data, size;
} sony_pup_layout;

static bool sony_pup_read_layout(xx_io_device *device, int64_t base, sony_pup_layout *layout)
{
    uint8_t header[0x30];
    int64_t end;
    uint64_t available, length;
    bool big;
    if (!device || base < 0 || (end = xx_io_size(device)) < base) return false;
    available = (uint64_t)(end - base);
    if (available < 0x20U || !xx_io_read_at(device, base, header, 0x20U)) return false;
    if (xx_rt_memcmp(header, "SLB2", 4U) == 0) {
        /* Initial containers use version 1. Current public PS4/PS5 update
         * packages use versions 2/3 with the same outer directory layout. */
        layout->version = xx_data_get_le32(header + 4U);
        if (layout->version < 1U || layout->version > 3U) return false;
        layout->type = XX_FILE_TYPE_SONY_SLB2;
        layout->count = xx_data_get_le32(header + 0x0cU);
        layout->table = 0x20U;
        layout->size = (uint64_t)xx_data_get_le32(header + 0x10U) * SONY_SLB2_SECTOR_SIZE;
        if (!layout->count || layout->count > SONY_PUP_MAX_ENTRIES) return false;
        length = layout->table + layout->count * SONY_SLB2_ENTRY_SIZE;
        layout->data = (length + SONY_SLB2_SECTOR_SIZE - 1U) & ~(uint64_t)(SONY_SLB2_SECTOR_SIZE - 1U);
        return layout->data <= layout->size && layout->size <= available;
    }

    if (xx_rt_memcmp(header, "SCEUF\0\0", 7U) != 0 ||
        available < sizeof(header) || !xx_io_read_at(device, base + 0x20U, header + 0x20U, 0x10U))
        return false;
    if (header[7] == 0U && xx_data_get_u64(header + 8U, 8U, 0, true) == 1U) {
        layout->type = XX_FILE_TYPE_SONY_PS3_PUP;
        layout->version = 1U;
        layout->table = 0x30U;
        big = true;
    } else if (xx_data_get_u64(header + 8U, 8U, 0, false) == 2U) {
        layout->type = XX_FILE_TYPE_SONY_PSVITA_PUP;
        layout->version = 2U;
        layout->table = 0x80U;
        big = false;
    } else {
        return false;
    }
    layout->count = xx_data_get_u64(header + 0x18U, 8U, 0, big);
    if (!layout->count || layout->count > SONY_PUP_MAX_ENTRIES) return false;
    layout->data = xx_data_get_u64(header + 0x20U, 8U, 0, big);
    length = xx_data_get_u64(header + 0x28U, 8U, 0, big);
    /* Each segment has a corresponding digest record. The digest bytes are
     * opaque here, but the described tables must fit before the payload. */
    if (layout->data < layout->table + layout->count * (big ? 0x40U : 0x60U) + (big ? 0x14U : 0x20U) ||
        layout->data > available || length > available - layout->data)
        return false;
    layout->size = layout->data + length;
    return true;
}

xx_file_type_t xx_sony_pup_probe_type(xx_io_device *device, int64_t base)
{
    sony_pup_layout layout;
    return sony_pup_read_layout(device, base, &layout) ? layout.type : XX_FILE_TYPE_UNKNOWN;
}

static const char *sony_pup_segment_name(uint64_t id, bool ps3)
{
    switch (id) {
        case 0x100: return "version.txt";
        case 0x101: return "license.xml";
        case 0x102: return ps3 ? "promo_flags.txt" : NULL;
        case 0x103: return ps3 ? "update_flags.txt" : NULL;
        case 0x104: return ps3 ? "patch_build.txt" : NULL;
        case 0x200: return ps3 ? "ps3swu.self" : "psp2swu.self";
        case 0x201: return ps3 ? "vsh.tar" : NULL;
        case 0x203: return ps3 ? "patch_data.pkg" : NULL;
        case 0x204: return ps3 ? NULL : "cui_setupper.self";
        case 0x300: return ps3 ? "update_files.tar" : NULL;
        case 0x400: return ps3 ? NULL : "package_scewm.wm";
        case 0x401: return ps3 ? NULL : "package_sceas.as";
        case 0x501: return ps3 ? "spkg_hdr.tar" : NULL;
        case 0x601: return ps3 ? "ps3swu2.self" : NULL;
        default: return NULL;
    }
}

static bool sony_slb2_name(const uint8_t *raw, char *name)
{
    size_t i;
    for (i = 0; i < 32U && raw[i]; ++i) {
        uint8_t c = raw[i];
        if (c < 0x20U || c >= 0x7fU || c == '/' || c == '\\') return false;
        name[i] = (char)c;
    }
    name[i] = 0;
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_WINDOWS_STEM) &&
           !xx_archive_reserved_component_legacy(name, i);
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    sony_pup_layout layout;
    uint64_t i;
    bool slb2, ps3;
    if (!sony_pup_read_layout(f->device, f->base_address, &layout) || f->file_type != layout.type) return false;
    slb2 = layout.type == XX_FILE_TYPE_SONY_SLB2;
    ps3 = layout.type == XX_FILE_TYPE_SONY_PS3_PUP;
    for (i = 0; i < layout.count; ++i) {
        uint8_t entry[SONY_SLB2_ENTRY_SIZE];
        char name[64];
        uint64_t offset, size, stride = slb2 ? SONY_SLB2_ENTRY_SIZE : SONY_PUP_ENTRY_SIZE;
        if ((pd && xx_pd_is_stopped(pd)) || !pm_read(f, (int64_t)(layout.table + i * stride), entry, (size_t)stride))
            return false;
        if (slb2) {
            size_t j;
            offset = (uint64_t)xx_data_get_le32(entry) * SONY_SLB2_SECTOR_SIZE;
            size = xx_data_get_le32(entry + 4U);
            if (!sony_slb2_name(entry + 0x10U, name)) return false;
            for (j = 0; j < s->count; ++j)
                if (xx_str_icmp(s->items[j].display_name, name) == 0) return false;
        } else {
            uint64_t id = xx_data_get_u64(entry, 8U, 0, ps3);
            const char *known = sony_pup_segment_name(id, ps3);
            offset = xx_data_get_u64(entry + 8U, 8U, 0, ps3);
            size = xx_data_get_u64(entry + 0x10U, 8U, 0, ps3);
            if (known) xx_rt_snprintf(name, sizeof(name), "%s", known);
            else xx_rt_snprintf(name, sizeof(name), "segment-%04llx.bin", (unsigned long long)id);
        }
        if (offset < layout.data || !pm_add_disjoint(f, s, name, offset, size, layout.size, SONY_PUP_MAX_ENTRIES))
            return false;
        if (slb2) {
            s->items[s->count - 1U].display_name = xx_str_dup(name);
            if (!s->items[s->count - 1U].display_name) return false;
        }
    }
    s->size = (int64_t)layout.size;
    return true;
}

void xx_sony_pup_init(xx_sony_pup *reader, xx_io_device *device, int64_t base)
{
    sony_pup_layout layout;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    if (!reader) return;
    if (sony_pup_read_layout(device, base, &layout)) type = layout.type;
    xx_mem_zero(reader, sizeof(*reader));
    pm_init(&reader->format, device, base, type, type == XX_FILE_TYPE_SONY_SLB2 ? "slb2" : "pup");
    if (type != XX_FILE_TYPE_UNKNOWN) {
        char version[4];
        xx_rt_snprintf(version, sizeof(version), "%u", (unsigned)layout.version);
        xx_format_set_version(&reader->format, version);
    }
}

xx_sony_pup *xx_sony_pup_create(xx_io_device *device, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_sony_pup, reader, xx_sony_pup_init, device, base)

void xx_sony_pup_destroy(xx_sony_pup *reader)
{
    if (reader) xx_format_cleanup_extra_parameters(&reader->format);
}

void xx_sony_pup_free(xx_sony_pup *reader)
{
    if (reader) {
        xx_sony_pup_destroy(reader);
        xx_mem_free(reader);
    }
}

bool xx_sony_pup_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    return pm_valid(format, pd);
}

bool xx_sony_pup_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    return pm_handle(format, pd);
}
