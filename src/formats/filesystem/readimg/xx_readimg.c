/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * ReadImg floppy image (HELPER.IMG and the like): a 1 KiB header and a raw
 * FAT image after it.
 *
 *   +0x000  0x1fe bytes 0xff
 *   +0x1fe  "RR"
 *   +0x200  512 bytes of tool data (geometry words), zero padded
 *   +0x400  the FAT boot sector (55 AA at +0x1fe of it) and the rest of the image
 *
 * The FAT reader runs on the image at 0x400; this carrier only renames the
 * type and spans the whole file.
 */
#include "xxfclib/formats/filesystem/readimg/xx_readimg.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/global/xx_global.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/rt/xx_rt.h"
#include <stdio.h>
#include "xxfclib/formats/filesystem/fat/xx_fat.h"
#include "xxfclib/data/xx_data.h"

static int64_t readimg_available(Abstractformat *f)
{
    int64_t n;
    if (!f || !f->device || f->base_address < 0 || (n = xx_io_size(f->device)) < f->base_address) return -1;
    return n - f->base_address;
}
static bool readimg_read(Abstractformat *f, int64_t at, void *p, size_t n)
{
    int64_t left = readimg_available(f);
    size_t capacity = xx_get_file_buffer_size(), done = 0;
    if (at < 0 || left < at || n > (uint64_t)(left - at) || (!p && n) || xx_io_seek64(f->device, f->base_address + at, SEEK_SET) != 0) return false;
    while (done < n) {
        size_t request = n - done < capacity ? n - done : capacity;
        ssize_t got = xx_io_read(f->device, (uint8_t *)p + done, request);
        if (got <= 0 || (size_t)got > request) return false;
        done += (size_t)got;
    }
    return true;
}

#define READIMG_IMAGE 0x400
/* The header and the boot sector of the image at 0x400 agree: 512-byte
 * sectors, the sector count fits the file. */
static bool readimg_header(xx_io_device *d, int64_t base)
{
    Abstractformat f;
    uint8_t h[0x200], boot[0x200];
    int64_t n;
    uint32_t i, sectors;
    xx_mem_zero(&f, sizeof(f));
    f.device = d;
    f.base_address = base;
    n = readimg_available(&f);
    if (n < READIMG_IMAGE + 0x200 || !readimg_read(&f, 0, h, sizeof(h)) || h[0x1fe] != 'R' || h[0x1ff] != 'R') return false;
    for (i = 0; i < 0x1feU; ++i)
        if (h[i] != 0xffU) return false;
    if (!readimg_read(&f, READIMG_IMAGE, boot, sizeof(boot)) || boot[0x1fe] != 0x55U || boot[0x1ff] != 0xaaU || xx_data_get_u16(boot + 11, 2, 0, false) != 512U ||
        !boot[13] || !xx_data_get_u16(boot + 14, 2, 0, false) || !boot[16])
        return false;
    sectors = xx_data_get_u16(boot + 19, 2, 0, false);
    if (!sectors) sectors = xx_data_get_u32(boot + 32, 4, 0, false);
    return sectors && (uint64_t)sectors * 512U <= (uint64_t)(n - READIMG_IMAGE);
}

typedef struct readimg_carrier {
    int64_t size;
    bool (*info)(Abstractformat *, xx_pd_struct *);
    void (*destroy)(Abstractformat *);
} readimg_carrier;
static void readimg_carrier_destroy(Abstractformat *f)
{
    readimg_carrier *c = f ? f->priv : NULL;
    void (*destroy)(Abstractformat *);
    if (!c) return;
    destroy = c->destroy;
    f->priv = NULL;
    xx_mem_free(c);
    if (destroy) destroy(f);
    else xx_format_cleanup_extra_parameters(f);
}
static bool readimg_carrier_info(Abstractformat *f, xx_pd_struct *pd)
{
    readimg_carrier *c = f->priv;
    if (!c || !c->info(f, pd)) return false;
    f->format_size = c->size;
    return true;
}
static int64_t readimg_carrier_size(Abstractformat *f, xx_pd_struct *pd)
{
    if (!f || !f->priv || (!f->base_info_handled && !readimg_carrier_info(f, pd))) return -1;
    f->format_size = ((readimg_carrier *)f->priv)->size;
    return f->format_size;
}
static uint64_t readimg_carrier_records(Abstractformat *f, xx_pd_struct *pd)
{
    return readimg_carrier_size(f, pd) >= 0 ? f->number_of_archive_records : 0;
}
static bool readimg_set_carrier(Abstractformat *f, xx_file_type_t type, int64_t base)
{
    readimg_carrier *c;
    if (!f) return false;
    c = xx_mem_alloc(sizeof(*c));
    if (!c) return false;
    c->size = xx_io_total_size(f->device) - base;
    c->info = f->handle_base_info;
    c->destroy = f->destroy;
    f->priv = c;
    f->file_type = type;
    f->handle_base_info = readimg_carrier_info;
    f->get_format_size = readimg_carrier_size;
    f->get_number_of_archive_records = readimg_carrier_records;
    f->destroy = readimg_carrier_destroy;
    return true;
}

Abstractformat *xx_readimg_create(xx_io_device *d, int64_t base)
{
    bool valid = readimg_header(d, base);
    xx_fat *r;
    if (!valid && d && xx_io_total_size(d) > base) return NULL;
    r = xx_fat_create(d, valid ? base + READIMG_IMAGE : base);
    if (r && !readimg_set_carrier(&r->format, XX_FILE_TYPE_READIMG, base)) {
        xx_fat_free(r);
        r = NULL;
    }
    return (Abstractformat *)r;
}
void xx_readimg_free(Abstractformat *f)
{
    if (f) {
        readimg_carrier_destroy(f);
        xx_mem_free(f);
    }
}

xx_file_type_t xx_readimg_detect(xx_io_device *d, int64_t base)
{
    int64_t cursor;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    if (!d || base < 0 || xx_io_size(d) < base) return type;
    cursor = xx_io_tell(d);
    if (cursor < 0) return type;
    if (readimg_header(d, base)) type = XX_FILE_TYPE_READIMG;
    if (xx_io_seek64(d, cursor, SEEK_SET)) return XX_FILE_TYPE_UNKNOWN;
    return type;
}

#include "../../xx_format_abstract_extractor_adapter.h"
static Abstractformat *xx_readimg_open(xx_io_device *d)
{
    return xx_readimg_create(d, 0);
}
static const xx_file_type_t xx_readimg_types[] = {XX_FILE_TYPE_READIMG};
const xx_format_search_desc xx_readimg_search_desc = {xx_readimg_types, 1, NULL, 0, xx_readimg_open, xx_readimg_free, true};
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(readimg, xx_readimg_search_desc)
