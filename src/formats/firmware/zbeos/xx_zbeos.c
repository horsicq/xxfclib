/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * zbeos - the BeOS boot diskette.
 *
 *   0x00000  boot sector and loader code, signature EB 73 90 F8 "sdfS" B8 01 DE BE
 *   .......  gzip members with a stored name, back to back, in the first
 *            128 KiB: "beos" (x86 code) and "images" on the known diskettes;
 *            zero filled up to 0x20000
 *   0x20000  one gzip member without a name: the boot file set, a tar archive
 *            (beos/system/kernel_intel ...) of the size of the diskette;
 *            zero filled to the end
 *
 * Members: the tar archive first (0000-beos-boot-image.img; the file is
 * rejected without it), then every gzip member of the loader area whose
 * CRC-32 and length trailer agree with the inflated bytes (0001-beos,
 * 0002-images). The loader has no table of them, so the area is searched for
 * the gzip signature; the trailer check is what makes a hit a member.
 */
#include "xxfclib/formats/firmware/zbeos/xx_zbeos.h"
#include "../../xx_bounded_deflate_members.h"
#include "../../xx_format_abstract_extractor_adapter.h"
#include "xxfclib/algo/crc/xx_crc.h"

#define ZBEOS_SIGNATURE_SIZE 12U
#define ZBEOS_IMAGE_OFFSET 131072U
#define ZBEOS_GZIP_HEADER_SIZE 10U
#define ZBEOS_GZIP_TRAILER_SIZE 8U
/* Bounds for the optional loader members: a member inflates to at most this
 * (and to at most what the memory budget has left), and a file of nothing but
 * signatures costs at most this many inflate attempts. */
#define ZBEOS_LOADER_MEMBER_LIMIT (16U * 1024U * 1024U)
#define ZBEOS_LOADER_MAX_MEMBERS 16U
#define ZBEOS_LOADER_MAX_ATTEMPTS 32U
#define ZBEOS_LOADER_UNNAMED "gzip-member.bin"

/* Size of the gzip header at area[at], 0 if there is none. The stored file
 * name (FNAME), when present, is copied to name. */
static size_t zbeos_gzip_header(const uint8_t *area, size_t size, size_t at, char *name, size_t name_capacity)
{
    size_t position, length = 0U;
    uint8_t flags;
    name[0] = '\0';
    if (size < ZBEOS_GZIP_HEADER_SIZE + ZBEOS_GZIP_TRAILER_SIZE || at > size - (ZBEOS_GZIP_HEADER_SIZE + ZBEOS_GZIP_TRAILER_SIZE) || area[at] != 31U ||
        area[at + 1U] != 139U || area[at + 2U] != 8U)
        return 0U;
    flags = area[at + 3U];
    if (flags & 0xE0U) return 0U; /* reserved bits */
    position = at + ZBEOS_GZIP_HEADER_SIZE;
    if (flags & 4U) { /* FEXTRA */
        size_t extra;
        if (size - position < 2U) return 0U;
        extra = bdm_u16(area + position);
        position += 2U;
        if (size - position < extra) return 0U;
        position += extra;
    }
    if (flags & 8U) { /* FNAME */
        while (position < size && area[position]) {
            if (length + 1U < name_capacity) name[length++] = (char)area[position];
            ++position;
        }
        if (position >= size) return 0U;
        ++position;
        name[length] = '\0';
    }
    if (flags & 16U) { /* FCOMMENT */
        while (position < size && area[position]) ++position;
        if (position >= size) return 0U;
        ++position;
    }
    if (flags & 2U) { /* FHCRC */
        if (size - position < 2U) return 0U;
        position += 2U;
    }
    return position - at;
}

/* Bytes the member list holds: its vector and every member kept in memory. */
static uint64_t zbeos_resident(const pm_stream *s)
{
    uint64_t used = (uint64_t)s->capacity * sizeof(pm_member);
    size_t i;
    for (i = 0; i < s->count; ++i)
        if (s->items[i].memory) used += (uint64_t)s->items[i].size;
    return used;
}

