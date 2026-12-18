/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * @file xx_image_blocks.h
 * @brief Shared GPU texture decoders for the image codecs (private header).
 *
 * One place for the block-compressed texture formats that many containers
 * (DDS, KTX, KTX2, PVR, PKM, ASTC, VTF, BNTX, Godot, ...) carry:
 *
 *   BC1..BC7 (S3TC / RGTC / BPTC), ETC1, ETC2, EAC, ASTC (2D, LDR profile),
 *   PVRTC1 2 bpp / 4 bpp,
 *
 * plus a small table-driven unpacker for uncompressed pixel layouts and the
 * Nintendo GX tiled formats (TPL, GVR).  Everything decodes to straight-alpha
 * RGBA8, top row first.  All functions are reentrant and never read outside
 * the sizes they are given.
 *
 * Conventions for data that is not a colour:
 *   - one-channel formats (BC4, EAC R11, R8, ...) become grey (r = g = b);
 *   - two-channel formats (BC5, EAC RG11, RG8) become (r, g, 0, 255);
 *   - signed normalised values map -1..1 to 0..255 (the absent blue of signed
 *     BC5 / EAC RG11 is 128, the signed zero);
 *   - float formats (BC6H, half / float pixels) are clamped to 0..1, no tone mapping.
 */

#ifndef XXFCLIB_FORMAT_IMAGE_BLOCKS_H
#define XXFCLIB_FORMAT_IMAGE_BLOCKS_H

#include "xxfclib/formats/image/xx_image_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Block-compressed formats.  ASTC footprints are XX_IMAGE_BLOCK_ASTC_4x4 + index
 *  in the order of xx_image_block_astc(). */
typedef enum xx_image_block_format {
    XX_IMAGE_BLOCK_NONE = 0,
    XX_IMAGE_BLOCK_BC1,         /**< DXT1, 1-bit alpha when colour0 <= colour1 */
    XX_IMAGE_BLOCK_BC1_RGB,     /**< DXT1, always opaque */
    XX_IMAGE_BLOCK_BC2,         /**< DXT3 */
    XX_IMAGE_BLOCK_BC3,         /**< DXT5 */
    XX_IMAGE_BLOCK_BC4U,        /**< RGTC1 / ATI1 */
    XX_IMAGE_BLOCK_BC4S,
    XX_IMAGE_BLOCK_BC5U,        /**< RGTC2 / ATI2 */
    XX_IMAGE_BLOCK_BC5S,
    XX_IMAGE_BLOCK_BC6H_UF,     /**< BPTC unsigned float */
    XX_IMAGE_BLOCK_BC6H_SF,     /**< BPTC signed float */
    XX_IMAGE_BLOCK_BC7,         /**< BPTC */
    XX_IMAGE_BLOCK_ETC1,
    XX_IMAGE_BLOCK_ETC2_RGB,
    XX_IMAGE_BLOCK_ETC2_RGB_A1, /**< punch-through alpha */
    XX_IMAGE_BLOCK_ETC2_RGBA,   /**< EAC alpha + ETC2 RGB */
    XX_IMAGE_BLOCK_EAC_R11U,
    XX_IMAGE_BLOCK_EAC_R11S,
    XX_IMAGE_BLOCK_EAC_RG11U,
    XX_IMAGE_BLOCK_EAC_RG11S,
    XX_IMAGE_BLOCK_PVRTC1_2BPP, /**< power-of-two sizes only */
    XX_IMAGE_BLOCK_PVRTC1_4BPP,
    XX_IMAGE_BLOCK_ASTC_4x4,
    XX_IMAGE_BLOCK_ASTC_5x4,
    XX_IMAGE_BLOCK_ASTC_5x5,
    XX_IMAGE_BLOCK_ASTC_6x5,
    XX_IMAGE_BLOCK_ASTC_6x6,
    XX_IMAGE_BLOCK_ASTC_8x5,
    XX_IMAGE_BLOCK_ASTC_8x6,
    XX_IMAGE_BLOCK_ASTC_8x8,
    XX_IMAGE_BLOCK_ASTC_10x5,
    XX_IMAGE_BLOCK_ASTC_10x6,
    XX_IMAGE_BLOCK_ASTC_10x8,
    XX_IMAGE_BLOCK_ASTC_10x10,
    XX_IMAGE_BLOCK_ASTC_12x10,
    XX_IMAGE_BLOCK_ASTC_12x12,
    XX_IMAGE_BLOCK_COUNT
} xx_image_block_format;

