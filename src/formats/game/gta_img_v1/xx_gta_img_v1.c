/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * GTA III / Vice City IMG archives, version 1: a headerless directory file
 * (<name>.dir) and the data file beside it (<name>.img). The VER2 single-file
 * form of San Andreas has its own reader (game/gta_img).
 *
 *   .dir  N entries of 32 bytes, no header and no magic:
 *         +0  u32 LE  offset in 2048-byte sectors
 *         +4  u32 LE  size in 2048-byte sectors
 *         +8  char[24] name, NUL terminated unless it fills all 24 bytes;
 *             bytes after the NUL are writer garbage and are ignored.
 *   .img  raw sectors; member i is img[offset * 2048, (offset + size) * 2048).
 *
 * The reader opens the .dir (it has nothing else to recognise it by, so the
 * file must be named *.dir and its companion must exist) and reads member
 * bytes from the companion on demand: an .img is commonly several hundred MB,
 * so it is never loaded. Without the companion the directory is rejected with
 * an error naming the missing file instead of listing members that cannot be
 * extracted.
 */
#include "xxfclib/formats/game/gta_img_v1/xx_gta_img_v1.h"
#include "../../xx_legacy_archive.h"
#include "../../xx_archive_output_name.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/strings/xx_string.h"
#include <string.h>

#define GTA1_ENTRY 32U
#define GTA1_SECTOR 2048U
#define GTA1_NAME 24U

typedef struct gta1_companion {
    xx_io_device *device;
    size_t refs;
} gta1_companion;

static void gta1_companion_release(void *p)
{
    gta1_companion *c = (gta1_companion *)p;
    if (!c || !c->refs) return;
    if (--c->refs) return;
    if (c->device) xx_io_close(c->device);
    xx_mem_free(c);
}

/* Per member: the shared companion and the member's byte offset in it. The
 * member's own offset stays -1 (as for decoded members): its bytes are not
 * in the .dir, and record consumers must not read them from there. */
typedef struct gta1_slice {
    gta1_companion *companion;
    int64_t at;
} gta1_slice;

static void gta1_slice_free(void *p)
{
    gta1_slice *slice = (gta1_slice *)p;
    if (!slice) return;
    gta1_companion_release(slice->companion);
    xx_mem_free(slice);
}

static bool gta1_read(Abstractformat *f, pm_member *m, uint64_t at, void *buffer, size_t amount, xx_pd_struct *pd)
{
    gta1_slice *slice = m ? (gta1_slice *)m->context : NULL;
    (void)f;
    if (!slice || !slice->companion || !slice->companion->device || (!buffer && amount) || at > (uint64_t)m->size || amount > (uint64_t)m->size - at ||
        (pd && xx_pd_is_stopped(pd)))
        return false;
    return !amount || xx_io_read_at(slice->companion->device, slice->at + (int64_t)at, buffer, amount);
}

static bool gta1_has_dir_extension(const char *path)
{
    size_t n = path ? strlen(path) : 0;
    return n > 4U && path[n - 4U] == '.' && (path[n - 3U] | 0x20) == 'd' && (path[n - 2U] | 0x20) == 'i' && (path[n - 1U] | 0x20) == 'r';
}

/* The companion: same path with the extension replaced by .img / .IMG. */
static xx_io_device *gta1_open_companion(const char *path)
{
    static const char *const ext[] = {".img", ".IMG", ".Img"};
    size_t n = strlen(path), k;
    char *name = (char *)xx_mem_alloc(n + 1U);
    xx_io_device *d = NULL;
    if (!name) return NULL;
    for (k = 0; k < sizeof(ext) / sizeof(ext[0]) && !d; ++k) {
        memcpy(name, path, n - 4U);
        memcpy(name + n - 4U, ext[k], 5U);
        d = xx_io_file_open(name, "rb");
    }
    xx_mem_free(name);
    return d;
}

/* A 24-byte name field: printable bytes up to the first NUL (or all 24). */
static bool gta1_name(const uint8_t *field, char *out)
{
    uint32_t i;
    for (i = 0; i < GTA1_NAME && field[i]; ++i) {
        if (field[i] < 0x20U || field[i] > 0x7EU) return false;
        out[i] = (char)field[i];
    }
    out[i] = 0;
    return i != 0;
}

static bool gta1_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    const char *path = f->device ? xx_io_source_path(f->device) : NULL;
    const xx_var *limit = ac_option(f, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    gta1_companion *c;
    int64_t img_size;
    uint32_t count, i;
    uint64_t data = 0;
    if (b->n < GTA1_ENTRY || b->n % GTA1_ENTRY || !gta1_has_dir_extension(path)) return false;
    count = b->n / GTA1_ENTRY;
    if (count > AC_MAX_MEMBERS) return false;
    /* The directory alone must already look right before the companion is
     * opened: printable names and sector counts below 2^32 bytes. */
    for (i = 0; i < count; ++i) {
        const uint8_t *e = b->p + i * GTA1_ENTRY;
        char name[GTA1_NAME + 1U];
        uint64_t at = xx_data_get_u32(e, 4, 0, false), size = xx_data_get_u32(e + 4, 4, 0, false);
        if (!gta1_name(e + 8, name) || at > UINT32_MAX / GTA1_SECTOR || size > UINT32_MAX / GTA1_SECTOR) return false;
        data |= size;
    }
    if (!data) return false;
    c = (gta1_companion *)xx_mem_alloc(sizeof(*c));
    if (!c) return false;
    xx_mem_zero(c, sizeof(*c));
    c->refs = 1U; /* held by the parser until the members take over */
    c->device = gta1_open_companion(path);
    if (!c->device) {
        gta1_companion_release(c);
        return ac_error(b, "GTA IMG v1 directory: the companion .img is not beside the .dir");
    }
    img_size = xx_io_total_size(c->device);
    for (i = 0; i < count; ++i) {
        const uint8_t *e = b->p + i * GTA1_ENTRY;
        uint64_t at = (uint64_t)xx_data_get_u32(e, 4, 0, false) * GTA1_SECTOR;
        uint64_t size = (uint64_t)xx_data_get_u32(e + 4, 4, 0, false) * GTA1_SECTOR;
        char name[GTA1_NAME + 1U];
        gta1_slice *slice;
        pm_member *m;
        if (!ac_poll(b) || img_size < 0 || at > (uint64_t)img_size || size > (uint64_t)img_size - at || (limit && size > xx_var_get_u64(limit))) {
            gta1_companion_release(c);
            return ac_error(b, "GTA IMG v1 member lies outside the companion .img");
        }
        (void)gta1_name(e + 8, name);
        xx_archive_flat_name(name);
        if (!ac_emit(f, s, b, "member", 0, 0)) {
            gta1_companion_release(c);
            return false;
        }
        slice = (gta1_slice *)xx_mem_alloc(sizeof(*slice));
        if (!slice) {
            gta1_companion_release(c);
            return false;
        }
        slice->companion = c;
        slice->at = (int64_t)at;
        ++c->refs;
        m = &s->items[s->count - 1U];
        m->offset = -1;
        m->size = m->packed_size = (int64_t)size;
        m->read_range = gta1_read;
        m->context = slice;
        m->free_context = gta1_slice_free;
        m->display_name = xx_str_dup(name);
        if (!m->display_name) {
            gta1_companion_release(c);
            return false;
        }
        xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
    }
    gta1_companion_release(c);
    return s->count != 0;
}
AC_PARSE(gta1_parse)
AC_DEFINE(gta_img_v1, XX_FILE_TYPE_GTA_IMG_V1, "dir")
