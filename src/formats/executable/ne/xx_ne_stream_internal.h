/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_NE_STREAM_INTERNAL_H
#define XX_NE_STREAM_INTERNAL_H

#include "xx_ne_private.h"
#include "xxfclib/formats/xx_format_streams.h"

/* Cursor input is deliberately independent of the forgiving base-info parser.
 * All positions here are relative to the embedded MZ file, not the NE header. */
typedef struct ne_stream_input {
    Abstractformat *format;
    uint64_t size;
    uint64_t segment_bound[6];
    uint32_t ne;
    unsigned char header[64];
} ne_stream_input;

static inline bool ne_stream_fail(xx_pd_struct *pd, const char *message)
{
    xx_pd_set_error(pd, XXFC_ERR_IO, message);
    return false;
}

static inline bool ne_stream_poll(xx_pd_struct *pd)
{
    if (!xx_pd_is_stopped(pd)) return true;
    xx_pd_set_error(pd, XXFC_ERR_GENERIC, "NE cursor cancelled");
    return false;
}

static inline bool ne_stream_range(const ne_stream_input *input, uint64_t at, uint64_t size)
{
    return at <= input->size && size <= input->size - at;
}

static inline bool ne_stream_read(const ne_stream_input *input, uint64_t at, void *bytes, size_t size, xx_pd_struct *pd)
{
    if (!ne_stream_poll(pd)) return false;
    if (!ne_stream_range(input, at, size) ||
        !xx_io_read_at(input->format->device, input->format->base_address + (int64_t)at, bytes, size))
        return ne_stream_fail(pd, "Invalid or truncated NE table");
    return true;
}

static inline uint16_t ne_stream_word(const ne_stream_input *input, unsigned int at)
{
    return xx_data_get_le16(input->header + at);
}

static inline uint64_t ne_stream_table(const ne_stream_input *input, unsigned int at)
{
    uint16_t relative = ne_stream_word(input, at);
    return relative ? (uint64_t)input->ne + relative : 0U;
}

static inline unsigned int ne_stream_shift(const ne_stream_input *input)
{
    unsigned int shift = ne_stream_word(input, 0x32U);
    return shift ? shift : 9U;
}

static inline bool ne_stream_input_init(ne_stream_input *input, Abstractformat *format, xx_pd_struct *pd)
{
    unsigned char mz[64];
    int64_t total;
    uint32_t candidate;
    if (!ne_stream_poll(pd)) return false;
    if (!format || !format->device || format->base_address < 0 || format->is_mapped)
        return ne_stream_fail(pd, "Invalid NE cursor input");
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return ne_stream_fail(pd, "Invalid NE file base");
    input->format = format;
    input->size = (uint64_t)(total - format->base_address);
    if (!ne_stream_read(input, 0U, mz, sizeof(mz), pd)) return false;
    if (xx_data_get_le16(mz) != UINT16_C(0x5a4d)) return ne_stream_fail(pd, "Missing NE DOS header");
    candidate = xx_data_get_le32(mz + 0x3cU);
    if (!ne_stream_range(input, candidate, sizeof(input->header)) ||
        !xx_io_read_at(format->device, format->base_address + candidate, input->header, sizeof(input->header)) ||
        xx_data_get_le16(input->header) != XX_NE_SIGNATURE) {
        /* Match the reader's documented legacy low-word header fallback. */
        candidate = (uint16_t)candidate;
        if (!ne_stream_read(input, candidate, input->header, sizeof(input->header), pd)) return false;
        if (xx_data_get_le16(input->header) != XX_NE_SIGNATURE) return ne_stream_fail(pd, "Missing NE header");
    }
    input->ne = candidate;
    {
        static const unsigned int fields[] = {4U, 0x22U, 0x24U, 0x26U, 0x28U, 0x2aU};
        uint64_t table = ne_stream_table(input, 0x22U);
        uint32_t count = ne_stream_word(input, 0x1cU);
        unsigned int shift = ne_stream_shift(input);
        uint32_t index;
        size_t k;
        for (k = 0U; k < 6U; ++k) input->segment_bound[k] = input->size;
        if (table && shift <= XX_NE_MAX_ALIGNMENT_SHIFT && ne_stream_range(input, table, (uint64_t)count * 8U)) {
            unsigned char segments[1024];
            for (index = 0U; index < count;) {
                uint32_t batch = count - index, j;
                if (batch > 128U) batch = 128U;
                if (!ne_stream_read(input, table + (uint64_t)index * 8U, segments, (size_t)batch * 8U, pd)) return false;
                for (j = 0U; j < batch; ++j) {
                    uint16_t sector = xx_data_get_le16(segments + j * 8U);
                    uint64_t start = (uint64_t)sector << shift;
                    for (k = 0U; sector && k < 6U; ++k) {
                        if (start > ne_stream_table(input, fields[k]) && start < input->segment_bound[k]) input->segment_bound[k] = start;
                    }
                }
                index += batch;
            }
        }
    }
    return true;
}

/* Bound unsized tables by the next declared table, never by a terminator in
 * unrelated file data. Nonresident names have their own explicit byte count. */
