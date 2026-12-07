/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */

#include "xxfclib/formats/image/bmp/xx_bmp_rle.h"

static uint8_t nibble(uint8_t pair, uint32_t index)
{
    return index & 1u ? pair & 15u : pair >> 4u;
}

bool xx_bmp_decode_rle(const uint8_t *source, size_t size, bool rle4, uint32_t width,
                       uint32_t height, uint8_t *indices, uint8_t *defined)
{
    if (!source || !indices || !width || height > SIZE_MAX / width) return false;
    size_t position = 0u;
    uint32_t x = 0u, y = 0u;
    while (size - position >= 2u && y < height) {
        uint8_t count = source[position++];
        uint8_t value = source[position++];
        if (count) {
            for (uint32_t i = 0u; i < count && x < width; ++i, ++x) {
                size_t pixel = (size_t)y * width + x;
                indices[pixel] = rle4 ? nibble(value, i) : value;
                if (defined) defined[pixel] = 1u;
            }
        } else if (value == 0u) {
            x = 0u;
            ++y;
        } else if (value == 1u) {
            return true;
        } else if (value == 2u) {
            if (size - position < 2u) break;
            uint32_t dx = source[position++], dy = source[position++];
            if (dy >= height - y) break;
            x = x < width && dx < width - x ? x + dx : width;
            y += dy;
        } else {
            size_t bytes = rle4 ? (value + 1u) / 2u : value;
            if (bytes > size - position) return false;
            for (uint32_t i = 0u; i < value && x < width; ++i, ++x) {
                size_t pixel = (size_t)y * width + x;
                indices[pixel] = rle4 ? nibble(source[position + i / 2u], i) : source[position + i];
                if (defined) defined[pixel] = 1u;
            }
            position += bytes;
            if ((bytes & 1u) && position < size) ++position;
        }
    }
    return true; /* Some files omit the final end-of-bitmap escape. */
}
