/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. GRZipII single-stream reader over the native decoder. */
#include "xxfclib/formats/archive/grzip/xx_grzip.h"
#include "xxfclib/algo/grzip_codec/xx_grzip_codec.h"
#include "../../xx_legacy_archive.h"
/* Signature, then CRC-protected blocks to the end of the file. The format
 * stores no name and no plain-data checksum: the member is the concatenation
 * of all blocks (possibly empty), accepted only when every header and payload
 * CRC matches and every stage yields the lengths its header declares. */
static bool gr_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint64_t total = 0, workspace = 0;
    uint8_t *out;
    bool ok;
    if (!xx_grzip_codec_scan(b->p, b->n, &total, &workspace) || total > AC_MAX_BYTES) return false;
    if (b->used > b->limit || workspace > b->limit - b->used || total > b->limit - b->used - workspace)
        return ac_error(b, "decoder workspace exceeds archive memory limit");
    out = ac_alloc(b, (uint32_t)total);
    if (!out) return false;
    b->used += workspace;
    ok = xx_grzip_codec_decode(b->p, b->n, out, (size_t)total, b->pd);
    b->used -= workspace;
    if (!ok) {
        ac_release(b, out, (uint32_t)total);
        return false;
    }
    return ac_memory(f, s, b, "decoded.bin", out, (uint32_t)total, b->n - 12U, 1);
}
AC_PARSE(gr_parse)
AC_DEFINE(grzip, XX_FILE_TYPE_GRZIP, "grz")
