/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Universal Mach-O FAT/FAT64. Table grammar and range checks follow
 * Formats/exec/xmachofat.cpp and Apple's mach-o/fat.h. Slice bytes may be
 * Mach-O objects, archives or other toolchain payloads; they are preserved.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/executable/machofat/xx_machofat.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"
#include <limits.h>

#define XX_MACHOFAT_MAX_ARCHITECTURES 4096U

static bool machofat_magic(const uint8_t *h, bool *wide, bool *big)
{
    uint32_t magic = xx_data_get_u32(h, 4, 0, true);
    if (magic == UINT32_C(0xcafebabe) || magic == UINT32_C(0xcafebabf)) {
        *big = true;
        *wide = magic == UINT32_C(0xcafebabf);
        return true;
    }
    if (magic == UINT32_C(0xbebafeca) || magic == UINT32_C(0xbfbafeca)) {
        *big = false;
        *wide = magic == UINT32_C(0xbfbafeca);
        return true;
    }
    return false;
}

static const char *machofat_arch(uint32_t cpu)
{
    switch (cpu) {
        case 7U: return "i386";
        case UINT32_C(0x01000007): return "x86_64";
        case 12U: return "arm";
        case UINT32_C(0x0100000c): return "arm64";
        case UINT32_C(0x0200000c): return "arm64_32";
        case 18U: return "ppc";
        case UINT32_C(0x01000012): return "ppc64";
        case 6U: return "m68k";
        case 14U: return "sparc";
        default: return "cpu";
    }
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t header[8], entry[32];
    bool wide, big;
    uint32_t count, i, stride;
    uint64_t table_end, end;
    int64_t available = pm_available(f);
    if (available < 8 || !pm_read(f, 0, header, sizeof(header)) || !machofat_magic(header, &wide, &big)) return false;
    count = xx_data_get_u32(header + 4, 4, 0, big);
    stride = wide ? 32U : 20U;
    table_end = 8U + (uint64_t)count * stride;
    if (!count || count > XX_MACHOFAT_MAX_ARCHITECTURES || table_end > (uint64_t)available) return false;
    end = table_end;
    for (i = 0; i < count; ++i) {
        uint32_t cpu, subtype, align;
        uint64_t offset, size, mask;
        char name[80];
        if (xx_pd_is_stopped(pd) || !pm_read(f, 8 + (int64_t)i * stride, entry, stride)) return false;
        cpu = xx_data_get_u32(entry, 4, 0, big);
        subtype = xx_data_get_u32(entry + 4, 4, 0, big);
        offset = wide ? xx_data_get_u64(entry + 8, 8, 0, big) : xx_data_get_u32(entry + 8, 4, 0, big);
        size = wide ? xx_data_get_u64(entry + 16, 8, 0, big) : xx_data_get_u32(entry + 12, 4, 0, big);
        align = xx_data_get_u32(entry + (wide ? 24 : 16), 4, 0, big);
        if (!cpu || !size || align > 63U || (wide && xx_data_get_u32(entry + 28, 4, 0, big))) return false;
        mask = align ? (UINT64_C(1) << align) - 1U : 0U;
        if (offset < table_end || (offset & mask) || offset > (uint64_t)available || size > (uint64_t)available - offset) {
            return false;
        }
        xx_rt_snprintf(name, sizeof(name), "%s-%08x-%08x.bin", machofat_arch(cpu), (unsigned)cpu, (unsigned)subtype);
        if (!pm_add(f, s, name, (int64_t)offset, (int64_t)size)) return false;
        if (offset + size > end) end = offset + size;
    }
    f->endian = big ? XX_ENDIAN_BIG : XX_ENDIAN_LITTLE;
    s->size = (int64_t)end;
    return !xx_pd_is_stopped(pd);
}