/* Bytes the next add needs on top of the member vector while it grows:
 * pm_add doubles the vector (from 8) with a realloc, during which the old and
 * the new vector are both held, so a growth costs the new vector in full. */
static uint64_t zbeos_next_growth(const pm_stream *s)
{
    return s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity * 2U : 8U) * sizeof(pm_member) : 0U;
}

/* The gzip members of the loader area. They are optional: a signature that
 * does not inflate to bytes matching its own trailer is skipped, and the scan
 * ends when the memory budget has no room for the next one or it cannot be
 * kept. Everything held while a candidate inflates comes out of the budget:
 * the members so far (the boot image), the scan area and the decoder's
 * 512 KiB; the inflate output is capped at half of what is left (see below),
 * and at 16 MiB.
 * false only on a stop, a read error or an allocation failure of the area. */
static bool zbeos_loader_members(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t *area;
    size_t at = ZBEOS_SIGNATURE_SIZE, attempts = 0U, members = 0U;
    const uint64_t budget = bdm_budget(f);
    bool result = true;
    if (budget <= 524288U + (uint64_t)ZBEOS_IMAGE_OFFSET + zbeos_resident(s)) return true;
    area = (uint8_t *)xx_mem_alloc(ZBEOS_IMAGE_OFFSET);
    if (!area) return false;
    if (!pm_read(f, 0, area, ZBEOS_IMAGE_OFFSET)) {
        xx_mem_free(area);
        return false;
    }
    while (at <= ZBEOS_IMAGE_OFFSET - (ZBEOS_GZIP_HEADER_SIZE + ZBEOS_GZIP_TRAILER_SIZE) && attempts < ZBEOS_LOADER_MAX_ATTEMPTS && members < ZBEOS_LOADER_MAX_MEMBERS) {
        char name[64];
        size_t header = zbeos_gzip_header(area, ZBEOS_IMAGE_OFFSET, at, name, sizeof(name));
        size_t data, room;
        bdm_buffer b = {0};
        int64_t used = 0;
        uint64_t held, cap;
        bool accepted = false;
        if (!header) {
            ++at;
            continue;
        }
        if (pd && xx_pd_is_stopped(pd)) {
            result = false;
            break;
        }
        ++attempts;
        held = zbeos_resident(s) + ZBEOS_IMAGE_OFFSET;
        if (held >= budget - 524288U) break; /* no budget left for optional members */
        /* Half of what is left: the output vector grows by doubling, so while
         * it is reallocated it holds up to twice its limit; keeping a member
         * needs its vector and its copy at once, which is no more than that. */
        cap = (budget - 524288U - held) / 2U;
        if (cap > ZBEOS_LOADER_MEMBER_LIMIT) cap = ZBEOS_LOADER_MEMBER_LIMIT;
        if (cap == 0U) break;
        data = at + header;
        room = ZBEOS_IMAGE_OFFSET - data;
        /* The stream and its trailer have to end inside the loader area. The
         * reserve leaves the inflate exactly `cap` bytes of output. */
        if (room > ZBEOS_GZIP_TRAILER_SIZE &&
            bdm_inflate_reserved(f, (int64_t)data, (int64_t)(room - ZBEOS_GZIP_TRAILER_SIZE), false, &b, &used, pd, budget - 524288U - cap) && used > 0 &&
            b.size != 0U && (uint64_t)used <= (uint64_t)(room - ZBEOS_GZIP_TRAILER_SIZE) && bdm_u32(area + data + (size_t)used + 4U) == (uint32_t)b.size &&
            bdm_u32(area + data + (size_t)used) == xx_crc32(XX_CRC_TYPE_CRC32, b.data, b.size)) {
            /* Keeping it costs its copy and the vector growth of this add,
             * while the inflate buffer and the area are still held. A member
             * that does not fit, or cannot be kept, is skipped and the scan
             * ends; the members found so far stay. */
            if (!bdm_room(f, s, (uint64_t)b.capacity + b.size + zbeos_next_growth(s) + ZBEOS_IMAGE_OFFSET) ||
                !bdm_add_memory(f, s, name[0] ? name : ZBEOS_LOADER_UNNAMED, b.data, b.size)) {
                xx_mem_free(b.data);
                break;
            }
            s->items[s->count - 1U].offset = f->base_address + (int64_t)at;
            s->items[s->count - 1U].packed_size = (int64_t)(header + (size_t)used + ZBEOS_GZIP_TRAILER_SIZE);
            s->items[s->count - 1U].compression_method = 8;
            accepted = true;
            ++members;
        }
        xx_mem_free(b.data);
        if (pd && xx_pd_is_stopped(pd)) {
            result = false;
            break;
        }
        at += accepted ? header + (size_t)used + ZBEOS_GZIP_TRAILER_SIZE : 1U;
    }
    xx_mem_free(area);
    return result;
}

