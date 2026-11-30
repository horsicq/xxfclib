/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * FASoft Auto Extractor (installers of FASoft audio plug-ins, ~1999-2001).
 *
 * An MSVC 6 stub whose whole PE overlay is ONE zlib stream (78 9C ...),
 * ending exactly at EOF. The stream decodes to
 *
 *   prefix   "[TagInfo]\r\n..." INI text (newer builds), or a launcher EXE
 *            ("MZ", the build titled only "Auto extractor")
 *   cab 1..n InstallShield 5 cabinets, each starting "ISc(" 04 00 00 01
 *
 * There is no directory: the stub hands the decoded image to its own
 * extractor. The cabinets are found by their header ("ISc(", version
 * 0x01000004, volume info 0, a cabinet descriptor that starts after the
 * 20-byte header and ends inside the cabinet's extent); the extent of a
 * cabinet runs to the next such header or to the end of the image. All 23
 * corpus samples hold exactly three cabinets. Members are stored slices of
 * the decoded image (the cabinets are left for the InstallShield 5 reader).
 *
 * Integrity: complete zlib stream, exact consumption to EOF, Adler-32.
 */
#include "xxfclib/formats/installer/fasoft_auto_extractor/xx_fasoft_auto_extractor.h"
#include "../../xx_payload_members.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/data/xx_data.h"

#define FAE_OVERLAY_CAP (UINT64_C(256) * 1024 * 1024)
#define FAE_MAX_CABS 64U

typedef struct fae_image {
    uint32_t refs;
    uint8_t *data;
    size_t size;
} fae_image;

typedef struct fae_sink {
    uint8_t *p;
    size_t n, cap, limit;
} fae_sink;

static uint32_t fae_u32(const uint8_t *p)
{
    return xx_data_get_u32(p, 4, 0, false);
}

static bool fae_stop(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}

static uint64_t fae_limit(Abstractformat *f)
{
    const xx_var *v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    return v ? xx_var_get_u64(v) : UINT64_C(256) * 1024 * 1024;
}

static ssize_t fae_write(xx_io_device *d, const void *p, size_t n)
{
    fae_sink *s = (fae_sink *)d->priv;
    if (n > s->limit - s->n) return -1;
    if (s->n + n > s->cap) {
        size_t cap = s->cap ? s->cap : (size_t)1 << 20;
        uint8_t *next;
        while (cap < s->n + n) cap = cap > s->limit / 2U ? s->limit : cap * 2U;
        next = (uint8_t *)xx_mem_realloc(s->p, cap);
        if (!next) return -1;
        s->p = next;
        s->cap = cap;
    }
    if (n) xx_rt_memcpy(s->p + s->n, p, n);
    s->n += n;
    return (ssize_t)n;
}

typedef struct fae_slice {
    fae_image *image;
    size_t at; /* offset of the member in the decoded image */
} fae_slice;

static void fae_image_release(void *p)
{
    fae_image *image = (fae_image *)p;
    if (image && --image->refs == 0U) {
        xx_mem_free(image->data);
        xx_mem_free(image);
    }
}

static void fae_slice_free(void *p)
{
    fae_slice *slice = (fae_slice *)p;
    if (slice) {
        fae_image_release(slice->image);
        xx_mem_free(slice);
    }
}

static bool fae_read_range(Abstractformat *f, pm_member *m, uint64_t at, void *out, size_t n, xx_pd_struct *pd)
{
    fae_slice *slice = (fae_slice *)m->context;
    (void)f;
    if (!slice || !slice->image || fae_stop(pd) || at > (uint64_t)m->size || n > (uint64_t)m->size - at ||
        (uint64_t)slice->at + (uint64_t)m->size > slice->image->size)
        return false;
    if (n && out) xx_rt_memcpy(out, slice->image->data + slice->at + at, n);
    return true;
}

/* PE overlay start = the furthest raw section end (and SizeOfHeaders). */
static bool fae_overlay(Abstractformat *f, int64_t *overlay)
{
    uint8_t h[64];
    uint32_t pe, i, sections, optional;
    uint64_t table, available = (uint64_t)pm_available(f), maximum;
    if (!pm_read(f, 0, h, sizeof(h)) || xx_rt_memcmp(h, "MZ", 2)) return false;
    pe = fae_u32(h + 60);
    if (!pm_read(f, pe, h, 24) || xx_rt_memcmp(h, "PE\0\0", 4)) return false;
    sections = (uint32_t)h[6] | (uint32_t)h[7] << 8;
    optional = (uint32_t)h[20] | (uint32_t)h[21] << 8;
    table = (uint64_t)pe + 24U + optional;
    if (!sections || sections > 96U || optional < 64U || table + (uint64_t)sections * 40U > available || !pm_read(f, (int64_t)pe + 24, h, 64)) return false;
    maximum = fae_u32(h + 60);
    for (i = 0; i < sections; ++i) {
        uint64_t extent;
        if (!pm_read(f, (int64_t)(table + i * 40U), h, 40)) return false;
        extent = (uint64_t)fae_u32(h + 20) + fae_u32(h + 16);
        if (fae_u32(h + 16) && extent > maximum) maximum = extent;
    }
    if (maximum < table + sections * 40U || maximum >= available) return false;
    *overlay = (int64_t)maximum;
    return true;
}

static bool fae_cab_header(const uint8_t *p, size_t left)
{
    uint32_t descriptor, descriptor_size;
    if (left < 20U || xx_rt_memcmp(p, "ISc(\x04\x00\x00\x01", 8) || fae_u32(p + 8) != 0U) return false;
    descriptor = fae_u32(p + 12);
    descriptor_size = fae_u32(p + 16);
    return descriptor >= 20U && descriptor_size != 0U && (uint64_t)descriptor + descriptor_size <= left;
}

static bool fae_add(Abstractformat *f, pm_stream *s, fae_image *image, const char *label, size_t at, size_t size)
{
    pm_member *m;
    fae_slice *slice = (fae_slice *)xx_mem_calloc(1, sizeof(*slice));
    if (!slice) return false;
    if (!pm_add(f, s, label, 0, 0)) {
        xx_mem_free(slice);
        return false;
    }
    m = &s->items[s->count - 1U];
    xx_rt_snprintf(m->name, sizeof(m->name), "%s", label);
    m->size = (int64_t)size;
    m->packed_size = (int64_t)size; /* a slice of the one decoded stream: no own packed extent */
    m->compression_method = 8U;
    m->read_range = fae_read_range;
    slice->image = image;
    slice->at = at;
    ++image->refs;
    m->context = slice;
    m->free_context = fae_slice_free;
    return true;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t overlay, total = pm_available(f);
    uint8_t *packed = NULL;
    size_t packed_size, consumed = 0, i, starts[FAE_MAX_CABS + 1U], count = 0;
    xx_io_device sink_device;
    fae_sink sink;
    fae_image *image = NULL;
    uint64_t limit = fae_limit(f);
    bool ok = false;

    if (fae_stop(pd) || !fae_overlay(f, &overlay)) return false;
    if ((uint64_t)(total - overlay) < 32U || (uint64_t)(total - overlay) > FAE_OVERLAY_CAP || (uint64_t)(total - overlay) > limit) return false;
    packed_size = (size_t)(total - overlay);
    {
        uint8_t h[2];
        if (!pm_read(f, overlay, h, 2) || h[0] != 0x78U || h[1] != 0x9CU) return false;
    }
    packed = (uint8_t *)xx_mem_alloc(packed_size);
    if (!packed || !pm_read(f, overlay, packed, packed_size) || !xx_zlib_stream_header_is_valid(packed, packed_size)) goto done;

    xx_mem_zero(&sink, sizeof(sink));
    sink.limit = (size_t)(limit - packed_size < FAE_OVERLAY_CAP ? limit - packed_size : FAE_OVERLAY_CAP);
    xx_mem_zero(&sink_device, sizeof(sink_device));
    sink_device.priv = &sink;
    sink_device.write = fae_write;
    /* The stream must end exactly at EOF: 2 header bytes, Deflate, Adler-32. */
    if (!xx_deflate_unpack_memory_to_device_ex(packed + 2, packed_size - 2U, &sink_device, &consumed, false, pd) || consumed + 6U != packed_size ||
        fae_stop(pd) || !xx_zlib_stream_trailer_matches(packed, packed_size, sink.p ? sink.p : (const uint8_t *)"", sink.n)) {
        xx_mem_free(sink.p);
        goto done;
    }
    image = (fae_image *)xx_mem_calloc(1, sizeof(*image));
    if (!image) {
        xx_mem_free(sink.p);
        goto done;
    }
    image->data = sink.p;
    image->size = sink.n;
    image->refs = 1U;

    /* The prefix identifies the generation; anything else is some other
     * one-stream wrapper. */
    if (image->size < 32U) goto done;
    if (xx_rt_memcmp(image->data, "[TagInfo]\r\n", 11) && xx_rt_memcmp(image->data, "MZ", 2)) goto done;

    for (i = 0; i + 20U <= image->size && count < FAE_MAX_CABS; ++i) {
        if (image->data[i] == 'I' && fae_cab_header(image->data + i, image->size - i)) starts[count++] = i;
        if ((i & 0xFFFFFU) == 0U && fae_stop(pd)) goto done;
    }
    if (count == 0U || count >= FAE_MAX_CABS) goto done;
    starts[count] = image->size;
    /* Each descriptor must fit before the next cabinet starts. */
    for (i = 0; i < count; ++i)
        if (!fae_cab_header(image->data + starts[i], starts[i + 1U] - starts[i])) goto done;

    if (!fae_add(f, s, image, image->data[0] == 'M' ? "header.exe" : "TagInfo.ini", 0U, starts[0])) goto done;
    for (i = 0; i < count; ++i) {
        char label[32];
        xx_rt_snprintf(label, sizeof(label), "cab%u.cab", (unsigned)(i + 1U));
        if (!fae_add(f, s, image, label, starts[i], starts[i + 1U] - starts[i])) goto done;
    }
    s->size = total;
    ok = !fae_stop(pd);
done:
    xx_mem_free(packed);
    if (image) fae_image_release(image);
    return ok;
}

xx_file_type_t xx_fasoft_auto_extractor_detect(xx_io_device *d, int64_t base)
{
    Abstractformat f;
    int64_t cursor;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    if (!d || base < 0 || xx_io_size(d) < base) return type;
    cursor = xx_io_tell(d);
    if (cursor < 0) return type;
    xx_mem_zero(&f, sizeof(f));
    f.device = d;
    f.base_address = base;
    if (pm_valid(&f, NULL)) type = XX_FILE_TYPE_FASOFT_AUTO_EXTRACTOR;
    if (xx_io_seek64(d, cursor, SEEK_SET)) return XX_FILE_TYPE_UNKNOWN;
    return type;
}

Abstractformat *xx_fasoft_auto_extractor_create(xx_io_device *d, int64_t base)
{
    Abstractformat *f = (Abstractformat *)xx_mem_alloc(sizeof(*f));
    if (f) {
        xx_mem_zero(f, sizeof(*f));
        pm_init(f, d, base, XX_FILE_TYPE_FASOFT_AUTO_EXTRACTOR, "exe");
    }
    return f;
}

void xx_fasoft_auto_extractor_free(Abstractformat *f)
{
    if (f) {
        xx_format_cleanup_extra_parameters(f);
        xx_mem_free(f);
    }
}

#include "../../xx_format_abstract_extractor_adapter.h"
static Abstractformat *xx_fasoft_auto_extractor_open(xx_io_device *d)
{
    return xx_fasoft_auto_extractor_create(d, 0);
}
static const xx_file_type_t xx_fasoft_auto_extractor_types[] = {XX_FILE_TYPE_FASOFT_AUTO_EXTRACTOR};
const xx_format_search_desc xx_fasoft_auto_extractor_search_desc = {
    xx_fasoft_auto_extractor_types, 1, NULL, 0, xx_fasoft_auto_extractor_open, xx_fasoft_auto_extractor_free, true};
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(fasoft_auto_extractor, xx_fasoft_auto_extractor_search_desc)
