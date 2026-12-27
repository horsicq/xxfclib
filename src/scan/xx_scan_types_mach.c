/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xx_scan_types_internal.h"

static bool xx_scan_is_macho_magic(const uint8_t magic[4])
{
    return (!memcmp(magic, "\xFE\xED\xFA\xCE", 4) || !memcmp(magic, "\xCE\xFA\xED\xFE", 4) || !memcmp(magic, "\xFE\xED\xFA\xCF", 4) ||
            !memcmp(magic, "\xCF\xFA\xED\xFE", 4));
}

/* XMACHOFat::isValid: a valid fat table with every slice inside the file
 * distinguishes CAFEBABE from a Java class header. What a slice holds does
 * not matter: a universal static library holds "!<arch>" archives. */
bool xx_scan_type_is_macho_fat(xx_io_device *device, const uint8_t head[64], size_t head_size, int64_t file_size, xx_pd_struct *pd)
{
    bool big_endian;
    bool is_64;
    uint32_t count;
    uint64_t table_end;
    uint32_t index;
    size_t record_size;
    if (head_size < 8 || file_size < 8) return false;
    if (!memcmp(head, "\xCA\xFE\xBA\xBE", 4)) {
        big_endian = true;
        is_64 = false;
    } else if (!memcmp(head, "\xBE\xBA\xFE\xCA", 4)) {
        big_endian = false;
        is_64 = false;
    } else if (!memcmp(head, "\xCA\xFE\xBA\xBF", 4)) {
        big_endian = true;
        is_64 = true;
    } else if (!memcmp(head, "\xBF\xBA\xFE\xCA", 4)) {
        big_endian = false;
        is_64 = true;
    } else {
        return false;
    }
    count = xx_scan_type_u32(head + 4, big_endian);
    record_size = is_64 ? 32U : 20U;
    if (!count || count > 1000000U || (uint64_t)count > ((uint64_t)file_size - 8U) / record_size) return false;
    table_end = 8U + (uint64_t)count * record_size;
    for (index = 0; index < count; ++index) {
        uint8_t record[32];
        uint64_t offset;
        uint64_t size;
        uint32_t align;
        uint64_t mask;
        if (pd && pd->is_stop) return false;
        if (!xx_scan_type_read_at(device, (int64_t)(8U + (uint64_t)index * record_size), record, record_size)) return false;
        offset = is_64 ? xx_scan_type_u64(record + 8, big_endian) : xx_scan_type_u32(record + 8, big_endian);
        size = is_64 ? xx_scan_type_u64(record + 16, big_endian) : xx_scan_type_u32(record + 12, big_endian);
        align = xx_scan_type_u32(record + (is_64 ? 24 : 16), big_endian);
        if (!xx_scan_type_u32(record, big_endian) || !size || align > 63U || offset < table_end || offset > (uint64_t)file_size || size > (uint64_t)file_size - offset ||
            (is_64 && xx_scan_type_u32(record + 28, big_endian) != 0U))
            return false;
        mask = align ? (UINT64_C(1) << align) - 1U : 0U;
        if ((offset & mask) != 0U) return false;
    }
    return true;
}

/* XMACH::isValid: a known file type and load commands that fill exactly the
 * size the header gives; a file cut inside them is no Mach-O. */
xx_file_type_t xx_scan_type_detect_macho(xx_io_device *device, const uint8_t *head, size_t head_size, int64_t file_size, xx_pd_struct *pd)
{
    bool big_endian;
    bool is_64;
    uint32_t header_size;
    uint32_t type;
    uint32_t count;
    uint32_t commands_size;
    uint32_t used = 0U;
    uint32_t index;
    if (head_size < 28U || !xx_scan_is_macho_magic(head)) return XX_FILE_TYPE_UNKNOWN;
    big_endian = head[0] == 0xFEU;
    is_64 = (big_endian ? head[3] : head[0]) == 0xCFU;
    header_size = is_64 ? 32U : 28U;
    if (head_size < header_size || file_size < (int64_t)header_size) return XX_FILE_TYPE_UNKNOWN;
    type = xx_scan_type_u32(head + 12, big_endian);
    count = xx_scan_type_u32(head + 16, big_endian);
    commands_size = xx_scan_type_u32(head + 20, big_endian);
    if (type < 1U || type > 0xEU || !commands_size || count > 0xFFFFU || (int64_t)commands_size > file_size - (int64_t)header_size) return XX_FILE_TYPE_UNKNOWN;
    for (index = 0U; index < count; ++index) {
        uint8_t command[8];
        uint32_t size;
        if (pd && pd->is_stop) return XX_FILE_TYPE_UNKNOWN;
        if (commands_size - used < 8U || !xx_scan_type_read_at(device, (int64_t)header_size + used, command, sizeof(command))) return XX_FILE_TYPE_UNKNOWN;
        size = xx_scan_type_u32(command + 4, big_endian);
        if (size < 8U || size > commands_size - used) return XX_FILE_TYPE_UNKNOWN;
        used += size;
    }
    if (used != commands_size) return XX_FILE_TYPE_UNKNOWN;
    return is_64 ? XX_FILE_TYPE_MACHO64 : XX_FILE_TYPE_MACHO32;
}
