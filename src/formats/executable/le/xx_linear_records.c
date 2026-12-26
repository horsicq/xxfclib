/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xxfclib/formats/executable/le/xx_linear_records.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"

#define LINEAR_MAX_PROGRAM_OBJECTS 4096U
#define LINEAR_MAX_BOUND_MODULES 64U

static bool linear_size(const xx_linear_executable *linear, uint64_t *size)
{
    int64_t total;
    if (!linear || !linear->format.device || linear->format.base_address < 0) return false;
    total = xx_io_total_size(linear->format.device);
    if (total < linear->format.base_address) return false;
    *size = (uint64_t)(total - linear->format.base_address);
    return true;
}

/* Up to `wanted` bytes at a position; *have tells how many there are. */
static bool linear_window(const xx_linear_executable *linear, uint64_t position, uint64_t end, uint8_t *bytes, size_t wanted, size_t *have)
{
    uint64_t size;
    if (!linear_size(linear, &size)) return false;
    if (end > size) end = size;
    if (position >= end) return false;
    *have = end - position < wanted ? (size_t)(end - position) : wanted;
    return xx_io_read_at(linear->format.device, linear->format.base_address + (int64_t)position, bytes, *have);
}

/* Little-endian values one after another; `ok` falls at the first that is not there. */
typedef struct linear_bytes {
    const uint8_t *data;
    size_t size, at;
    bool ok;
} linear_bytes;

static uint32_t linear_take(linear_bytes *b, unsigned width)
{
    uint32_t value = 0;
    unsigned i;
    if (!b->ok || b->size - b->at < width) {
        b->ok = false;
        return 0;
    }
    for (i = 0; i < width; ++i) value |= (uint32_t)b->data[b->at + i] << (8U * i);
    b->at += width;
    return value;
}

bool xx_linear_read_fixup(const xx_linear_executable *linear, uint64_t *position, uint64_t end, xx_linear_fixup *fixup)
{
    /* Bytes written for each source type; 0: undefined. */
    static const uint8_t sizes[16] = {1, 0, 2, 4, 0, 2, 6, 4, 4};
    uint8_t bytes[16]; /* The longest record has 14 before its source list. */
    linear_bytes b;
    uint64_t size, record;
    uint32_t first;
    unsigned wide;
    if (!fixup) return false;
    xx_mem_zero(fixup, sizeof(*fixup));
    if (!position || !linear_size(linear, &size)) return false;
    if (end > size) end = size;
    b.data = bytes, b.size = 0, b.at = 0, b.ok = true;
    if (!linear_window(linear, *position, end, bytes, sizeof(bytes), &b.size)) return false;
    fixup->position = *position;
    fixup->raw_source = (uint8_t)linear_take(&b, 1);
    fixup->raw_flags = (uint8_t)linear_take(&b, 1);
    fixup->source_type = (xx_linear_fixup_source_t)(fixup->raw_source & 15U);
    fixup->target_type = (xx_linear_fixup_target_t)(fixup->raw_flags & 3U);
    fixup->source_size = sizes[fixup->raw_source & 15U];
    fixup->alias = (fixup->raw_source & 0x10U) != 0;
    fixup->chained = (fixup->raw_flags & 0x08U) != 0;
    if (!fixup->source_size) return false;
    first = linear_take(&b, fixup->raw_source & 0x20U ? 1 : 2);
    fixup->index = linear_take(&b, fixup->raw_flags & 0x40U ? 2 : 1);
    wide = fixup->raw_flags & 0x10U ? 4 : 2;
    if (fixup->target_type == XX_LINEAR_FIXUP_TARGET_INTERNAL) {
        if (fixup->source_type != XX_LINEAR_FIXUP_SOURCE_SELECTOR) fixup->target = linear_take(&b, wide);
    } else if (fixup->target_type == XX_LINEAR_FIXUP_TARGET_IMPORT_ORDINAL) fixup->target = linear_take(&b, fixup->raw_flags & 0x80U ? 1 : wide);
    else if (fixup->target_type == XX_LINEAR_FIXUP_TARGET_IMPORT_NAME) fixup->target = linear_take(&b, wide);
    if (fixup->raw_flags & 0x04U) fixup->addend = linear_take(&b, fixup->raw_flags & 0x20U ? 4 : 2);
    if (!b.ok) return false;
    record = b.at;
    if (fixup->raw_source & 0x20U) {
        fixup->source_count = first;
        fixup->sources_position = *position + record;
        if ((uint64_t)first * 2U > end - fixup->sources_position) return false;
        record += (uint64_t)first * 2U;
    } else {
        fixup->source_count = 1;
        fixup->source_offset = (int16_t)(uint16_t)first;
    }
    fixup->record_size = (uint32_t)record;
    *position += record;
    return true;
}