static inline uint64_t ne_stream_table_end(const ne_stream_input *input, uint64_t start)
{
    static const unsigned int fields[] = {4U, 0x22U, 0x24U, 0x26U, 0x28U, 0x2aU};
    uint64_t end = input->size;
    size_t i;
    for (i = 0U; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        uint64_t table = ne_stream_table(input, fields[i]);
        if (table == start && input->segment_bound[i] < end) end = input->segment_bound[i];
        if (table > start && table < end) end = table;
    }
    {
        uint64_t table = xx_data_get_le32(input->header + 0x2cU);
        if (table > start && table < end) end = table;
    }
    return end;
}

static inline bool ne_stream_segment(const ne_stream_input *input, uint32_t index, unsigned char bytes[8], xx_pd_struct *pd)
{
    uint64_t table = ne_stream_table(input, 0x22U);
    uint32_t count = ne_stream_word(input, 0x1cU);
    if (!table || !index || index > count || ne_stream_shift(input) > XX_NE_MAX_ALIGNMENT_SHIFT)
        return ne_stream_fail(pd, "Invalid NE segment reference or alignment");
    if (table > input->size || (uint64_t)count * 8U > ne_stream_table_end(input, table) - table)
        return ne_stream_fail(pd, "Truncated NE segment table");
    return ne_stream_read(input, table + ((uint64_t)index - 1U) * 8U, bytes, 8U, pd);
}

static inline char *ne_stream_string(const ne_stream_input *input, uint64_t at, uint64_t end, xx_pd_struct *pd)
{
    unsigned char length;
    char *result;
    if (at >= end || !ne_stream_read(input, at, &length, 1U, pd)) {
        ne_stream_fail(pd, "Invalid NE name offset");
        return NULL;
    }
    if ((uint64_t)length > end - at - 1U) {
        ne_stream_fail(pd, "Truncated NE name");
        return NULL;
    }
    result = (char *)xx_mem_alloc((size_t)length + 1U);
    if (!result) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE name");
        return NULL;
    }
    if (!ne_stream_read(input, at + 1U, result, length, pd)) {
        xx_mem_free(result);
        return NULL;
    }
    result[length] = '\0';
    return result;
}

/* ---- helpers of the typed NE cursors (module references, names,
 * relocations, OS/2 resources, iterated segments). They follow the base-info
 * parser's forgiving bounds: the segment table is clipped to the input only,
 * and the alignment shift is the reader's effective one (0 = 9, max 15). */

typedef struct ne_segment_info {
    uint16_t sector;
    uint16_t size_field;
    uint16_t flags;
    uint16_t minimum_allocation;
    uint64_t offset;        /* sector << shift */
    uint32_t declared_size; /* size field, 0 = 65536 */
    uint64_t stored;        /* declared size clipped to the input (0 when no data) */
} ne_segment_info;

static inline unsigned int ne_stream_effective_shift(const ne_stream_input *input)
{
    unsigned int shift = ne_stream_word(input, 0x32U);
    if (!shift) return 9U;
    return shift > XX_NE_MAX_ALIGNMENT_SHIFT ? XX_NE_MAX_ALIGNMENT_SHIFT : shift;
}

/* Number of complete segment records inside the input (as parsed_segment_count). */
static inline uint32_t ne_stream_segment_records(const ne_stream_input *input)
{
    uint64_t table = (uint64_t)input->ne + ne_stream_word(input, 0x22U);
    uint64_t count = ne_stream_word(input, 0x1cU);
    if (table > input->size) return 0U;
    if (count * 8U > input->size - table) count = (input->size - table) / 8U;
    return (uint32_t)count;
}

/* number is 1-based. False (no pd error) when the record is not in the input. */
static inline bool ne_stream_segment_info(const ne_stream_input *input, uint32_t number, ne_segment_info *info, xx_pd_struct *pd)
{
    unsigned char bytes[8];
    uint64_t table = (uint64_t)input->ne + ne_stream_word(input, 0x22U);
    xx_mem_zero(info, sizeof(*info));
    if (!number || number > ne_stream_segment_records(input)) return false;
    if (!ne_stream_poll(pd) || !xx_io_read_at(input->format->device, input->format->base_address + (int64_t)(table + ((uint64_t)number - 1U) * 8U), bytes, 8U))
        return false;
    info->sector = xx_data_get_le16(bytes);
    info->size_field = xx_data_get_le16(bytes + 2U);
    info->flags = xx_data_get_le16(bytes + 4U);
    info->minimum_allocation = xx_data_get_le16(bytes + 6U);
    info->declared_size = info->size_field ? info->size_field : UINT32_C(65536);
    if (info->sector) {
        info->offset = (uint64_t)info->sector << ne_stream_effective_shift(input);
        if (info->offset < input->size) {
            info->stored = info->declared_size;
            if (info->stored > input->size - info->offset) info->stored = input->size - info->offset;
        }
    }
    return true;
}

/* Copy a length-prefixed name at [at, end) into out (raw bytes, NUL
 * terminated). False without a pd error when it is not complete in range. */
static inline bool ne_stream_name_into(const ne_stream_input *input, uint64_t at, uint64_t end, char out[256], uint8_t *length)
{
    unsigned char size;
    out[0] = '\0';
    *length = 0U;
    if (end > input->size) end = input->size;
    if (at >= end || !xx_io_read_at(input->format->device, input->format->base_address + (int64_t)at, &size, 1U)) return false;
    if ((uint64_t)size > end - at - 1U) return false;
    if (size && !xx_io_read_at(input->format->device, input->format->base_address + (int64_t)at + 1, out, size)) {
        out[0] = '\0';
        return false;
    }
    out[size] = '\0';
    *length = size;
    return true;
}

#endif
