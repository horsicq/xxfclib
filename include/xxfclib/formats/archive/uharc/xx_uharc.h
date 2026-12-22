/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
/** @file xx_uharc.h @brief UHARC archive reader (native reader for UHARC 0.4). */

#ifndef XXFCLIB_FORMAT_UHARC_H
#define XXFCLIB_FORMAT_UHARC_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief A UHARC (.uha) archive by Uwe Herklotz.
 *
 * The file opens with "UHA" and a version byte (0x02 = 0.2, 0x04 = 0.4,
 * 0x06 = 0.6). Archives of UHARC 0.4 are read natively: all methods (store,
 * RLE, LZW, LZP, ALZ, PPM), the file filters, the default cipher and the
 * password cipher (XX_META_ID_OPT_PASSWORD, as an operation option or a
 * format parameter). Other versions are identified and advertise no records.
 *
 * The archive is solid. The data stream is decoded once, into memory, at the
 * first test or extraction and kept until the object is destroyed, so a full
 * extraction is linear. XX_META_ID_OPT_MEMORY_LIMIT bounds what the reader
 * allocates (decoded stream + packed stream + codec tables; 2 GiB when the
 * option is absent).
 *
 * Records: the files in archive order, then the folders that hold no file.
 * Each carries XX_META_ID_UNCOMPRESSED_SIZE, XX_META_ID_COMPRESSION_METHOD
 * (the archive's method byte), XX_META_ID_ATTRIBUTES, XX_META_ID_IS_FOLDER,
 * XX_META_ID_IS_ENCRYPTED and, for files, XX_META_ID_CRC32,
 * XX_META_ID_LAST_MOD_DATE and XX_META_ID_LAST_MOD_TIME (DOS format).
 * XX_META_ID_COMPRESSED_SIZE is the size of the whole packed stream at the
 * first file and 0 elsewhere. Names are made safe for extraction (relative,
 * '/' separators). Unpacking without XX_META_ID_OPT_UNPACK_PATH tests the
 * member (decode + CRC-32).
 *
 * One object must not be used from two threads at once; separate objects are
 * independent (there is no global state).
 */
typedef struct xx_uharc {
    Abstractformat format; /**< format.priv holds the reader's state (header, contents table, decoded stream). */
    uint8_t version;       /**< Raw version byte at offset 3. */
} xx_uharc;

typedef xx_uharc xx_uharc_t;
typedef xx_uharc XUharc;

XXFC_API void xx_uharc_init(xx_uharc *archive, xx_io_device *device, int64_t base_address);
XXFC_API xx_uharc *xx_uharc_create(xx_io_device *device, int64_t base_address);
XXFC_API void xx_uharc_destroy(xx_uharc *archive);
XXFC_API void xx_uharc_free(xx_uharc *archive);

XXFC_API bool xx_uharc_check_is_valid(Abstractformat *self, xx_pd_struct *pd);
XXFC_API bool xx_uharc_handle_base_info(Abstractformat *self, xx_pd_struct *pd);
XXFC_API int64_t xx_uharc_get_format_size(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_uharc_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd);

XXFC_API xx_archive_record_state *xx_uharc_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd);
XXFC_API const xx_archive_record *xx_uharc_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state);
XXFC_API bool xx_uharc_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd);
XXFC_API bool xx_uharc_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd);
XXFC_API void xx_uharc_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state);

/** @brief Raw version byte (0x02, 0x04, 0x06, ...); 0 when not probed. */
XXFC_API uint8_t xx_uharc_get_version(const xx_uharc *archive);

#ifdef __cplusplus
}
#endif

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_uharc_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_uharc_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_uharc_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_uharc_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_uharc_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif /* XXFCLIB_FORMAT_UHARC_H */