bool xx_linear_get_fixup_source(const xx_linear_executable *linear, const xx_linear_fixup *fixup, uint32_t index, int16_t *offset)
{
    uint8_t bytes[2];
    size_t have = 0;
    if (!fixup || !offset || index >= fixup->source_count) return false;
    if (!fixup->sources_position) {
        *offset = fixup->source_offset;
        return true;
    }
    if (!linear_window(linear, fixup->sources_position + (uint64_t)index * 2U, UINT64_MAX, bytes, 2, &have) || have != 2) return false;
    *offset = (int16_t)xx_data_get_le16(bytes);
    return true;
}

bool xx_linear_first_entry(const xx_linear_executable *linear, xx_linear_entry_cursor *cursor)
{
    xx_linear_header_info header;
    if (!cursor) return false;
    xx_mem_zero(cursor, sizeof(*cursor));
    if (!xx_linear_get_header_info(linear, &header) || !header.entry_table_offset) return false;
    cursor->position = (uint64_t)header.header_offset + header.entry_table_offset;
    cursor->ordinal = 1;
    return true;
}

bool xx_linear_next_entry(const xx_linear_executable *linear, xx_linear_entry_cursor *cursor, xx_linear_entry *entry)
{
    static const uint8_t widths[] = {0, 3, 5, 5, 7};
    uint8_t bytes[8];
    linear_bytes b;
    if (!cursor || !entry || cursor->complete || !cursor->position) return false;
    xx_mem_zero(entry, sizeof(*entry));
    while (!cursor->left) {
        b.data = bytes, b.size = 0, b.at = 0, b.ok = true;
        if (!linear_window(linear, cursor->position, UINT64_MAX, bytes, 4, &b.size)) return false;
        const uint32_t count = linear_take(&b, 1);
        if (!count) {
            cursor->complete = true;
            return false;
        }
        const uint32_t type = linear_take(&b, 1) & 0x7fU; /* 0x80: the entries state parameter types elsewhere. */
        if (!b.ok || type > XX_LINEAR_ENTRY_TYPE_FORWARDER) return false;
        if (type == XX_LINEAR_ENTRY_TYPE_UNUSED) cursor->ordinal += count;
        else {
            cursor->object = linear_take(&b, 2);
            if (!b.ok) return false;
            cursor->type = (uint8_t)type;
            cursor->left = (uint8_t)count;
        }
        cursor->position += b.at;
    }
    b.data = bytes, b.size = 0, b.at = 0, b.ok = true;
    if (!linear_window(linear, cursor->position, UINT64_MAX, bytes, widths[cursor->type], &b.size)) return false;
    entry->ordinal = cursor->ordinal;
    entry->type = (xx_linear_entry_type_t)cursor->type;
    entry->object = cursor->object;
    entry->flags = (uint8_t)linear_take(&b, 1);
    if (cursor->type == XX_LINEAR_ENTRY_TYPE_FORWARDER) entry->module = (uint16_t)linear_take(&b, 2);
    entry->offset = linear_take(&b, cursor->type >= XX_LINEAR_ENTRY_TYPE_32 ? 4 : 2);
    if (cursor->type == XX_LINEAR_ENTRY_TYPE_CALL_GATE) entry->call_gate = (uint16_t)linear_take(&b, 2);
    if (!b.ok) return false;
    cursor->position += b.at;
    ++cursor->ordinal;
    --cursor->left;
    return true;
}