void xx_machofat_init(xx_machofat *reader, xx_io_device *device, int64_t base)
{
    if (!reader) return;
    xx_mem_zero(reader, sizeof(*reader));
    pm_init(&reader->format, device, base, XX_FILE_TYPE_MACHOFAT, "fat");
    reader->format.check_is_valid = xx_machofat_check_is_valid;
    reader->format.handle_base_info = xx_machofat_handle_base_info;
    reader->format.os = XX_OS_MACOS;
    xx_format_set_mime_type(&reader->format, "application/x-mach-binary");
}
xx_machofat *xx_machofat_create(xx_io_device *device, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_machofat, reader, xx_machofat_init, device, base)
void xx_machofat_destroy(xx_machofat *reader)
{
    if (reader) xx_format_cleanup_extra_parameters(&reader->format);
}
void xx_machofat_free(xx_machofat *reader)
{
    if (reader) {
        xx_machofat_destroy(reader);
        xx_mem_free(reader);
    }
}
bool xx_machofat_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    int64_t saved;
    bool valid;
    if (!f || !f->device || (saved = xx_io_tell(f->device)) < 0) return false;
    valid = pm_valid(f, pd);
    return xx_io_seek64(f->device, saved, SEEK_SET) == 0 && valid;
}
bool xx_machofat_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    int64_t saved;
    bool valid;
    if (!f || !f->device || (saved = xx_io_tell(f->device)) < 0) return false;
    valid = pm_handle(f, pd);
    if (xx_io_seek64(f->device, saved, SEEK_SET) != 0) {
        f->is_valid = false;
        return false;
    }
    return valid;
}

/* BEGIN MACHOFAT CORE IMPLEMENTATION */
/* Public typed accessors intentionally expose complete metadata rows even
 * when a slice's payload is damaged. Opening a slice remains strict. */
static bool machofat_core_read(Abstractformat *self, uint64_t offset, void *bytes, size_t count)
{
    int64_t total, available;
    if (!self || !self->device || self->base_address < 0 || (!bytes && count)) return false;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return false;
    available = total - self->base_address;
    if (offset > (uint64_t)available || count > (uint64_t)available - offset) return false;
    return xx_io_read_at(self->device, self->base_address + (int64_t)offset, bytes, count);
}

bool xx_machofat_get_header(Abstractformat *self, xx_machofat_header *header, xx_pd_struct *pd)
{
    uint8_t bytes[8];
    xx_machofat_header result;
    if (!header || !self || !self->device || xx_pd_is_stopped(pd) || !machofat_core_read(self, 0, bytes, sizeof(bytes))) return false;
    xx_mem_zero(&result, sizeof(result));
    if (!machofat_magic(bytes, &result.is_64, &result.big_endian)) return false;
    result.magic = result.is_64 ? UINT32_C(0xcafebabf) : UINT32_C(0xcafebabe);
    result.nfat_arch = xx_data_get_u32(bytes + 4, 4, 0, result.big_endian);
    if (!result.nfat_arch || result.nfat_arch > XX_MACHOFAT_MAX_ARCHITECTURES) return false;
    *header = result;
    return true;
}

bool xx_machofat_get_arch(Abstractformat *self, uint32_t index, xx_machofat_arch *arch, xx_pd_struct *pd)
{
    xx_machofat_header header;
    xx_machofat_arch result;
    uint8_t bytes[32];
    uint32_t stride;
    if (!arch || !xx_machofat_get_header(self, &header, pd) || index >= header.nfat_arch) return false;
    stride = header.is_64 ? 32U : 20U;
    if (!machofat_core_read(self, 8 + (int64_t)index * stride, bytes, stride)) return false;
    xx_mem_zero(&result, sizeof(result));
    result.index = index; result.is_64 = header.is_64;
    result.cpu_type = xx_data_get_u32(bytes, 4, 0, header.big_endian);
    result.cpu_subtype = xx_data_get_u32(bytes + 4, 4, 0, header.big_endian);
    result.offset = header.is_64 ? xx_data_get_u64(bytes + 8, 8, 0, header.big_endian) : xx_data_get_u32(bytes + 8, 4, 0, header.big_endian);
    result.size = header.is_64 ? xx_data_get_u64(bytes + 16, 8, 0, header.big_endian) : xx_data_get_u32(bytes + 12, 4, 0, header.big_endian);
    result.align = xx_data_get_u32(bytes + (header.is_64 ? 24 : 16), 4, 0, header.big_endian);
    if (header.is_64) result.reserved = xx_data_get_u32(bytes + 28, 4, 0, header.big_endian);
    *arch = result;
    return true;
}

