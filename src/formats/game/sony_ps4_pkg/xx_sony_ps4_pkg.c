/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Primary metadata entries in PlayStation 4 CNT and PlayStation 5 FIH/CNT.
 * https://www.psdevwiki.com/ps4/PKG_files
 * https://github.com/SvenGDK/LibProsperoPKG/blob/main/docs/ps5-pkg-format.md
 * Entries are copied as stored.
 */
#include "xxfclib/formats/game/sony_ps4_pkg/xx_sony_ps4_pkg.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"

#define SONY_PS4_PKG_HEADER_SIZE 0x1000U
#define SONY_PS5_CNT_HEADER_SIZE 0x5a0U
#define SONY_PS5_FIH_HEADER_SIZE 0x10000U
#define SONY_PS4_PKG_ENTRY_SIZE 0x20U
#define SONY_PS4_PKG_NAME_TABLE 0x200U
#define SONY_PS4_PKG_ENCRYPTED 0x80000000U

typedef struct sony_ps4_pkg_layout {
    uint64_t origin, body, body_end, table, size;
    uint32_t count;
    xx_file_type_t type;
} sony_ps4_pkg_layout;

typedef struct sony_ps4_pkg_entry {
    uint32_t id, name_offset, flags, offset, size;
} sony_ps4_pkg_entry;

static bool sony_ps4_pkg_span(uint64_t at, uint64_t size, uint64_t end)
{
    return at <= end && size <= end - at;
}

static bool sony_ps4_pkg_read_layout(Abstractformat *f, sony_ps4_pkg_layout *layout)
{
    uint8_t header[0x4c0];
    int64_t available = pm_available(f);
    uint64_t body_size, pfs, pfs_size, cnt_size, cnt_offset;
    bool fih;
    if (available < SONY_PS5_CNT_HEADER_SIZE || !pm_read(f, 0, header, sizeof(header))) return false;
    fih = xx_data_get_be32(header) == 0x7f464948U;
    layout->origin = 0;
    if (fih) {
        /* FIH is little-endian. The CNT's own body offset and size are
         * relative to the CNT and its PFS locator is relative to the FIH. */
        pfs = xx_data_get_u64(header + 0x10U, 8U, 0, false);
        pfs_size = xx_data_get_u64(header + 0x18U, 8U, 0, false);
        layout->origin = xx_data_get_u64(header + 0x58U, 8U, 0, false);
        if (pfs != SONY_PS5_FIH_HEADER_SIZE || !pfs_size || !sony_ps4_pkg_span(pfs, pfs_size, layout->origin) ||
            !sony_ps4_pkg_span(layout->origin, SONY_PS5_CNT_HEADER_SIZE, (uint64_t)available) ||
            !pm_read(f, (int64_t)layout->origin, header, sizeof(header))) return false;
    }
    if (xx_data_get_be32(header) != 0x7f434e54U) return false;
    layout->type = fih || xx_data_get_be32(header + 4U) == 0x00020001U ? XX_FILE_TYPE_SONY_PS5_PKG : XX_FILE_TYPE_SONY_PS4_PKG;
    cnt_size = (uint64_t)available - layout->origin;

    layout->count = xx_data_get_be32(header + 0x10U);
    layout->table = xx_data_get_be32(header + 0x18U);
    layout->body = xx_data_get_u64(header + 0x20U, 8U, 0, true);
    body_size = xx_data_get_u64(header + 0x28U, 8U, 0, true);
    if (!layout->count || layout->count != xx_data_get_be16(header + 0x16U) ||
        layout->body < (layout->type == XX_FILE_TYPE_SONY_PS5_PKG ? SONY_PS5_CNT_HEADER_SIZE : SONY_PS4_PKG_HEADER_SIZE) ||
        layout->table < layout->body || !sony_ps4_pkg_span(layout->body, body_size, cnt_size)) return false;
    layout->body_end = layout->body + body_size;
    if (!sony_ps4_pkg_span(layout->table, (uint64_t)layout->count * SONY_PS4_PKG_ENTRY_SIZE, layout->body_end)) return false;

    if (layout->type == XX_FILE_TYPE_SONY_PS5_PKG) {
        cnt_offset = xx_data_get_u64(header + 0x4b0U, 8U, 0, true);
        cnt_size = xx_data_get_u64(header + 0x4b8U, 8U, 0, true);
        if ((fih && cnt_offset && cnt_offset != layout->origin) || (cnt_size && cnt_size != layout->body_end)) return false;
        layout->size = layout->origin + layout->body_end;
        return true;
    }

    pfs = xx_data_get_u64(header + 0x410U, 8U, 0, true);
    pfs_size = xx_data_get_u64(header + 0x418U, 8U, 0, true);
    layout->size = xx_data_get_u64(header + 0x430U, 8U, 0, true);
    if (pfs_size && !sony_ps4_pkg_span(pfs, pfs_size, (uint64_t)available)) return false;
    /* Packages without an external filesystem can leave the total field zero. */
    if (!layout->size) {
        layout->size = layout->body_end;
        if (pfs_size && pfs + pfs_size > layout->size) layout->size = pfs + pfs_size;
    }
    return layout->size <= (uint64_t)available && layout->body_end <= layout->size &&
           (!pfs_size || sony_ps4_pkg_span(pfs, pfs_size, layout->size));
}

