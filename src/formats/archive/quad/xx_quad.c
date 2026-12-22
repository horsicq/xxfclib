/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. QUAD 1.12 single-stream reader over the native decoder. */
#include "xxfclib/formats/archive/quad/xx_quad.h"
#include "xxfclib/algo/quad_codec/xx_quad_codec.h"
#include "../../xx_legacy_archive.h"
/* A QUAD file is a LE32 plain size and one range-coded stream; it has no
 * magic, name or checksum. The decoder accepts it only when the stream is
 * consistent and ends exactly at the end of the file. */
static bool q_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t size;
    uint8_t *out;
    bool ok;
    if (!xx_quad_codec_plain_size(b->p, b->n, &size) || size > AC_MAX_BYTES) return false;
    /* The first of the five coder priming bytes is 0 in every file the encoder writes (it is shifted out
     * unused). The stream has no other fixed byte, so this is the only cheap guard against foreign files. */
    if (b->p[4]) return false;
    /* The reader is also probed on files of any name, and a tiny random file decodes consistently far too
     * often (5% of 9-byte, 1% of 11-byte files). An empty stream is nine zero bytes; the encoder's final
     * flush byte is 0, so a stream shorter than 16 bytes must end with it. Above that the chance is < 0.02%. */
    if (b->n == 9U) {
        unsigned i;
        for (i = 0; i < 9U; ++i) if (b->p[i]) return false;
    } else if (b->n < 16U && b->p[b->n - 1U]) return false;
    if (b->used > b->limit || (uint64_t)size + XX_QUAD_CODEC_WORKSPACE > b->limit - b->used) return false;
    out = ac_alloc(b, size);
    if (!out) return false;
    b->used += XX_QUAD_CODEC_WORKSPACE;
    ok = xx_quad_codec_decode(b->p, b->n, out, size, b->pd);
    b->used -= XX_QUAD_CODEC_WORKSPACE;
    if (!ok) {
        ac_release(b, out, size);
        return false;
    }
    return ac_memory(f, s, b, "decoded.bin", out, size, b->n - 4U, 1);
}
AC_PARSE(q_parse)
AC_DEFINE(quad, XX_FILE_TYPE_QUAD, "quad")