xx_macho *xx_machofat_open_slice(Abstractformat *self, uint32_t index, xx_io_device **slice_device, xx_pd_struct *pd)
{
    xx_machofat_header header;
    xx_machofat_arch arch;
    xx_io_device *device;
    xx_macho *reader;
    int64_t available, saved;
    uint64_t table_end, mask;
    bool valid;
    if (!slice_device) return NULL;
    *slice_device = NULL;
    if (!xx_machofat_get_header(self, &header, pd) || !xx_machofat_get_arch(self, index, &arch, pd)) return NULL;
    available = pm_available(self); table_end = 8U + (uint64_t)header.nfat_arch * (header.is_64 ? 32U : 20U);
    if (available < 0 || !arch.size || arch.align > 63U || arch.reserved || arch.offset < table_end ||
        arch.offset > (uint64_t)available || arch.size > (uint64_t)available - arch.offset) return NULL;
    mask = arch.align ? (UINT64_C(1) << arch.align) - 1U : 0U;
    if ((arch.offset & mask) || (saved = xx_io_tell(self->device)) < 0) return NULL;
    device = xx_io_sub_open_ro(self->device, self->base_address + (int64_t)arch.offset, (int64_t)arch.size);
    if (!device) return NULL;
    reader = xx_macho_create(device, 0);
    valid = reader && xx_macho_handle_base_info(&reader->format, pd);
    if (xx_io_seek64(self->device, saved, SEEK_SET) != 0) valid = false;
    if (!valid) { xx_macho_free(reader); xx_io_close(device); return NULL; }
    *slice_device = device;
    return reader;
}

static bool machofat_known_cpu(uint32_t cpu)
{
    if ((cpu & UINT32_C(0xfc000000)) != 0) return false;
    switch (cpu & UINT32_C(0x00ffffff)) {
        case 1: case 6: case 7: case 8: case 10: case 11: case 12:
        case 13: case 14: case 15: case 16: case 18: return true;
        default: return false;
    }
}

xx_file_type_t xx_machofat_detect(xx_io_device *device, int64_t base)
{
    xx_machofat reader;
    xx_machofat_header header;
    uint8_t bytes[32];
    uint32_t index, stride;
    int64_t available;
    uint64_t table_end;
    bool valid = false;
    xx_machofat_init(&reader, device, base);
    /* Strict-valid containers retain their previous acceptance, including
     * unknown CPUs and non-Mach-O toolchain payloads. */
    if (xx_machofat_check_is_valid(&reader.format, NULL)) { valid = true; goto done; }
    if (!xx_machofat_get_header(&reader.format, &header, NULL)) goto done;
    available = pm_available(&reader.format); stride = header.is_64 ? 32U : 20U;
    table_end = 8U + (uint64_t)header.nfat_arch * stride;
    /* A complete small header survives an architecture-table cut. The
     * count bound on ambiguous big-endian FAT32 excludes Java major versions
     * (45 and later), which share CAFEBABE. Once a CPU is available, require
     * the stronger architecture/geometry checks below. */
    if (available < 12) { valid = header.is_64 || !header.big_endian || header.nfat_arch <= 32U; goto done; }
    if (!machofat_core_read(&reader.format, 8, bytes, 4) || !machofat_known_cpu(xx_data_get_u32(bytes,4,0,header.big_endian))) goto done;
    for (index = 0; index < header.nfat_arch; ++index) {
        uint64_t position = 8U + (uint64_t)index * stride;
        xx_machofat_arch arch;
        uint64_t mask;
        if (position + stride > (uint64_t)available) {
            if (position + 4U <= (uint64_t)available && (!machofat_core_read(&reader.format,(int64_t)position,bytes,4) ||
                !machofat_known_cpu(xx_data_get_u32(bytes,4,0,header.big_endian)))) goto done;
            valid = true; goto done;
        }
        if (!xx_machofat_get_arch(&reader.format,index,&arch,NULL) || !machofat_known_cpu(arch.cpu_type) || !arch.size || arch.align > 63U ||
            arch.reserved || arch.offset < table_end || arch.offset > INT64_MAX || arch.size > (uint64_t)INT64_MAX - arch.offset) goto done;
        mask = arch.align ? (UINT64_C(1) << arch.align) - 1U : 0U;
        if (arch.offset & mask) goto done;
        if (index == 0 && arch.offset <= (uint64_t)available && (uint64_t)available - arch.offset >= 4U) {
            uint32_t magic;
            if (!machofat_core_read(&reader.format,(int64_t)arch.offset,bytes,4)) goto done;
            magic = xx_data_get_u32(bytes,4,0,false);
            if (magic != XX_MACHO_MAGIC_32 && magic != XX_MACHO_MAGIC_64 && magic != XX_MACHO_CIGAM_32 && magic != XX_MACHO_CIGAM_64 &&
                xx_rt_memcmp(bytes,"!<ar",4) != 0) goto done;
        }
    }
    valid = true;
done:
    xx_machofat_destroy(&reader);
    return valid ? XX_FILE_TYPE_MACHOFAT : XX_FILE_TYPE_UNKNOWN;
}