static bool sony_ps4_pkg_read_entry(Abstractformat *f, const sony_ps4_pkg_layout *layout, uint32_t index, sony_ps4_pkg_entry *entry)
{
    uint8_t raw[SONY_PS4_PKG_ENTRY_SIZE];
    int64_t at = (int64_t)(layout->origin + layout->table + (uint64_t)index * SONY_PS4_PKG_ENTRY_SIZE);
    if (!pm_read(f, at, raw, sizeof(raw))) return false;
    entry->id = xx_data_get_be32(raw);
    entry->name_offset = xx_data_get_be32(raw + 4U);
    entry->flags = xx_data_get_be32(raw + 8U);
    entry->offset = xx_data_get_be32(raw + 0x10U);
    entry->size = xx_data_get_be32(raw + 0x14U);
    if (!entry->size && !entry->offset) return true;
    /* The METAS record legitimately describes the entry table itself. */
    return entry->offset >= layout->body && sony_ps4_pkg_span(entry->offset, entry->size, layout->body_end);
}

static const char *sony_ps4_pkg_known_name(uint32_t id)
{
    switch (id) {
        case 0x001: return "digest_table.bin";
        case 0x010: return "entry_keys.bin";
        case 0x020: return "image_key.bin";
        case 0x080: return "general_digests.bin";
        case 0x100: return "metas.bin";
        case 0x200: return "entry_names.bin";
        case 0x400: return "license.dat";
        case 0x401: return "license.info";
        case 0x402: return "nptitle.dat";
        case 0x403: return "npbind.dat";
        case 0x404: return "selfinfo.dat";
        case 0x406: return "imageinfo.dat";
        case 0x409: return "psreserved.dat";
        case 0x1000: return "param.sfo";
        case 0x1001: return "playgo-chunk.dat";
        case 0x1002: return "playgo-chunk.sha";
        case 0x1003: return "playgo-manifest.xml";
        case 0x1004: return "pronunciation.xml";
        case 0x1005: return "pronunciation.sig";
        case 0x1200: return "icon0.png";
        case 0x1220: return "pic0.png";
        case 0x1240: return "snd0.at9";
        case 0x2000: return "param.json";
        default: return NULL;
    }
}

static bool sony_ps4_pkg_read_name(Abstractformat *f, uint64_t origin, const sony_ps4_pkg_entry *names, uint32_t offset, char *out, size_t capacity)
{
    size_t i, size;
    if (!offset || offset >= names->size || (names->flags & SONY_PS4_PKG_ENCRYPTED)) return false;
    size = names->size - offset;
    if (size > capacity) size = capacity;
    if (!pm_read(f, (int64_t)(origin + names->offset + offset), out, size)) return false;
    for (i = 0; i < size; ++i) {
        unsigned char c = (unsigned char)out[i];
        if (!c) return i != 0;
        if (c < 0x20U || c >= 0x7fU) break;
    }
    return false;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    sony_ps4_pkg_layout layout;
    sony_ps4_pkg_entry entry, names = {0};
    uint32_t i;
    if (!sony_ps4_pkg_read_layout(f, &layout)) return false;
    f->file_type = layout.type;
    for (i = 0; i < layout.count; ++i) {
        if ((pd && xx_pd_is_stopped(pd)) || !sony_ps4_pkg_read_entry(f, &layout, i, &entry)) return false;
        if (entry.id == SONY_PS4_PKG_NAME_TABLE) {
            names = entry;
            break;
        }
    }

    for (i = 0; i < layout.count; ++i) {
        char label[80], filename[72];
        const char *name;
        bool encrypted;
        if ((pd && xx_pd_is_stopped(pd)) || !sony_ps4_pkg_read_entry(f, &layout, i, &entry)) return false;
        name = sony_ps4_pkg_known_name(entry.id);
        encrypted = (entry.flags & SONY_PS4_PKG_ENCRYPTED) != 0;
        if (!name && sony_ps4_pkg_read_name(f, layout.origin, &names, entry.name_offset, filename, sizeof(filename))) name = filename;
        if (name) xx_rt_snprintf(label, sizeof(label), "%s%s", name, encrypted ? ".enc" : "");
        else xx_rt_snprintf(label, sizeof(label), "entry-%08x.%s", (unsigned)entry.id, encrypted ? "enc" : "bin");
        if (!pm_add(f, s, label, (int64_t)(layout.origin + entry.offset), (int64_t)entry.size)) return false;
    }
    s->size = (int64_t)layout.size;
    return true;
}

void xx_sony_ps4_pkg_init(xx_sony_ps4_pkg *reader, xx_io_device *device, int64_t base)
XX_PAYLOAD_INIT_BODY(reader, device, base, XX_FILE_TYPE_SONY_PS4_PKG, "pkg")

xx_sony_ps4_pkg *xx_sony_ps4_pkg_create(xx_io_device *device, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_sony_ps4_pkg, reader, xx_sony_ps4_pkg_init, device, base)

void xx_sony_ps4_pkg_destroy(xx_sony_ps4_pkg *reader)
{
    if (reader) xx_format_cleanup_extra_parameters(&reader->format);
}

void xx_sony_ps4_pkg_free(xx_sony_ps4_pkg *reader)
{
    if (reader) {
        xx_sony_ps4_pkg_destroy(reader);
        xx_mem_free(reader);
    }
}

bool xx_sony_ps4_pkg_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    return pm_valid(format, pd);
}

bool xx_sony_ps4_pkg_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    return pm_handle(format, pd);
}
