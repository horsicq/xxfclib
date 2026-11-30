/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Internal value view for exact E9/E13/E25 legacy record setters.
 */
#ifndef XX_ARCHIVE_RECORD_HELPERS_H
#define XX_ARCHIVE_RECORD_HELPERS_H

#include "xxfclib/formats/xx_format.h"

typedef struct xx_archive_record_fields {
    const char *name;
    int64_t header_offset, header_size, data_offset, compressed_size;
    uint64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    uint32_t crc32;
    bool is_folder, has_crc;
} xx_archive_record_fields;

enum {
    XX_RECORD_TIMESTAMP = 1U,
    XX_RECORD_DOS_WORDS = 2U,
    XX_RECORD_CRC = 4U
};

/* Keep cleanup/init and short-circuit ordering, including partial state on
 * setter failure. Callers retain responsibility for failure cleanup.
 * CRC precedes the name; DOS words follow the uninterpreted timestamp.
 */
static inline bool xx_archive_record_from_fields(xx_archive_record *record,
                                                const xx_archive_record_fields *fields,
                                                unsigned flags)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = fields->header_offset;
    record->header_size = fields->header_size;
    record->data_offset = fields->data_offset;
    record->compressed_size = fields->compressed_size;
    if ((flags & XX_RECORD_CRC) && fields->has_crc &&
        !xx_archive_record_set_meta_u64(record, XX_META_ID_CRC32, fields->crc32)) {
        return false;
    }
    return xx_archive_record_set_original_name(record, fields->name) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)fields->compressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, fields->uncompressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, fields->method) &&
           (!(flags & XX_RECORD_TIMESTAMP) || xx_archive_record_set_meta_u64(record, XX_META_ID_TIMESTAMP, fields->timestamp)) &&
           (!(flags & XX_RECORD_DOS_WORDS) ||
            (xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_DATE, (fields->timestamp >> 16) & 0xFFFFU) &&
             xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_TIME, fields->timestamp & 0xFFFFU))) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, fields->is_folder) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

#endif /* XX_ARCHIVE_RECORD_HELPERS_H */
