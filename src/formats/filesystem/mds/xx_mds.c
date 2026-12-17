/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Alcohol MDS v1.4 / raw MDF reader. Format evidence: Simulant mkdcdisc
 * src/disc_image/formats/mds.c, commit 2b98b0d9480e364e3517355648fbc3b49fb19882.
 * This parser and transfer code are original; no producer code is imported.
 */
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/filesystem/mds/xx_mds.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "../../../io/xx_io_policy.h"
#include "../../xx_archive_output_name.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "xxfclib/data/xx_data.h"

#ifdef MDS
#define MDS_TYPE XX_FILE_TYPE_MDS
#else
#define MDS_TYPE XX_FILE_TYPE_UNKNOWN
#endif
#define MDS_HEADER 88U
#define MDS_SESSION 24U
#define MDS_BLOCK 80U
#define MDS_EXTRA 8U
#define MDS_FOOTER 16U
#define MDS_SECTOR 2352U
#define MDS_ISO_BLOCK 2048U
#define MDS_SUBCHANNEL 96U
#define MDS_DVD_MODE 0x02U
#define MDS_FILENAME_UNITS 255U
#define MDS_FILENAME_BYTES (MDS_FILENAME_UNITS * 3U + 1U)
#define MDS_MAX_DESCRIPTOR (1024U * 1024U)
#define MDS_MAX_SESSIONS 32U
#define MDS_MAX_TRACKS 99U
#define MDS_COPY 65536U

typedef struct mds_track_s {
    uint64_t offset, length;
    uint32_t lba, pregap, sectors;
    uint16_t number, stride, main_size, source;
    uint8_t mode;
    int64_t header_offset;
} mds_track;
typedef struct mds_source_s {
    uint64_t size;
    char *name;
} mds_source;
typedef struct mds_footer_s {
    uint32_t offset, name_start, name_end;
    uint16_t source;
} mds_footer;
typedef struct mds_view_s {
    uint32_t refs, count, sessions, source_count, footer_count;
    int64_t base, descriptor_size;
    size_t names_memory;
    char *descriptor_path;
    mds_source sources[MDS_MAX_TRACKS];
    mds_footer footers[MDS_MAX_TRACKS];
    mds_track tracks[MDS_MAX_TRACKS];
} mds_view;
typedef struct mds_iso_s {
    uint32_t blocks;
    uint16_t index, payload;
} mds_iso;
typedef struct mds_cursor_s {
    mds_view *view;
    uint32_t index, iso_count;
    mds_iso iso[MDS_MAX_TRACKS];
} mds_cursor;
static bool mds_stop(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}
static void mds_collect_iso(xx_mds *m, mds_cursor *cursor, xx_pd_struct *pd);
static bool mds_mode(uint8_t mode)
{
    return mode == 0xA9U || mode == 0xAAU || mode == 0xABU || mode == 0xECU || mode == 0xADU;
}
static char mds_fold(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}
static bool mds_equal(const char *a, const char *b)
{
    while (*a && mds_fold(*a) == mds_fold(*b)) {
        ++a;
        ++b;
    }
    return *a == *b;
}
static bool mds_sector_size(uint8_t mode, uint16_t size)
{
    return size == MDS_SECTOR || (mode != 0xA9U && (size == 2048U || size == 2324U || size == 2336U));
}

static bool mds_companion_name(const uint8_t *data, uint64_t end, uint32_t footer, char name_out[MDS_FILENAME_BYTES],
                               uint32_t *name_start, uint32_t *name_end)
{
    uint32_t offset, wide;
    size_t i, n, step;
    wchar_t decoded[MDS_FILENAME_UNITS + 1U];
    char narrow[MDS_FILENAME_UNITS + 1U];
    char *name;
    bool ok = false;

    if (footer >= end || end - footer <= MDS_FOOTER) return false;
    offset = xx_data_get_le32(data + footer);
    wide = xx_data_get_le32(data + footer + 4U);
    if (offset < footer + MDS_FOOTER || offset >= end || wide > 1U) return false;
    *name_start = offset;
    step = wide ? 2U : 1U;
    for (i = 0; i <= MDS_FILENAME_UNITS && end - offset >= step; ++i, offset += (uint32_t)step) {
        uint16_t c = wide ? xx_data_get_le16(data + offset) : data[offset];
        if (!c) break;
        if (i == MDS_FILENAME_UNITS) return false;
        if (wide) decoded[i] = (wchar_t)c;
        else narrow[i] = (char)c;
    }
    if (!i || end - offset < step) return false;
    *name_end = offset + (uint32_t)step;
    if (wide) {
        size_t in, out = 0;
        for (in = 0; in < i; ++in) {
            uint32_t c = (uint16_t)decoded[in];
            if (c >= 0xD800U && c <= 0xDBFFU) {
                uint32_t low = in + 1U < i ? (uint16_t)decoded[in + 1U] : 0U;
                if (low < 0xDC00U || low > 0xDFFFU) return false;
#if WCHAR_MAX <= 0xFFFFU
                decoded[out++] = (wchar_t)c;
                c = low;
#else
                c = 0x10000U + ((c - 0xD800U) << 10U) + low - 0xDC00U;
#endif
                ++in;
            } else if (c >= 0xDC00U && c <= 0xDFFFU) return false;
            decoded[out++] = (wchar_t)c;
        }
        decoded[out] = 0;
        name = xx_str_unicode_to_utf8(decoded);
    } else {
        wchar_t *native;
        narrow[i] = 0;
        native = xx_str_ansi_to_unicode(narrow);
        name = native ? xx_str_unicode_to_utf8(native) : NULL;
        xx_str_free_unicode(native);
    }
    if (!name) return false;
    n = strlen(name);
    if (mds_equal(name, "*.mdf")) {
        name_out[0] = 0;
        ok = true;
    } else if (n && n < MDS_FILENAME_BYTES && name[n - 1U] != '.' && name[n - 1U] != ' ' && !xx_archive_name_device(name, n)) {
        for (i = 0; i < n; ++i) {
            unsigned char c = (unsigned char)name[i];
            if (c < 32U || c == 127U || strchr("/\\:<>\"|?*", c)) break;
        }
        if (i == n) {
            memcpy(name_out, name, n + 1U);
            ok = true;
        }
    }
    xx_str_free(name);
    return ok;
}