static bool zbeos_gzip_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[12], tail[8];
    bdm_buffer b = {0};
    int64_t size = pm_available(f), used = 0;
    bool result = false;
    if (size <= 131082 || !pm_read(f, 0, h, 12) || xx_mem_compare(h, "\xebs\x90\xf8sdfS\xb8\1\xde\xbe", 12) || !pm_read(f, 131072, h, 10) || h[0] != 31 || h[1] != 139 ||
        h[2] != 8 || h[3] != 0 || !bdm_inflate(f, 131082, size - 131082, false, &b, &used, pd) || !pm_read(f, 131082 + used, tail, 8) ||
        bdm_u32(tail + 4) != (uint32_t)b.size || bdm_u32(tail) != xx_crc32(XX_CRC_TYPE_CRC32, b.data, b.size) ||
        !bdm_room(f, s, (uint64_t)b.capacity + b.size + sizeof(pm_member) * 8U) || !bdm_add_memory(f, s, "beos-boot-image.img", b.data, b.size))
        goto done;
    s->items[0].packed_size = used + 18;
    s->items[0].compression_method = 8;
    s->size = size;
    xx_mem_free(b.data);
    b.data = NULL;
    result = zbeos_loader_members(f, s, pd);
done:
    xx_mem_free(b.data);
    return result;
}

static bool pm_parse(Abstractformat *format, pm_stream *members, xx_pd_struct *pd)
{
    if ((pd && xx_pd_is_stopped(pd)) || format->file_type != XX_FILE_TYPE_ZBEOS) return false;
    return zbeos_gzip_parse(format, members, pd);
}

Abstractformat *xx_zbeos_create(xx_io_device *device, int64_t base)
{
    Abstractformat *format = (Abstractformat *)xx_mem_alloc(sizeof(*format));
    if (format) pm_init(format, device, base, XX_FILE_TYPE_ZBEOS, "img");
    return format;
}
void xx_zbeos_free(Abstractformat *format)
{
    if (format) {
        xx_format_destroy(format);
        xx_mem_free(format);
    }
}

/* Detection keeps the inexpensive signature rule; the reader validates the grammar. */
xx_file_type_t xx_zbeos_detect(xx_io_device *device, int64_t base)
{
    uint8_t signature[12];
    int64_t saved, total;
    xx_file_type_t result = XX_FILE_TYPE_UNKNOWN;
    if (!device || base < 0 || (total = xx_io_size(device)) < base || total - base < 12) return result;
    saved = xx_io_tell(device);
    if (xx_io_read_at(device, base, signature, sizeof(signature)) && !xx_mem_compare(signature, "\xebs\x90\xf8sdfS\xb8\1\xde\xbe", sizeof(signature)))
        result = XX_FILE_TYPE_ZBEOS;
    if (saved >= 0 && xx_io_seek64(device, saved, SEEK_SET)) return XX_FILE_TYPE_UNKNOWN;
    return result;
}

static Abstractformat *zbeos_open(xx_io_device *device)
{
    return xx_zbeos_create(device, 0);
}
static const xx_file_type_t zbeos_types[] = {XX_FILE_TYPE_ZBEOS};
const xx_format_search_desc xx_zbeos_search_desc = {zbeos_types, 1, NULL, 0, zbeos_open, xx_zbeos_free, true};
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(zbeos, xx_zbeos_search_desc)