/** Flag for xx_image_block_decode: ASTC sRGB decode (endpoints expand with 0x80). */
#define XX_IMAGE_BLOCK_SRGB 0x0001U

/** The ASTC format of a 2D footprint, XX_IMAGE_BLOCK_NONE when it is not one of the 14. */
xx_image_block_format xx_image_block_astc(unsigned block_width, unsigned block_height);
/** Block footprint in pixels and bytes per block (PVRTC: 4x4 or 8x4 words of 8 bytes). */
void xx_image_block_dims(xx_image_block_format format, unsigned *block_width, unsigned *block_height, unsigned *block_bytes);
/** Display name ("BC7", "ETC2 RGBA8", "ASTC 6x6", ...). */
const char *xx_image_block_name(xx_image_block_format format);
/** True when the format stores alpha. */
bool xx_image_block_has_alpha(xx_image_block_format format);
/** Stored bytes of one width x height level; 0 when the size is not valid for
 *  the format (zero, or PVRTC with a non power-of-two side). */
uint64_t xx_image_block_data_size(xx_image_block_format format, uint32_t width, uint32_t height);
/** Decodes one level into @p rgba (width * height * 4 bytes).  Needs
 *  xx_image_block_data_size() bytes; XX_IMAGE_ERR_CORRUPT when @p size is
 *  smaller, XX_IMAGE_ERR_UNSUPPORTED for an invalid size / format. */
xx_image_status xx_image_block_decode(xx_image_block_format format, const uint8_t *data, size_t size, uint32_t width, uint32_t height, uint32_t flags,
                                      uint8_t *rgba);

/* ---- single blocks (16 RGBA pixels, row-major, 64 bytes) ----------------- */

void xx_image_bc1_block(const uint8_t *src, uint8_t *rgba, bool opaque);
void xx_image_bc2_block(const uint8_t *src, uint8_t *rgba);
void xx_image_bc3_block(const uint8_t *src, uint8_t *rgba);
void xx_image_bc4_block(const uint8_t *src, uint8_t *rgba, bool is_signed);
void xx_image_bc5_block(const uint8_t *src, uint8_t *rgba, bool is_signed);
void xx_image_bc6h_block(const uint8_t *src, uint8_t *rgba, bool is_signed);
void xx_image_bc7_block(const uint8_t *src, uint8_t *rgba);
void xx_image_etc1_block(const uint8_t *src, uint8_t *rgba);
void xx_image_etc2_rgb_block(const uint8_t *src, uint8_t *rgba, bool punchthrough);
void xx_image_etc2_rgba_block(const uint8_t *src, uint8_t *rgba);
void xx_image_eac_r11_block(const uint8_t *src, uint8_t *rgba, bool is_signed);
void xx_image_eac_rg11_block(const uint8_t *src, uint8_t *rgba, bool is_signed);
/** One ASTC block into block_width * block_height RGBA pixels (row-major).
 *  Illegal encodings and HDR blocks give the LDR error colour (opaque magenta). */
void xx_image_astc_block(const uint8_t *src, unsigned block_width, unsigned block_height, bool srgb, uint8_t *rgba);

/* ---- uncompressed layouts ------------------------------------------------ */

#define XX_IMAGE_LAYOUT_UNORM 0   /**< channels are bit fields of one little-endian word of `bytes` bytes (up to 8) */
#define XX_IMAGE_LAYOUT_SNORM 1   /**< the same, fields are signed */
#define XX_IMAGE_LAYOUT_HALF 2    /**< channels are 16-bit floats; shift[] is the channel index, bits[] 16 or 0 */
#define XX_IMAGE_LAYOUT_FLOAT 3   /**< channels are 32-bit floats; shift[] is the channel index, bits[] 32 or 0 */

#define XX_IMAGE_LAYOUT_GREY 0x01U       /**< g and b copy r */
#define XX_IMAGE_LAYOUT_BIG_ENDIAN 0x02U /**< the word (UNORM / SNORM) or each float is big-endian */

/** One uncompressed pixel layout; channel order is R, G, B, A.  bits 0 = the
 *  channel is absent (colour 0, alpha 255). */