static bool mds_span_overlaps(uint32_t a, uint32_t a_end, uint32_t b, uint32_t b_end)
{
    return a < b_end && b < a_end;
}

/* A track names one source. Multiple tracks can share its footer. Some
 * producers repeat the footer, so bind identical filenames to one extent. */
static bool mds_bind_source(mds_view *v, const uint8_t *data, uint32_t footer, uint64_t footer_start, mds_track *track, bool allow_prefix)
{
    char name[MDS_FILENAME_BYTES];
    uint32_t start, end, i, match = v->source_count;
    mds_source *source;
    mds_footer *layout;
    for (i = 0; i < v->footer_count; ++i) {
        if (v->footers[i].offset != footer) continue;
        match = v->footers[i].source;
        goto track_extent;
    }
    if (v->footer_count >= MDS_MAX_TRACKS || footer < footer_start ||
        !mds_companion_name(data, (uint64_t)v->descriptor_size, footer, name, &start, &end)) return false;
    for (i = 0; i < v->footer_count; ++i) {
        const mds_footer *other = &v->footers[i];
        if (mds_span_overlaps(footer, footer + MDS_FOOTER, other->offset, other->offset + MDS_FOOTER) ||
            mds_span_overlaps(footer, footer + MDS_FOOTER, other->name_start, other->name_end) ||
            mds_span_overlaps(start, end, other->offset, other->offset + MDS_FOOTER) ||
            (mds_span_overlaps(start, end, other->name_start, other->name_end) && (start != other->name_start || end != other->name_end))) return false;
    }
    for (i = 0; i < v->source_count; ++i) {
        source = &v->sources[i];
        if (mds_equal(name, source->name)) {
            if (strcmp(name, source->name)) return false;
            match = i;
            break;
        }
    }
    if (match == v->source_count) {
        if (v->source_count >= MDS_MAX_TRACKS || (!allow_prefix && track->offset)) return false;
        source = &v->sources[match];
        source->name = xx_str_dup(name);
        if (!source->name) return false;
        v->names_memory += strlen(name) + 1U;
        source->size = track->offset;
        ++v->source_count;
    }
    layout = &v->footers[v->footer_count++];
    layout->offset = footer;
    layout->name_start = start;
    layout->name_end = end;
    layout->source = (uint16_t)match;
track_extent:
    source = &v->sources[match];
    if (track->offset != source->size || track->length > (uint64_t)INT64_MAX - source->size) return false;
    track->source = (uint16_t)match;
    source->size += track->length;
    return true;
}

static void mds_release(mds_view *v)
{
    if (v && !--v->refs) {
        uint32_t i;
        for (i = 0; i < v->source_count; ++i) xx_str_free(v->sources[i].name);
        xx_str_free(v->descriptor_path);
        xx_mem_free(v);
    }
}
static bool mds_read_at(xx_io_device *d, int64_t at, uint8_t *data, size_t length, xx_pd_struct *pd)
{
    size_t done = 0U;
    if (mds_stop(pd) || xx_io_seek64(d, at, SEEK_SET) != 0) return false;
    while (done < length) {
        ssize_t got;
        if (mds_stop(pd)) return false;
        got = xx_io_read(d, data + done, length - done);
        if (got <= 0 || (size_t)got > length - done || mds_stop(pd)) return false;
        done += (size_t)got;
    }
    return !mds_stop(pd);
}

static unsigned mds_iso_payload(const mds_track *track, const uint8_t *sector)
{
    static const uint8_t sync[12] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    unsigned subheader = 0;
    if (track->main_size == MDS_ISO_BLOCK) return 0;
    if (track->main_size == MDS_SECTOR) {
        if (memcmp(sector, sync, sizeof(sync))) return UINT_MAX;
        if (sector[15] == 1U && track->mode == 0xAAU) return 16U;
        if (sector[15] != 2U || track->mode == 0xAAU) return UINT_MAX;
        subheader = 16U;
    } else if (track->main_size != 2336U || track->mode == 0xAAU) {
        return UINT_MAX;
    }
    if (memcmp(sector + subheader, sector + subheader + 4U, 4U) || (sector[subheader + 2U] & 0x20U)) return UINT_MAX;
    return subheader + 8U;
}

