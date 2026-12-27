/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xx_scan_types_internal.h"

#define XX_SCAN_JPEG_MIN_SIZE 20
#define XX_SCAN_JPEG_MAX_CHUNKS 65536U

typedef struct xx_scan_jpeg_reader {
    xx_io_device *device;
    int64_t size;
    int64_t start;
    size_t filled;
    uint8_t data[4096];
} xx_scan_jpeg_reader;

static int xx_scan_jpeg_byte(xx_scan_jpeg_reader *reader, int64_t offset)
{
    if (offset < 0 || offset >= reader->size) return -1;
    if (offset < reader->start || offset - reader->start >= (int64_t)reader->filled) {
        int64_t left = reader->size - offset;
        reader->start = offset;
        reader->filled = left < (int64_t)sizeof(reader->data) ? (size_t)left : sizeof(reader->data);
        if (!xx_io_read_at(reader->device, offset, reader->data, reader->filled)) {
            reader->filled = 0U;
            return -1;
        }
    }
    return reader->data[offset - reader->start];
}

/* XJpeg::isValid: the segments follow each other from SOI, and the entropy
 * coded data after a scan header, up to EOI. A stream cut before EOI, or data
 * that only starts with FF D8 FF, is no JPEG file. Returns the offset past
 * EOI, or -1. */
int64_t xx_scan_jpeg_size(xx_io_device *device, int64_t size, xx_pd_struct *pd)
{
    xx_scan_jpeg_reader reader;
    int64_t offset = 0;
    uint32_t chunks = 0U;
    if (size < XX_SCAN_JPEG_MIN_SIZE) return -1;
    reader.device = device;
    reader.size = size;
    reader.start = 0;
    reader.filled = 0U;
    while (!xx_pd_is_stopped(pd)) {
        int64_t length = 2;
        int id;
        if (xx_scan_jpeg_byte(&reader, offset) != 0xff) return -1;
        id = xx_scan_jpeg_byte(&reader, offset + 1);
        if (id <= 0 || id == 0xff) return -1;
        if (id != 0x01 && (id < 0xd0 || id > 0xd9)) {
            int high = xx_scan_jpeg_byte(&reader, offset + 2), low = xx_scan_jpeg_byte(&reader, offset + 3);
            if (high < 0 || low < 0 || high * 256 + low < 2) return -1;
            length += high * 256 + low;
        }
        if (length > size - offset || chunks++ >= XX_SCAN_JPEG_MAX_CHUNKS) return -1;
        if (id == 0xd9) return offset + 2;
        offset += length;
        if (id == 0xda) {
            int64_t data = offset;
            for (;;) {
                int value = xx_scan_jpeg_byte(&reader, offset);
                int64_t at = offset + 1;
                if (value < 0) return -1;
                if (!(at & 0xfff) && xx_pd_is_stopped(pd)) return -1;
                if (value != 0xff) {
                    ++offset;
                    continue;
                }
                while ((value = xx_scan_jpeg_byte(&reader, at)) == 0xff) ++at;
                if (value < 0) return -1;
                if (value != 0 && (value < 0xd0 || value > 0xd7)) {
                    if (offset > data && chunks++ >= XX_SCAN_JPEG_MAX_CHUNKS) return -1;
                    offset = at - 1;
                    break;
                }
                offset = at + 1;
            }
        }
    }
    return -1;
}

xx_file_type_t xx_scan_type_detect_image(xx_io_device *device, int64_t size, const uint8_t *head, size_t head_size, xx_pd_struct *pd)
{
    if (head_size >= 8U && !memcmp(head, "\x89PNG\r\n\x1a\n", 8)) return XX_FILE_TYPE_PNG;
    if (head_size >= 3U && head[0] == 0xffU && head[1] == 0xd8U && head[2] == 0xffU && xx_scan_jpeg_size(device, size, pd) > 0)
        return XX_FILE_TYPE_JPEG;
    return XX_FILE_TYPE_UNKNOWN;
}
