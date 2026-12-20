/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Independent bounded primary-layout reader. Payloads are never executed.
 */
/* Layout: https://github.com/hatari/hatari/blob/main/src/floppies/msa.c
 * Atari ST MSA disk image (Magic Shadow Archiver), opened as Qt XArchive
 * opens it (diskimages/xmsa.h; the scan engine's src/scan/xx_scan_floppy.c
 * follows the same rules):
 *   +0   u16 BE  0x0E0F
 *   +2   u16 BE  sectors per track, 1..36
 *   +4   u16 BE  sides - 1, 0..1
 *   +6   u16 BE  first track
 *   +8   u16 BE  last track, first <= last <= 85
 *   +10  for each track and side: u16 BE length, then that many bytes. A
 *        track of sectors * 512 bytes is stored as it is; a shorter one is
 *        RLE packed: 0xE5, value, u16 BE run length; every other byte is
 *        literal.
 * The file is an MSA when every length word is 1..track size and its data
 * lies inside the file; the bytes after the last track are an overlay. Its
 * single member "msa-content" is the decoded disk image, decoded track by
 * track while it is extracted. A run that is empty or leaves the track, or a
 * track that does not decode to its exact size, fails the member.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/atari_st_msa/xx_atari_st_msa.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"

#define MSA_HEADER 10U
#define MSA_SECTOR 512U
#define MSA_MAX_SECTORS 36U
#define MSA_MAX_TRACK 85U

typedef struct msa_geometry {
    uint32_t track_size, tracks;
    int64_t end;
} msa_geometry;

/* The header and the chain of track length words. */
static bool msa_geometry_read(Abstractformat *f, msa_geometry *g, xx_pd_struct *pd)
{
    uint8_t h[MSA_HEADER], w[2];
    uint32_t sectors, sides, first, last, i;
    int64_t size = pm_available(f), at = MSA_HEADER;
    if (size < (int64_t)MSA_HEADER || !pm_read(f, 0, h, sizeof(h)) || h[0] != 0x0e || h[1] != 0x0f) return false;
    sectors = xx_data_get_u16(h + 2, 2, 0, true);
    sides = xx_data_get_u16(h + 4, 2, 0, true);
    first = xx_data_get_u16(h + 6, 2, 0, true);
    last = xx_data_get_u16(h + 8, 2, 0, true);
    if (!sectors || sectors > MSA_MAX_SECTORS || sides > 1 || first > last || last > MSA_MAX_TRACK) return false;
    g->track_size = sectors * MSA_SECTOR;
    g->tracks = (last - first + 1U) * (sides + 1U);
    for (i = 0; i < g->tracks; ++i) {
        uint32_t length;
        if ((pd && xx_pd_is_stopped(pd)) || at + 2 > size || !pm_read(f, at, w, sizeof(w))) return false;
        length = xx_data_get_u16(w, 2, 0, true);
        at += 2;
        if (!length || length > g->track_size || (int64_t)length > size - at) return false;
        at += length;
    }
    g->end = at;
    return true;
}

static bool msa_write(xx_io_device *output, const uint8_t *p, size_t n)
{
    while (output && n) {
        ssize_t amount = xx_io_write(output, p, n);
        if (amount <= 0 || (size_t)amount > n) return false;
        p += amount;
        n -= (size_t)amount;
    }
    return true;
}

/* Decode the tracks in file order into one image. */
static bool msa_read_all(Abstractformat *f, pm_member *m, xx_io_device *output, xx_pd_struct *pd)
{
    msa_geometry g;
    uint8_t *packed = NULL, *track = NULL, w[2];
    int64_t at = MSA_HEADER;
    uint32_t i;
    bool ok = false;
    if (!msa_geometry_read(f, &g, pd) || (int64_t)g.tracks * g.track_size != m->size) return false;
    packed = (uint8_t *)xx_mem_alloc(g.track_size);
    track = (uint8_t *)xx_mem_alloc(g.track_size);
    if (!packed || !track) goto done;
    for (i = 0; i < g.tracks; ++i) {
        const uint8_t *data = packed;
        uint32_t length;
        if ((pd && xx_pd_is_stopped(pd)) || !pm_read(f, at, w, sizeof(w))) goto done;
        length = xx_data_get_u16(w, 2, 0, true);
        at += 2;
        if (!length || length > g.track_size || !pm_read(f, at, packed, length)) goto done;
        if (length != g.track_size) {
            uint32_t read = 0, written = 0;
            while (read < length) {
                uint8_t value = packed[read++];
                uint32_t count = 1;
                if (value == 0xe5) {
                    if (length - read < 3U) goto done;
                    value = packed[read];
                    count = xx_data_get_u16(packed + read + 1U, 2, 0, true);
                    read += 3U;
                }
                if (!count || count > g.track_size - written) goto done;
                xx_rt_memset(track + written, value, count);
                written += count;
            }
            if (written != g.track_size) goto done;
            data = track;
        }
        if (!msa_write(output, data, g.track_size)) goto done;
        at += length;
    }
    ok = true;
done:
    xx_mem_free(packed);
    xx_mem_free(track);
    return ok;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    msa_geometry g;
    pm_member *m;
    if (!msa_geometry_read(f, &g, pd) || !pm_add(f, s, "msa-content", MSA_HEADER, 0)) return false;
    m = &s->items[0];
    if (!(m->display_name = xx_str_dup("msa-content"))) return false;
    m->size = (int64_t)g.tracks * g.track_size;
    m->packed_size = g.end - (int64_t)MSA_HEADER;
    m->read_all = msa_read_all;
    s->size = g.end;
    return true;
}

void xx_atari_st_msa_init(xx_atari_st_msa *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_ATARI_ST_MSA, "msa")
xx_atari_st_msa *xx_atari_st_msa_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_atari_st_msa, r, xx_atari_st_msa_init, d, b)
void xx_atari_st_msa_destroy(xx_atari_st_msa *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_atari_st_msa_free(xx_atari_st_msa *r)
{
    if (r) {
        xx_atari_st_msa_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_atari_st_msa_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_atari_st_msa_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
