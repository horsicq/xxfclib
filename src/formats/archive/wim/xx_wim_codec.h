/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Chunk decoders and encoders for the Windows Imaging Format: XPRESS (Huffman
 * variant), LZX (WIM variant) and LZMS.  Private to the wim reader and writer.
 *
 * Every WIM chunk is an independent stream: nothing carries over from one
 * chunk to the next, so a decoder is reset per call and only its workspace is
 * reused.  A call either fills exactly out_size bytes or fails.
 */
#ifndef XXFCLIB_FORMAT_WIM_CODEC_H
#define XXFCLIB_FORMAT_WIM_CODEC_H

#include "xxfclib/xxfc_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The numbering is the one a solid resource header stores. */
#define XX_WIM_CODEC_NONE 0U
#define XX_WIM_CODEC_XPRESS 1U
#define XX_WIM_CODEC_LZX 2U
#define XX_WIM_CODEC_LZMS 3U

/* Largest chunk any decoder accepts.  LZX windows stop at 2^21; LZMS solid
 * chunks are 2^26 in every image Microsoft's tools write. */
#define XX_WIM_CODEC_MAX_CHUNK (1U << 27)

typedef struct xx_wim_codec xx_wim_codec;

xx_wim_codec *xx_wim_codec_create(unsigned method);
void xx_wim_codec_free(xx_wim_codec *codec);

/* Decode one chunk.  For LZX, window_size is the resource chunk size (a power
 * of two from 2^15 to 2^21); the other codecs ignore it. */
bool xx_wim_codec_decode(xx_wim_codec *codec, const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, uint32_t window_size);

/* Working memory of one decoder, for callers that budget it. */
size_t xx_wim_codec_memory(unsigned method);

/* Chunk encoders (XPRESS, LZX with a 32768-byte window, LZMS).  A chunk is
 * 1..32768 bytes and is coded on its own, as a non-solid WIM resource needs.
 * level is 1 (fastest) .. 100 (smallest), 0 picks the default (50). */
typedef struct xx_wim_encoder xx_wim_encoder;

/* Bytes xx_wim_encoder_create() allocates for this method and level; 0 for
 * an unknown method or level. */
size_t xx_wim_encoder_memory(unsigned method, unsigned level);
xx_wim_encoder *xx_wim_encoder_create(unsigned method, unsigned level);
void xx_wim_encoder_free(xx_wim_encoder *encoder);

/* Encode one chunk.  Returns the size of the stream written to out, or 0
 * when it does not fit in out_capacity (the caller then stores the chunk
 * raw).  The input is not modified. */
size_t xx_wim_encoder_encode(xx_wim_encoder *encoder, const uint8_t *in, size_t in_size, uint8_t *out, size_t out_capacity);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_FORMAT_WIM_CODEC_H */