bool xx_linear_read_name(const xx_linear_executable *linear, uint64_t *position, uint64_t end, xx_linear_name *name)
{
    uint8_t length;
    size_t have = 0;
    if (!position || !name) return false;
    xx_mem_zero(name, sizeof(*name));
    if (!linear_window(linear, *position, end, &length, 1, &have)) return false;
    if (length && (!linear_window(linear, *position + 1U, end, (uint8_t *)name->text, length, &have) || have != length)) {
        xx_mem_zero(name, sizeof(*name));
        return false;
    }
    name->length = length;
    *position += 1U + (uint64_t)length;
    return true;
}

bool xx_linear_read_exported_name(const xx_linear_executable *linear, uint64_t *position, uint64_t end, xx_linear_name *name, uint16_t *ordinal)
{
    uint8_t bytes[2];
    uint64_t at;
    size_t have = 0;
    if (!position || !ordinal) return false;
    at = *position;
    if (!xx_linear_read_name(linear, &at, end, name) || !name->length) return false;
    if (!linear_window(linear, at, end, bytes, 2, &have) || have != 2) return false;
    *ordinal = xx_data_get_le16(bytes);
    *position = at + 2U;
    return true;
}

static bool linear_read(xx_io_device *device, uint64_t size, int64_t base, uint64_t at, uint8_t *bytes, size_t count)
{
    return at <= size && count <= size - at && xx_io_read_at(device, base + (int64_t)at, bytes, count);
}

/* A header whose version, processor, page size and object count make sense. */
static bool linear_program_header(xx_io_device *device, uint64_t size, int64_t base, uint64_t at, uint16_t *signature)
{
    uint8_t h[0xac];
    uint32_t page, objects;
    uint16_t cpu;
    if (!linear_read(device, size, base, at, h, sizeof(h))) return false;
    *signature = xx_data_get_le16(h);
    cpu = xx_data_get_le16(h + 8);
    page = xx_data_get_le32(h + 0x28);
    objects = xx_data_get_le32(h + 0x44);
    return (*signature == XX_LE_SIGNATURE || *signature == XX_LX_SIGNATURE) && !h[2] && !h[3] && !xx_data_get_le32(h + 4) && cpu >= 1 && cpu <= 6 && page >= 512 && page <= 0x10000 &&
           !(page & (page - 1)) && objects && objects <= LINEAR_MAX_PROGRAM_OBJECTS;
}

bool xx_linear_find_program(xx_io_device *device, int64_t base_address, int64_t *start, uint16_t *signature)
{
    const int64_t total = device ? xx_io_total_size(device) : -1;
    uint64_t size, at = 0;
    unsigned step;
    if (!start || !signature || base_address < 0 || total < base_address) return false;
    size = (uint64_t)(total - base_address);
    for (step = 0; step <= LINEAR_MAX_BOUND_MODULES; ++step) {
        uint8_t h[64];
        uint64_t next;
        if (linear_program_header(device, size, base_address, at, signature)) break;
        if (!linear_read(device, size, base_address, at, h, sizeof(h))) return false;
        if (h[0] == 'M' && h[1] == 'Z') {
            const uint32_t last = xx_data_get_le16(h + 2) & 511U;
            if (linear_program_header(device, size, base_address, at + xx_data_get_le32(h + 60), signature)) break;
            next = at + (uint64_t)xx_data_get_le16(h + 4) * 512U;
            if (last) next -= next >= at + 512U ? 512U - last : 0U;
        } else if (step && h[0] == 'B' && h[1] == 'W') next = xx_data_get_le32(h + 0x1c); /* From the start of the file. */
        else return false;
        if (next <= at || next >= size) return false;
        at = next;
    }
    if (step > LINEAR_MAX_BOUND_MODULES) return false;
    *start = base_address + (int64_t)at;
    return true;
}
