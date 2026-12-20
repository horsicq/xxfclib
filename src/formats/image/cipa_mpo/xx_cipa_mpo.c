/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * CIPA Multi-Picture Object: validates the file with the checks the image codec uses
 * (xx_cipa_mpo_format.h) and carves it as one member.  Pixel decoding is the image
 * codec's job (xx_mpo_codec.c).
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/image/cipa_mpo/xx_cipa_mpo.h"
#include "../../xx_payload_members.h"
#include "xx_cipa_mpo_format.h"

/* Walks the JPEG markers before the first SOF/SOS on the device (EXIF APP1
 * segments of up to 64 KiB usually come first, so a fixed-size header window
 * misses the MP index) and parses the first APP2 "MPF\0" segment.  A file is
 * an MPO only when its MP index declares more than one image and at least two
 * of them lie inside the file: a plain JPEG with a one-image MP index stays a
 * JPEG. */
static bool mpo_reader_index(Abstractformat *f, int64_t total, mpo_info *mi, xx_pd_struct *pd)
{
    uint8_t m[4], *seg;
    int64_t at = 2;
    unsigned segments = 0;
    if (total < 16 || !pm_read(f, 0, m, 2) || m[0] != 0xFF || m[1] != 0xD8) return false;
    while (at + 4 <= total && segments++ < 4096) {
        unsigned marker, len;
        uint32_t declared;
        bool ok;
        if ((pd && xx_pd_is_stopped(pd)) || !pm_read(f, at, m, 4) || m[0] != 0xFF) return false;
        marker = m[1];
        if (marker == 0xFF) {
            ++at;
            continue;
        }
        if (marker == 0xDA || (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC)) return false;
        len = ((unsigned)m[2] << 8) | m[3];
        if (len < 2 || at + 2 + (int64_t)len > total) return false;
        if (marker != 0xE2 || len < 2 + 4 + 8) {
            at += 2 + (int64_t)len;
            continue;
        }
        seg = (uint8_t *)xx_mem_alloc(len - 2U);
        if (!seg) return false;
        if (!pm_read(f, at + 4, seg, len - 2U)) {
            xx_mem_free(seg);
            return false;
        }
        if (xx_rt_memcmp(seg, "MPF\0", 4) != 0) {
            xx_mem_free(seg);
            at += 2 + (int64_t)len;
            continue;
        }
        ok = mpo_parse_mpf(seg + 4, len - 6U, (uint64_t)at + 8U, (uint64_t)total, mi, &declared) && declared >= 2U && mi->count >= 2U;
        xx_mem_free(seg);
        return ok;
    }
    return false;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t total = pm_available(f);
    uint64_t end = 0;
    unsigned k;
    mpo_info mi;
    if (total <= 0 || (pd && xx_pd_is_stopped(pd)) || !mpo_reader_index(f, total, &mi, pd)) return false;
    for (k = 0; k < mi.count; ++k)
        if (mi.offset[k] + mi.size[k] > end) end = mi.offset[k] + mi.size[k];
    if (!end || end > (uint64_t)total || !pm_add(f, s, "picture.bin", 0, (int64_t)end)) return false;
    s->size = (int64_t)end;
    return true;
}

void xx_cipa_mpo_init(xx_cipa_mpo *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_CIPA_MPO, "mpo")
xx_cipa_mpo *xx_cipa_mpo_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_cipa_mpo, r, xx_cipa_mpo_init, d, b)
void xx_cipa_mpo_destroy(xx_cipa_mpo *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_cipa_mpo_free(xx_cipa_mpo *r)
{
    if (r) {
        xx_cipa_mpo_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_cipa_mpo_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_cipa_mpo_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