static uint32_t mds_iso_blocks(const uint8_t *pvd, uint32_t sectors)
{
    uint32_t blocks = xx_data_get_le32(pvd + 80U);
    const uint8_t *root = pvd + 156U;
    uint32_t directory = xx_data_get_le32(root + 2U), size = xx_data_get_le32(root + 10U);
    if (!blocks || blocks > sectors || blocks != xx_data_get_be32(pvd + 84U) || xx_data_get_le16(pvd + 128U) != MDS_ISO_BLOCK ||
        xx_data_get_be16(pvd + 130U) != MDS_ISO_BLOCK || root[0] < 34U || !(root[25] & 2U) || root[32] != 1U || root[33] != 0U ||
        directory >= blocks || directory != xx_data_get_be32(root + 6U) || !size || size != xx_data_get_be32(root + 14U) ||
        size > (uint64_t)(blocks - directory) * MDS_ISO_BLOCK) return 0;
    return blocks;
}

static bool mds_probe_iso(xx_io_device *device, const mds_track *track, mds_iso *iso, xx_pd_struct *pd)
{
    uint8_t sector[MDS_SECTOR + MDS_SUBCHANNEL];
    uint32_t block, blocks = 0;
    unsigned payload = UINT_MAX;
    if (track->mode == 0xA9U || track->main_size == 2324U) return false;
    for (block = 16U; block < track->sectors && block < 64U; ++block) {
        const uint8_t *descriptor;
        unsigned off;
        if (!mds_read_at(device, (int64_t)(track->offset + (uint64_t)track->stride * block), sector, track->stride, pd) ||
            (off = mds_iso_payload(track, sector)) == UINT_MAX || (payload != UINT_MAX && off != payload)) return false;
        payload = off;
        descriptor = sector + payload;
        if (memcmp(descriptor + 1U, "CD001", 5U) || descriptor[6U] != 1U) return false;
        if (descriptor[0] == 1U) {
            if (blocks || !(blocks = mds_iso_blocks(descriptor, track->sectors))) return false;
        } else if (descriptor[0] == 255U) {
            if (blocks <= block) return false;
            iso->blocks = blocks;
            iso->payload = (uint16_t)payload;
            return true;
        } else if (descriptor[0] > 3U) {
            return false;
        }
    }
    return false;
}

/* DVD descriptors use positional offsets and store the track length in the
 * field that points to a CD track's extra record. The single cooked track
 * describes a byte-exact ISO image, which can contain UDF without ISO 9660. */
static bool mds_parse_dvd(mds_view *v, const uint8_t *data, xx_pd_struct *pd)
{
    uint64_t limit = (uint64_t)v->descriptor_size;
    uint32_t session_at = xx_data_get_le32(data + 0x50U), blocks_at, footer, sectors;
    uint32_t structures = xx_data_get_le32(data + 0x40U), bca = xx_data_get_le32(data + 0x24U);
    uint16_t bca_size = xx_data_get_le16(data + 0x1aU);
    const uint8_t *session, *block = NULL;
    mds_track *track = &v->tracks[0];
    unsigned count, i;

    if (xx_data_get_le16(data + 0x14U) != 1U || session_at < MDS_HEADER || session_at > limit || MDS_SESSION > limit - session_at ||
        (structures && (structures < MDS_HEADER || structures >= session_at)) ||
        (bca_size && (bca < MDS_HEADER || bca > limit || bca_size > limit - bca))) return false;
    session = data + session_at;
    count = session[10];
    blocks_at = xx_data_get_le32(session + 20U);
    if (xx_data_get_le16(session + 8U) != 1U || xx_data_get_le16(session + 12U) != 1U || xx_data_get_le16(session + 14U) != 1U ||
        !count || count > 16U || blocks_at < session_at + MDS_SESSION || blocks_at > limit || (uint64_t)count * MDS_BLOCK > limit - blocks_at)
        return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *candidate = data + blocks_at + i * MDS_BLOCK;
        uint8_t point = candidate[4];
        if (point >= 0xa0U) continue;
        if (point != 1U || block) return false;
        block = candidate;
    }
    if (!block || (block[0] != MDS_DVD_MODE && block[0] != 0xaaU) || block[1] || xx_data_get_le16(block + 0x10U) != MDS_ISO_BLOCK ||
        xx_data_get_le32(block + 0x30U) != 1U) return false;
    sectors = xx_data_get_le32(block + 0x0cU);
    footer = xx_data_get_le32(block + 0x34U);
    if (!sectors) return false;
    track->offset = xx_data_get_le64(block + 0x28U);
    track->length = (uint64_t)sectors * MDS_ISO_BLOCK;
    if (!mds_bind_source(v, data, footer, blocks_at + count * MDS_BLOCK, track, true)) return false;
    track->sectors = sectors;
    track->number = 1U;
    track->stride = track->main_size = MDS_ISO_BLOCK;
    track->mode = MDS_DVD_MODE;
    track->header_offset = v->base + (int64_t)(block - data);
    v->count = v->sessions = 1U;
    return !mds_stop(pd);
}