typedef struct xx_image_layout {
    uint8_t bytes;    /**< bytes per pixel */
    uint8_t kind;     /**< XX_IMAGE_LAYOUT_* */
    uint8_t flags;
    uint8_t shift[4]; /**< bit offset in the word, or channel index for floats */
    uint8_t bits[4];  /**< field width, 0..16 (UNORM / SNORM) */
} xx_image_layout;

/** Unpacks width x height pixels; rows are @p stride bytes apart (>= width * bytes).
 *  XX_IMAGE_ERR_CORRUPT when @p size is too small. */
xx_image_status xx_image_layout_unpack(const xx_image_layout *layout, const uint8_t *data, size_t size, uint32_t width, uint32_t height, size_t stride,
                                       uint8_t *rgba);
/** Builds a layout of equal-sized channels stored one after another.  @p order
 *  names them: 'r' 'g' 'b' 'a', 'l' (grey: r with g = b = r), 'x' (ignored);
 *  @p element_bytes is 1 or 2 for UNORM / SNORM, 2 for HALF, 4 for FLOAT.
 *  @p big_endian applies to elements wider than a byte.  False when invalid. */
bool xx_image_layout_channels(xx_image_layout *layout, const char *order, unsigned element_bytes, unsigned kind, bool big_endian);
/** Float sample (bits of an IEEE half / single) to 0..255, clamped. */
uint8_t xx_image_half_to_u8(uint16_t half_bits);
uint8_t xx_image_float_to_u8(uint32_t float_bits);

/* ---- Nintendo GX (GameCube / Wii) tiled textures ------------------------- */

typedef enum xx_image_gx_format {
    XX_IMAGE_GX_I4 = 0,
    XX_IMAGE_GX_I8 = 1,
    XX_IMAGE_GX_IA4 = 2,
    XX_IMAGE_GX_IA8 = 3,
    XX_IMAGE_GX_RGB565 = 4,
    XX_IMAGE_GX_RGB5A3 = 5,
    XX_IMAGE_GX_RGBA8 = 6,
    XX_IMAGE_GX_CI4 = 8,
    XX_IMAGE_GX_CI8 = 9,
    XX_IMAGE_GX_CI14X2 = 10,
    XX_IMAGE_GX_CMPR = 14
} xx_image_gx_format;

/** Stored bytes of one level, 0 for an unknown format. */
uint64_t xx_image_gx_data_size(unsigned format, uint32_t width, uint32_t height);
/** GX palette entry (big-endian 16-bit; format 0 IA8, 1 RGB565, 2 RGB5A3) to 0xRRGGBBAA. */
uint32_t xx_image_gx_palette_color(unsigned palette_format, uint16_t value);
/** Decodes one level.  @p palette (0xRRGGBBAA, @p palette_count entries) is
 *  used by the CI formats; indices past it are transparent black. */
xx_image_status xx_image_gx_decode(unsigned format, const uint8_t *data, size_t size, uint32_t width, uint32_t height, const uint32_t *palette,
                                   uint32_t palette_count, uint8_t *rgba);

/* ---- one texel format for the containers --------------------------------- */

/** A container's pixel format: a block format, or (block == NONE) a layout. */
typedef struct xx_image_texel_format {
    xx_image_block_format block;
    uint32_t block_flags; /**< XX_IMAGE_BLOCK_SRGB */
    xx_image_layout layout;
} xx_image_texel_format;

/** Stored bytes of one level; uncompressed rows are padded to @p row_align bytes (0 / 1 = none). 0 = invalid. */
uint64_t xx_image_texel_level_size(const xx_image_texel_format *format, uint32_t width, uint32_t height, unsigned row_align);
/** Checks the size limits (each frame and all frames together against
 *  max_pixels) and the data length, then appends the decoded level as a frame. */
xx_image_status xx_image_texel_decode_frame(xx_image *image, const xx_image_texel_format *format, const uint8_t *data, size_t size, uint32_t width,
                                            uint32_t height, unsigned row_align, const xx_image_load_options *options);
/** Fills image->info (alpha, compression, bits, colour model) from the format. */
void xx_image_texel_describe(xx_image *image, const xx_image_texel_format *format);

/** Layout initialiser: bytes, kind, flags, then shift and bits of r, g, b, a. */
#define XX_IMAGE_LAYOUT_INIT(bytes, kind, flags, rs, rb, gs, gb, bs, bb, as, ab) \
    {(bytes), (kind), (flags), {(rs), (gs), (bs), (as)}, {(rb), (gb), (bb), (ab)}}

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_FORMAT_IMAGE_BLOCKS_H */
