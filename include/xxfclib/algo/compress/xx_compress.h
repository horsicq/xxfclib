/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/** @file xx_compress.h @brief Unix compress (.Z) LZW decoder. */

#ifndef XXFCLIB_ALGO_COMPRESS_H
#define XXFCLIB_ALGO_COMPRESS_H

#include "xxfclib/io/xx_io.h"
#include "xxfclib/data/xx_pd.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_COMPRESS_MAGIC0 UINT8_C(0x1f)
#define XX_COMPRESS_MAGIC1 UINT8_C(0x9d)

/** Return true when @p data begins with a structurally plausible .Z header. */
XXFC_API bool xx_compress_has_header(const uint8_t *data, size_t size);

/**
 * Decode one Unix compress transport range into @p destination.
 *
 * @p source_offset and @p source_size describe the complete stream, including
 * the three-byte 0x1f 0x9d flags header.  The format has no end mark, length or
 * checksum.  Like compress and gzip, the decoder ends when fewer bits are left
 * than the next code needs, and ignores those bits.  CLEAR codes are accepted
 * anywhere, also repeated, first and last.  A code that is not in the table is
 * an error, so a cut or damaged stream is only noticed by chance.
 *
 * A table limit of 9 bits (flags & 0x1f) exists in two forms.  gzip, uncompress
 * and 7-Zip go on with 10-bit codes when the table is full and read no other
 * form; "compress -b 9" of ncompress 5.0 writes 9-bit codes to the end.  The
 * first form is used when the stream decodes that way, else the second.  With
 * only a few codes behind the full table a stream of the second form can decode
 * in the first one too, and then its last bytes are wrong.
 *
 * The number of plaintext bytes is stored in @p output_size when it is
 * non-NULL, or -1 on failure; part of the output may have been written then.
 */
XXFC_API bool xx_compress_decode_device(xx_io_device *source, int64_t source_offset, int64_t source_size, xx_io_device *destination, int64_t *output_size,
                                        xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_ALGO_COMPRESS_H */