static mds_view *mds_parse(Abstractformat *f, xx_pd_struct *pd)
{
    xx_io_device *device;
    int64_t saved, total;
    uint8_t *data = NULL;
    mds_view *v = NULL;
    uint32_t sessions, block_total = 0U, s, block_index = 0U;
    uint16_t medium;
    uint64_t block_start, extra_start, footer_start;
    bool ok = false;
    if (!f || !(device = f->device) || f->base_address < 0 || mds_stop(pd)) return NULL;
    saved = xx_io_tell(device);
    total = xx_io_total_size(device);
    if (saved < 0 || total < f->base_address || total - f->base_address < (int64_t)(MDS_HEADER + MDS_SESSION + MDS_FOOTER + 6U) ||
        total - f->base_address > MDS_MAX_DESCRIPTOR)
        return NULL;
    data = (uint8_t *)xx_mem_alloc((size_t)(total - f->base_address));
    v = (mds_view *)xx_mem_calloc(1U, sizeof(*v));
    if (v) v->refs = 1U;
    if (!data || !v || !mds_read_at(device, f->base_address, data, (size_t)(total - f->base_address), pd)) goto done;
    v->base = f->base_address;
    v->descriptor_size = total - f->base_address;
    if (memcmp(data, "MEDIA DESCRIPTOR", 16U) || data[0x10U] != 1U || data[0x11U] != 4U) goto done;
    medium = xx_data_get_le16(data + 0x12U);
    if (medium == 0x10U || medium == 0x12U) {
        ok = mds_parse_dvd(v, data, pd);
        goto done;
    }
    if (medium != 0U || xx_data_get_le32(data + 0x50U) != MDS_HEADER) goto done;
    sessions = xx_data_get_u16(data + 0x14U, 2, 0, false);
    if (!sessions || sessions > MDS_MAX_SESSIONS || xx_data_get_u16(data + 0x16U, 2, 0, false) != sessions) goto done;
    v->sessions = sessions;
    block_start = MDS_HEADER + (uint64_t)sessions * MDS_SESSION;
    if (block_start > (uint64_t)v->descriptor_size) goto done;
    for (s = 0U; s < sessions; ++s) {
        const uint8_t *session = data + MDS_HEADER + s * MDS_SESSION;
        uint32_t count = session[0x0AU], first = xx_data_get_u16(session + 0x0CU, 2, 0, false);
        uint32_t last = xx_data_get_u16(session + 0x0EU, 2, 0, false), tracks;
        if (xx_data_get_u16(session + 0x08U, 2, 0, false) != s + 1U || !first || last < first || last > MDS_MAX_TRACKS || first != v->count + 1U ||
            session[0x0BU] != 3U || xx_data_get_u32(session + 0x14U, 4, 0, false) != block_start + block_total * MDS_BLOCK)
            goto done;
        tracks = last - first + 1U;
        if (count != tracks + (s == 0U ? 6U : 4U) || block_total > UINT32_MAX - count) goto done;
        block_total += count;
        v->count += tracks;
    }
    if (!v->count || v->count > MDS_MAX_TRACKS) goto done;
    extra_start = block_start + (uint64_t)block_total * MDS_BLOCK;
    footer_start = extra_start + (uint64_t)block_total * MDS_EXTRA;
    if (footer_start > (uint64_t)v->descriptor_size) goto done;
    for (s = 0U; s < sessions; ++s) {
        const uint8_t *session = data + MDS_HEADER + s * MDS_SESSION;
        uint32_t first = xx_data_get_u16(session + 0x0CU, 2, 0, false), last = xx_data_get_u16(session + 0x0EU, 2, 0, false);
        uint32_t count = session[0x0AU], t;
        const uint8_t *blocks = data + block_start + (uint64_t)block_index * MDS_BLOCK;
        if (blocks[4U] != 0xA0U || blocks[MDS_BLOCK + 4U] != 0xA1U || blocks[2U * MDS_BLOCK + 4U] != 0xA2U) goto done;
        for (t = first; t <= last; ++t) {
            uint32_t slot = block_index + 3U + t - first;
            const uint8_t *block = data + block_start + (uint64_t)slot * MDS_BLOCK;
            const uint8_t *extra = data + extra_start + (uint64_t)slot * MDS_EXTRA;
            mds_track *track = &v->tracks[t - 1U];
            uint16_t sector_size = xx_data_get_le16(block + 0x10U), main_size;
            if (mds_stop(pd) || (block[1U] != 0U && (block[1U] != 8U || sector_size <= MDS_SUBCHANNEL))) goto done;
            main_size = block[1U] == 8U ? sector_size - MDS_SUBCHANNEL : sector_size;
            if (!mds_mode(block[0]) || block[2U] != (block[0] == 0xA9U ? 0x10U : 0x14U) || block[4U] != t ||
                !mds_sector_size(block[0], main_size) || xx_data_get_u32(block + 0x0CU, 4, 0, false) != extra_start + (uint64_t)slot * MDS_EXTRA ||
                xx_data_get_u32(block + 0x30U, 4, 0, false) != 1U || !xx_data_get_u32(extra + 4U, 4, 0, false))
                goto done;
            track->number = (uint16_t)t;
            track->mode = block[0];
            track->lba = xx_data_get_u32(block + 0x24U, 4, 0, false);
            track->offset = xx_data_get_u64(block + 0x28U, 8, 0, false);
            track->pregap = xx_data_get_u32(extra, 4, 0, false);
            track->sectors = xx_data_get_u32(extra + 4U, 4, 0, false);
            track->stride = sector_size;
            track->main_size = main_size;
            track->header_offset = v->base + (int64_t)(block_start + (uint64_t)slot * MDS_BLOCK);
            track->length = (uint64_t)track->sectors * sector_size;
            if (!mds_bind_source(v, data, xx_data_get_le32(block + 0x34U), footer_start, track, false) ||
                (t > 1U && (uint64_t)track->lba < (uint64_t)v->tracks[t - 2U].lba + v->tracks[t - 2U].sectors))
                goto done;
        }
        if (blocks[(uint64_t)(count - (s == 0U ? 3U : 1U)) * MDS_BLOCK + 4U] != 0xB0U) goto done;
        block_index += count;
    }
    ok = !mds_stop(pd);
done:
    if (xx_io_seek64(device, saved, SEEK_SET) != 0) ok = false;
    xx_mem_free(data);
    if (!ok) {
        mds_release(v);
        return NULL;
    }
    return v;
}
static void mds_close_data(xx_mds *m)
{
    if (m->data_owned && m->data) (void)xx_io_close(m->data);
    m->data = NULL;
    m->data_owned = false;
}
static void mds_destroy_format(Abstractformat *f)
{
    xx_mds_destroy((xx_mds *)f);
}
void xx_mds_init(xx_mds *m, xx_io_device *device, int64_t base)
{
    if (!m) return;
    xx_mem_zero(m, sizeof(*m));
    xx_format_init(&m->format, device, base);
    m->format.file_type = MDS_TYPE;
    m->format.format_type = XX_TYPE_ARCHIVE;
    m->format.is_archive = true;
    xx_format_set_mime_type(&m->format, "application/x-alcohol-mds");
    xx_format_set_extension(&m->format, "mds");
    m->format.check_is_valid = xx_mds_check_is_valid;
    m->format.handle_base_info = xx_mds_handle_base_info;
    m->format.get_format_size = xx_mds_get_format_size;
    m->format.get_number_of_archive_records = xx_mds_get_number_of_archive_records;
    m->format.create_archive_records_reading = xx_mds_create_archive_records_reading;
    m->format.get_current_archive_record = xx_mds_get_current_archive_record;
    m->format.archive_record_move_to_next = xx_mds_archive_record_move_to_next;
    m->format.unpack_current_archive_record = xx_mds_unpack_current_archive_record;
    m->format.free_archive_records_reading = xx_mds_free_archive_records_reading;
    m->format.destroy = mds_destroy_format;
}
xx_mds *xx_mds_create(xx_io_device *device, int64_t base)
{
    xx_mds *m = (xx_mds *)xx_mem_alloc(sizeof(*m));
    if (m) {
        xx_mds_init(m, device, base);
    }
    return m;
}
void xx_mds_destroy(xx_mds *m)
{
    if (!m) return;
    mds_close_data(m);
    mds_release((mds_view *)m->internal);
    m->internal = NULL;
    xx_format_cleanup_extra_parameters(&m->format);
}
void xx_mds_free(xx_mds *m)
{
    if (m) {
        xx_mds_destroy(m);
        xx_mem_free(m);
    }
}
bool xx_mds_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    mds_view *v = mds_parse(f, pd);
    if (!v) {
        return false;
    }
    mds_release(v);
    return true;
}
bool xx_mds_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    xx_mds *m = (xx_mds *)f;
    mds_view *v;
    if (!f || mds_stop(pd)) return false;
    if (f->base_info_handled && m->internal) return f->is_valid;
    v = mds_parse(f, pd);
    if (!v) {
        f->base_info_handled = false;
        f->is_valid = false;
        return false;
    }
    mds_release((mds_view *)m->internal);
    m->internal = v;
    m->number_of_tracks = v->count;
    m->number_of_sessions = v->sessions;
    f->number_of_archive_records = v->count;
    f->format_size = v->descriptor_size;
    f->overlay_offset = -1;
    f->overlay_size = 0;
    f->is_valid = true;
    f->base_info_handled = true;
    return true;
}
int64_t xx_mds_get_format_size(Abstractformat *f, xx_pd_struct *pd)
{
    return xx_mds_handle_base_info(f, pd) ? f->format_size : -1;
}
uint64_t xx_mds_get_number_of_archive_records(Abstractformat *f, xx_pd_struct *pd)
{
    mds_cursor scan = {0};
    if (!xx_mds_handle_base_info(f, pd)) return 0;
    scan.view = (mds_view *)((xx_mds *)f)->internal;
    mds_collect_iso((xx_mds *)f, &scan, pd);
    return scan.view->count + scan.iso_count;
}
bool xx_mds_set_data_device(xx_mds *m, xx_io_device *device)
{
    mds_view *v;
    if (!m || !xx_mds_handle_base_info(&m->format, NULL) || (m->data_owned && m->data == device)) return false;
    v = (mds_view *)m->internal;
    if (device && v->source_count != 1U) return false;
    mds_close_data(m);
    xx_str_free(v->descriptor_path);
    v->descriptor_path = NULL;
    m->data = device;
    return true;
}
static const char *mds_path_leaf(const char *mds_path)
{
    const char *leaf = mds_path, *at = mds_path;
#ifdef _WIN32
    if (xx_archive_name_drive_letter(at[0]) && at[1] == ':') leaf = at += 2U;
    for (; *at; ++at) if (*at == '/' || *at == '\\') leaf = at + 1U;
#else
    for (; *at; ++at) if (*at == '/') leaf = at + 1U;
#endif
    return leaf;
}
static char *mds_named_path(const char *mds_path, const char *name)
{
    const char *leaf;
    char *path;
    size_t length, parent;
    if (!mds_path || !*mds_path) return NULL;
    leaf = mds_path_leaf(mds_path);
    length = strlen(leaf);
    parent = (size_t)(leaf - mds_path);
    if (*name) {
        size_t name_length = strlen(name);
        if (!length || mds_equal(leaf, name) || parent > SIZE_MAX - name_length - 1U) return NULL;
        path = (char *)xx_mem_alloc(parent + name_length + 1U);
        if (!path) return NULL;
        memcpy(path, mds_path, parent);
        memcpy(path + parent, name, name_length + 1U);
    } else {
        if (length < 4U || !mds_equal(leaf + length - 4U, ".mds")) return NULL;
        path = xx_str_dup(mds_path);
        if (!path) return NULL;
        memcpy(path + parent + length - 4U, ".mdf", 4U);
    }
    return path;
}
static xx_io_device *mds_open_named(const char *mds_path, const char *name)
{
    char *path = mds_named_path(mds_path, name);
    xx_io_device *device = path ? xx_io_file_open_regular_ro(path) : NULL;
    xx_str_free(path);
    return device;
}
static bool mds_distinct_sources(const mds_view *v, const char *path)
{
    uint32_t i;
    bool wildcard = false, distinct = true;
    char *expanded;
    if (v->source_count == 1U) return true;
    for (i = 0; i < v->source_count; ++i) if (!*v->sources[i].name) wildcard = true;
    if (!wildcard) return true;
    expanded = mds_named_path(path, "");
    if (!expanded) return false;
    /* A wildcard and an explicit basename can refer to the same companion.
     * The independent offset-zero ranges in that case are ambiguous. */
    for (i = 0; i < v->source_count; ++i) {
        if (mds_equal(v->sources[i].name, mds_path_leaf(expanded))) {
            distinct = false;
            break;
        }
    }
    xx_str_free(expanded);
    return distinct;
}
bool xx_mds_open_data_file(xx_mds *m, const char *mds_path)
{
    mds_view *v;
    uint32_t i;
    if (!m || !mds_path || !*mds_path || !xx_mds_handle_base_info(&m->format, NULL)) return false;
    v = (mds_view *)m->internal;
    if (m->data || v->descriptor_path) return true;
    if (v->source_count == 1U) {
        m->data = mds_open_named(mds_path, v->sources[0].name);
        m->data_owned = m->data != NULL;
        return m->data_owned;
    }
    if (!mds_distinct_sources(v, mds_path)) return false;
    /* A caller may explicitly supply a path for a memory-backed descriptor.
     * Verify companions one at a time so no persistent handles accumulate. */
    for (i = 0; i < v->source_count; ++i) {
        xx_io_device *device = mds_open_named(mds_path, v->sources[i].name);
        bool matches;
        if (!device) return false;
        matches = xx_io_total_size(device) == (int64_t)v->sources[i].size;
        if (xx_io_close(device) != 0 || !matches) return false;
    }
    v->descriptor_path = xx_str_dup(mds_path);
    return v->descriptor_path != NULL;
}

