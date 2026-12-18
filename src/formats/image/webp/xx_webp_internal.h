/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Internal interface between the WebP container codec (xx_webp_codec.c) and
 * its two bitstream decoders: VP8L lossless (xx_webp_vp8l.c) and VP8 lossy
 * key frames (xx_webp_vp8.c).
 */

#ifndef XX_WEBP_INTERNAL_H
#define XX_WEBP_INTERNAL_H

#include "xxfclib/formats/image/xx_image_codec.h"

/* Reads the 5-byte VP8L header; false when it is not one. */
bool xx_webp_vp8l_info(const uint8_t *data, size_t size, uint32_t *width, uint32_t *height, bool *has_alpha);

/* Decodes a VP8L stream into width * height ARGB words (0xAARRGGBB, malloc'ed,
 * the caller frees).  headerless: the stream has no 5-byte header and the
 * size is given by the caller (the ALPH chunk).  When the data ends early the
 * decoded part is kept, *partial is set and the status is XX_IMAGE_OK as long
 * as at least one pixel was decoded. */
xx_image_status xx_webp_vp8l_decode(const uint8_t *data, size_t size, bool headerless, uint32_t *width, uint32_t *height, uint64_t max_pixels, uint32_t **argb,
                                    bool *partial);

/* Reads the VP8 frame header; false when it is not a VP8 key frame. */
bool xx_webp_vp8_info(const uint8_t *data, size_t size, uint32_t *width, uint32_t *height);

/* Decodes a VP8 key frame into width * height * 4 RGBA bytes with alpha 255
 * (malloc'ed, the caller frees). */
xx_image_status xx_webp_vp8_decode(const uint8_t *data, size_t size, uint32_t *width, uint32_t *height, uint64_t max_pixels, uint8_t **rgba);

#endif /* XX_WEBP_INTERNAL_H */
