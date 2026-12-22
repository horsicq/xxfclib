/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Original LPAQ revision framing; RAM-only native decoder (algo/lpaq). */
/* Request POSIX before any header; a strict -std=c11 hides it otherwise. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "xxfclib/formats/archive/lpaq5/xx_lpaq5.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/lpaq/xx_lpaq.h"
/* The level digit sets the model's table sizes (about 3 MiB << level); the tables count against the
 * operation's memory limit like the decoder workspace always did. */
static bool lp_decode(ac_blob *b, uint8_t *out, uint32_t size)
{
    uint64_t need = xx_lpaq_memory_required(5, (unsigned)(b->p[3] - '0')), budget;
    xx_lpaq_status st;
    if (b->used > b->limit) return ac_error(b, "decoder workspace exceeds archive memory limit");
    budget = b->limit - b->used;
    if (!need || need > budget) return ac_error(b, "LPAQ level needs more memory than the archive memory limit");
    st = xx_lpaq_decode_status(5, b->p, b->n, out, size, b->pd);
    if (st == XX_LPAQ_OK) return true;
    if (st == XX_LPAQ_NO_MEMORY) return ac_error(b, "LPAQ model tables could not be allocated");
    if (st != XX_LPAQ_STOPPED && ac_poll(b)) ac_error(b, "LPAQ stream is damaged, truncated or not a standard build");
    return false;
}
static bool lp_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t size;
    uint8_t *out;
    if (b->n < 9 || b->p[0] != 'p' || b->p[1] != 'Q' || b->p[2] != 5 || b->p[3] < '0' || b->p[3] > '9') return false;
    size = xx_data_get_u32(b->p + 4, 4, 0, true);
    if (size > AC_MAX_BYTES) return false;
    out = ac_alloc(b, size);
    if (!out) return false;
    if (!lp_decode(b, out, size)) {
        ac_release(b, out, size);
        return false;
    }
    return ac_memory(f, s, b, "decoded.bin", out, size, b->n - 8, 1);
}
AC_PARSE(lp_parse)
AC_DEFINE(lpaq5, XX_FILE_TYPE_LPAQ5, "lpaq5")