static xx_io_device *mds_open_track(xx_mds *m, const mds_view *v, const mds_track *track, bool *owned)
{
    const mds_source *source = &v->sources[track->source];
    const char *path = v->descriptor_path ? v->descriptor_path : xx_io_source_path(m->format.device);
    xx_io_device *device = v->source_count == 1U ? m->data : NULL;
    *owned = device == NULL;
    if (*owned && mds_distinct_sources(v, path)) device = mds_open_named(path, source->name);
    if (device && device != m->format.device && xx_io_total_size(device) == (int64_t)source->size) return device;
    if (*owned && device) (void)xx_io_close(device);
    return NULL;
}

static bool mds_finish_track(xx_io_device *source, bool owned, int64_t cursor)
{
    if (owned) return xx_io_close(source) == 0;
    if (cursor < 0) return false;
    return xx_io_seek64(source, cursor, SEEK_SET) == 0;
}
uint32_t xx_mds_get_number_of_tracks(xx_mds *m)
{
    return m && xx_mds_handle_base_info(&m->format, NULL) ? m->number_of_tracks : 0U;
}
static void mds_collect_iso(xx_mds *m, mds_cursor *cursor, xx_pd_struct *pd)
{
    uint32_t i;
    if (cursor->view->tracks[0].mode == MDS_DVD_MODE) return;
    for (i = 0; i < cursor->view->count && !mds_stop(pd); ++i) {
        const mds_track *track = &cursor->view->tracks[i];
        mds_iso *iso = &cursor->iso[cursor->iso_count];
        bool owned, found;
        int64_t saved;
        xx_io_device *device;
        if (track->mode == 0xa9U || track->main_size == 2324U || track->sectors <= 16U) continue;
        device = mds_open_track(m, cursor->view, track, &owned);
        if (!device) continue;
        saved = xx_io_tell(device);
        found = saved >= 0 && mds_probe_iso(device, track, iso, pd);
        if (mds_finish_track(device, owned, saved) && found) {
            iso->index = (uint16_t)i;
            ++cursor->iso_count;
        }
    }
    if (mds_stop(pd)) cursor->iso_count = 0;
}

static const mds_track *mds_current_track(const mds_cursor *cursor, const mds_iso **iso)
{
    *iso = cursor->index < cursor->view->count ? NULL : &cursor->iso[cursor->index - cursor->view->count];
    return &cursor->view->tracks[*iso ? (*iso)->index : cursor->index];
}

static uint64_t mds_member_size(const mds_track *track, const mds_iso *iso)
{
    return iso ? (uint64_t)iso->blocks * MDS_ISO_BLOCK : track->length;
}

static void mds_name(char name[32], const mds_track *track, const mds_iso *iso)
{
    (void)xx_rt_snprintf(name, 32U, "mds-track%02u.%s", track->number, iso || track->mode == MDS_DVD_MODE ? "iso" : track->mode == 0xA9U ? "cdda" : "bin");
}
static bool mds_record(xx_archive_record *r, const mds_cursor *cursor)
{
    const mds_iso *iso;
    const mds_track *t = mds_current_track(cursor, &iso);
    char name[32];
    mds_name(name, t, iso);
    xx_archive_record_cleanup(r);
    xx_archive_record_init(r);
    r->header_offset = t->header_offset;
    r->header_size = MDS_BLOCK;
    r->data_offset = -1;
    r->compressed_size = iso ? (int64_t)iso->blocks * t->stride : (int64_t)t->length;
    return xx_archive_record_set_original_name(r, name) && xx_archive_record_set_meta_u64(r, XX_META_ID_UNCOMPRESSED_SIZE, mds_member_size(t, iso)) &&
           xx_archive_record_set_meta_u64(r, XX_META_ID_COMPRESSED_SIZE, (uint64_t)r->compressed_size) && xx_archive_record_set_meta_u64(r, XX_META_ID_COMPRESSION_METHOD, 0U) &&
           xx_archive_record_set_meta_bool(r, XX_META_ID_IS_FOLDER, false) && xx_archive_record_set_meta_bool(r, XX_META_ID_IS_ENCRYPTED, false);
}
static void mds_cursor_free(void *ptr)
{
    mds_cursor *c = (mds_cursor *)ptr;
    if (c) {
        mds_release(c->view);
        xx_mem_free(c);
    }
}
xx_archive_record_state *xx_mds_create_archive_records_reading(Abstractformat *f, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_mds *m = (xx_mds *)f;
    mds_view *v;
    mds_cursor *c;
    xx_archive_record_state *state;
    size_t i;
    if (!xx_mds_handle_base_info(f, pd)) return NULL;
    v = (mds_view *)m->internal;
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    c = (mds_cursor *)xx_mem_calloc(1U, sizeof(*c));
    if (!state || !c) {
        xx_mem_free(state);
        xx_mem_free(c);
        return NULL;
    }
    ++v->refs;
    c->view = v;
    mds_collect_iso(m, c, pd);
    xx_archive_record_state_init(state, f);
    state->internal_state = c;
    state->free_internal = mds_cursor_free;
    state->total_records = v->count + c->iso_count;
    if (options)
        for (i = 0U; i < options->count; ++i) {
            const xx_meta *original = (const xx_meta *)xx_list_at(options, i);
            xx_meta copy;
            if (!original) continue;
            xx_meta_init(&copy, original->meta_id);
            if (!xx_var_copy(&copy.var, &original->var) || !xx_list_append(&state->options, &copy)) {
                xx_meta_cleanup(&copy);
                xx_archive_record_state_free(state);
                return NULL;
            }
        }
    if (mds_stop(pd) || !mds_record(&state->current_record, c)) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = true;
    return state;
}
const xx_archive_record *xx_mds_get_current_archive_record(Abstractformat *f, xx_archive_record_state *state)
{
    return f && state && state->format == f && state->has_record ? &state->current_record : NULL;
}
bool xx_mds_archive_record_move_to_next(Abstractformat *f, xx_archive_record_state *state, xx_pd_struct *pd)
{
    mds_cursor *c;
    if (!f || !state || state->format != f || !state->has_record || mds_stop(pd) || !(c = (mds_cursor *)state->internal_state)) return false;
    ++c->index;
    if (c->index >= state->total_records) {
        state->has_record = false;
        xx_archive_record_cleanup(&state->current_record);
        xx_archive_record_init(&state->current_record);
        return false;
    }
    ++state->current_index;
    state->has_record = mds_record(&state->current_record, c);
    return state->has_record;
}
static bool mds_limits(Abstractformat *f, xx_archive_record_state *state, const mds_view *v, uint64_t size)
{
    const xx_var *max = xx_format_resolve_extra_parameter(f, &state->options, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    const xx_var *mem = xx_format_resolve_extra_parameter(f, &state->options, XX_META_ID_OPT_MEMORY_LIMIT);
    uint64_t required = sizeof(*v) + v->names_memory + sizeof(mds_cursor) + MDS_COPY + (v->descriptor_path ? strlen(v->descriptor_path) + 1U : 0U);
    return (!max || size <= xx_var_get_u64(max)) && (!mem || required <= xx_var_get_u64(mem));
}

static bool mds_write(xx_io_device *destination, const uint8_t *buffer, size_t size, xx_pd_struct *pd)
{
    size_t written = 0;
    if (!destination) return true;
    while (written < size) {
        ssize_t step;
        if (mds_stop(pd)) return false;
        step = xx_io_write(destination, buffer + written, size - written);
        if (step <= 0 || (size_t)step > size - written) return false;
        written += (size_t)step;
    }
    return !mds_stop(pd);
}

static bool mds_extract_iso(xx_io_device *source, xx_io_device *destination, const mds_track *track, const mds_iso *iso, uint8_t *buffer, xx_pd_struct *pd)
{
    uint32_t done = 0;
    while (done < iso->blocks) {
        uint32_t i, batch = MDS_COPY / track->stride;
        if (batch > iso->blocks - done) batch = iso->blocks - done;
        if (!mds_read_at(source, (int64_t)(track->offset + (uint64_t)done * track->stride), buffer, (size_t)batch * track->stride, pd)) return false;
        for (i = 0; i < batch; ++i) {
            uint8_t *sector = buffer + (size_t)i * track->stride;
            if (mds_iso_payload(track, sector) != iso->payload) return false;
            if (track->stride != MDS_ISO_BLOCK) memmove(buffer + (size_t)i * MDS_ISO_BLOCK, sector + iso->payload, MDS_ISO_BLOCK);
        }
        if (!mds_write(destination, buffer, (size_t)batch * MDS_ISO_BLOCK, pd)) return false;
        done += batch;
    }
    return !mds_stop(pd);
}

bool xx_mds_extract_record_to_device(Abstractformat *f, xx_archive_record_state *state, xx_io_device *destination, xx_pd_struct *pd)
{
    xx_mds *m = (xx_mds *)f;
    mds_cursor *c;
    const mds_track *t;
    const mds_iso *iso;
    uint8_t buffer[MDS_COPY];
    uint64_t done = 0U;
    int64_t saved;
    bool ok = true, owned;
    xx_io_device *source;
    if (!m || destination == f->device || !state || state->format != f || !state->has_record ||
        mds_stop(pd) || !(c = (mds_cursor *)state->internal_state) || c->index >= state->total_records)
        return false;
    t = mds_current_track(c, &iso);
    if (!mds_limits(f, state, c->view, mds_member_size(t, iso))) return false;
    source = mds_open_track(m, c->view, t, &owned);
    if (!source) return false;
    saved = xx_io_tell(source);
    if (saved < 0 || source == destination) {
        if (owned) (void)xx_io_close(source);
        return false;
    }
    if (iso) {
        mds_iso confirmed;
        ok = mds_probe_iso(source, t, &confirmed, pd) && confirmed.blocks == iso->blocks && confirmed.payload == iso->payload &&
             mds_extract_iso(source, destination, t, iso, buffer, pd);
        return mds_finish_track(source, owned, saved) && ok;
    }
    while (done < t->length && !mds_stop(pd)) {
        size_t take = t->length - done > MDS_COPY ? MDS_COPY : (size_t)(t->length - done);
        if (!mds_read_at(source, (int64_t)(t->offset + done), buffer, take, pd) || !mds_write(destination, buffer, take, pd)) {
            ok = false;
            break;
        }
        done += take;
    }
    if (!mds_finish_track(source, owned, saved)) ok = false;
    return ok && done == t->length && !mds_stop(pd);
}
static xx_io_device *mds_stage(const char *destination, char **stage)
{
    size_t i, parent = 0U;
    unsigned attempt;
    char *directory;
    *stage = NULL;
    directory = xx_str_dup(destination);
    if (!directory) return NULL;
    for (i = 0U; directory[i]; ++i)
        if (directory[i] == '/' || directory[i] == '\\') parent = i + 1U;
    directory[parent] = 0;
    for (attempt = 0U; attempt < 128U; ++attempt) {
        char suffix[40], *candidate;
        xx_io_device *d;
        (void)xx_rt_snprintf(suffix, sizeof(suffix), ".xx_mds.tmp.%u", attempt);
        candidate = xx_str_concat(directory, suffix);
        if (!candidate) break;
        if (mds_equal(candidate, destination)) {
            xx_str_free(candidate);
            continue;
        }
        d = xx_io_file_open(candidate, "wbx");
        if (d) {
            *stage = candidate;
            xx_str_free(directory);
            return d;
        }
        xx_str_free(candidate);
    }
    xx_str_free(directory);
    return NULL;
}
bool xx_mds_unpack_current_archive_record(Abstractformat *f, xx_archive_record_state *state, xx_pd_struct *pd)
{
    mds_cursor *c;
    const mds_track *track;
    const mds_iso *iso;
    const xx_var *option, *ov;
    const char *base = NULL;
    char *owned = NULL, *path = NULL, *stage = NULL, name[32];
    bool ok = false, overwrite;
    if (!f || !state || state->format != f || !state->has_record || mds_stop(pd) || !(c = (mds_cursor *)state->internal_state)) return false;
    option = xx_format_resolve_extra_parameter(f, &state->options, XX_META_ID_OPT_UNPACK_PATH);
    ov = xx_format_resolve_extra_parameter(f, &state->options, XX_META_ID_OPT_OVERWRITE);
    overwrite = ov && xx_var_get_bool(ov);
    if (!option) return xx_mds_extract_record_to_device(f, state, NULL, pd);
    if (option->type == XX_VAR_TYPE_STRING || option->type == XX_VAR_TYPE_STRING_VIEW) base = xx_var_get_str(option);
    else if (option->type == XX_VAR_TYPE_WSTRING || option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned = xx_str_unicode_to_utf8(xx_var_get_wstr(option));
        base = owned;
    }
    if (!base) goto done;
    track = mds_current_track(c, &iso);
    mds_name(name, track, iso);
    path = *base && base[strlen(base) - 1U] != '/' && base[strlen(base) - 1U] != '\\' ? xx_str_concat3(base, "/", name) : xx_str_concat(base, name);
    if (!path || (!overwrite && xx_io_file_exists_a(path)) || !xx_store_create_dirs_a(path, false) || mds_stop(pd)) goto done;
    {
        xx_io_device *output = mds_stage(path, &stage);
        if (!output) goto done;
        ok = xx_mds_extract_record_to_device(f, state, output, pd);
        if (xx_io_close(output) != 0) ok = false;
    }
    if (ok && !mds_stop(pd)) ok = xx_io_file_replace_a(stage, path, overwrite);
    else ok = false;
done:
    if (stage) {
        if (!ok) (void)xx_io_file_remove_a(stage);
        xx_str_free(stage);
    }
    xx_str_free(path);
    xx_str_free(owned);
    return ok;
}
void xx_mds_free_archive_records_reading(Abstractformat *f, xx_archive_record_state *state)
{
    (void)f;
    xx_archive_record_state_free(state);
}
