/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XXFCLIB_FORMAT_LE_H
#define XXFCLIB_FORMAT_LE_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_LE_SIGNATURE UINT16_C(0x454c)
#define XX_LX_SIGNATURE UINT16_C(0x584c)

/* The ids are defined by xxdatastructs src/datastructs/le.xxds (LE and LX) and must match it. */
typedef enum xx_linear_data_struct_id_e {
    XX_LINEAR_DATA_STRUCT_UNKNOWN = 0,
    XX_LINEAR_DATA_STRUCT_DOS_HEADER,
    XX_LINEAR_DATA_STRUCT_HEADER,
    XX_LINEAR_DATA_STRUCT_OBJECT_TABLE,
    XX_LINEAR_DATA_STRUCT_PAGE_MAP,
    XX_LINEAR_DATA_STRUCT_RESOURCE_TABLE,
    XX_LINEAR_DATA_STRUCT_NONRESIDENT_NAME_TABLE,
    XX_LINEAR_DATA_STRUCT_DEBUG_DATA,
    XX_LINEAR_DATA_STRUCT_RESIDENT_NAME_TABLE,
    XX_LINEAR_DATA_STRUCT_ENTRY_TABLE,
    XX_LINEAR_DATA_STRUCT_FIXUP_PAGE_TABLE,
    XX_LINEAR_DATA_STRUCT_FIXUP_RECORDS,
    XX_LINEAR_DATA_STRUCT_IMPORT_MODULE_TABLE,
    XX_LINEAR_DATA_STRUCT_IMPORT_PROCEDURE_TABLE,
    XX_LINEAR_DATA_STRUCT_DATA_PAGES,
    XX_LINEAR_DATA_STRUCT_DOS_STUB,
    XX_LINEAR_DATA_STRUCT_MODULE_DIRECTIVE,
    XX_LINEAR_DATA_STRUCT_WINDOWS_VXD_RESOURCE = 17 /* LE only: the e32_winresoff/e32_winreslen VxD resource area */
} xx_linear_data_struct_id_t;

typedef struct xx_linear_object_s {
    uint32_t virtual_size;
    uint32_t base_address;
    uint32_t flags;
    uint32_t first_page;
    uint32_t page_count;
    uint32_t reserved;
} xx_linear_object;

typedef struct xx_linear_page_s {
    uint32_t data_offset;
    uint16_t data_size;
    uint16_t flags;
} xx_linear_page;

typedef struct xx_linear_executable {
    Abstractformat format;
    uint16_t expected_signature;
    uint16_t signature;
    uint32_t linear_offset;
    uint8_t byte_order;
    uint8_t word_order;
    uint16_t cpu_type;
    uint16_t target_os;
    uint32_t module_version;
    uint32_t module_flags;
    uint32_t module_page_count;
    uint32_t start_object;
    uint32_t entry_offset;
    uint32_t stack_object;
    uint32_t stack_offset;
    uint32_t page_size;
    uint32_t last_page_size_or_shift;
    uint32_t fixup_size;
    uint32_t loader_size;
    uint32_t object_table_offset;
    uint32_t object_count;
    uint32_t object_page_map_offset;
    uint32_t resource_table_offset;
    uint32_t resource_count;
    uint32_t entry_table_offset;
    uint32_t fixup_page_table_offset;
    uint32_t fixup_record_table_offset;
    uint32_t import_module_table_offset;
    uint32_t import_module_count;
    uint32_t import_procedure_table_offset;
    uint32_t data_pages_offset;
    uint32_t nonresident_name_table_offset;
    uint32_t nonresident_name_table_size;
    uint32_t debug_info_offset;
    uint32_t debug_info_size;
    uint32_t windows_resource_offset;
    uint32_t windows_resource_size;
    xx_linear_object *objects;
    xx_linear_page *pages;
} xx_linear_executable;

typedef xx_linear_executable xx_le;
typedef xx_linear_executable xx_le_t;
typedef xx_linear_executable XLE;

XXFC_API void xx_le_init(xx_le *le, xx_io_device *device, int64_t base_address);
XXFC_API xx_le *xx_le_create(xx_io_device *device, int64_t base_address);
XXFC_API void xx_le_destroy(xx_le *le);
XXFC_API void xx_le_free(xx_le *le);

XXFC_API bool xx_le_check_is_valid(Abstractformat *self, xx_pd_struct *pd);
XXFC_API bool xx_le_handle_base_info(Abstractformat *self, xx_pd_struct *pd);
XXFC_API int64_t xx_le_get_format_size(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_le_get_number_of_imports(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_le_get_number_of_exports(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_le_get_number_of_resources(Abstractformat *self, xx_pd_struct *pd);
XXFC_API bool xx_le_get_memory_map(Abstractformat *self, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd);

XXFC_API uint32_t xx_le_get_number_of_objects(const xx_le *le);
XXFC_API const xx_linear_object *xx_le_get_object(const xx_le *le, uint32_t index);

/* ------------------------------------------------------------------------
 * Raw layout accessors (LE and LX; xx_le and xx_lx are the same type).
 *
 * These read the linear header and its tables straight from the reader's
 * device with bounds-checked xx_io_read_at calls (the device position is not
 * moved). They need an initialized reader (xx_le_init / xx_lx_init or the
 * create functions) but not a successful handle_base_info: they also work on
 * damaged files whose object/page/resource bounds the parser rejects, so a
 * viewer can still show the raw tables. Every count and offset comes from the
 * file; results are validated against the file size, and an entry outside
 * the file is reported as absent (false / -1), never read.
 * Offsets named *_file_offset are absolute device offsets (base address
 * included), like the record offsets of the import/export/resource cursors.
 * ------------------------------------------------------------------------ */

/* Page type: the low three bits of an object page map entry's flags. */
typedef enum xx_linear_page_type_e {
    XX_LINEAR_PAGE_TYPE_LEGAL = 0,      /* legal physical page (data in the file) */
    XX_LINEAR_PAGE_TYPE_ITERATED = 1,   /* iterated data page (LX: EXEPACK1 records) */
    XX_LINEAR_PAGE_TYPE_INVALID = 2,    /* invalid page */
    XX_LINEAR_PAGE_TYPE_ZERO = 3,       /* zero-filled page */
    XX_LINEAR_PAGE_TYPE_RANGE = 4,      /* range of pages */
    XX_LINEAR_PAGE_TYPE_COMPRESSED = 5, /* compressed page (LX: EXEPACK2) */
    XX_LINEAR_PAGE_TYPE_RESERVED_6 = 6,
    XX_LINEAR_PAGE_TYPE_RESERVED_7 = 7
} xx_linear_page_type_t;

/* The linear (e32) header, as stored in the file. Offsets are as stored:
 * loader/fixup table offsets are relative to the linear header; the iterated
 * pages, data pages, non-resident names, debug data and VxD resources are
 * relative to the start of the file (the reader's base address). */
typedef struct xx_linear_header_info_s {
    uint16_t signature;                     /* XX_LE_SIGNATURE or XX_LX_SIGNATURE */
    uint32_t header_offset;                 /* linear header offset from the base (0 or e_lfanew) */
    uint32_t header_size;                   /* displayed header extent: 0xac..0xc4, ends at the first table inside it */
    bool has_full_header;                   /* the file holds all 0xc4 header bytes */
    uint8_t byte_order;                     /* 0x02 e32_border (0 = little endian) */
    uint8_t word_order;                     /* 0x03 e32_worder */
    uint32_t format_level;                  /* 0x04 e32_level */
    uint16_t cpu_type;                      /* 0x08 e32_cpu */
    uint16_t target_os;                     /* 0x0a e32_os */
    uint32_t module_version;                /* 0x0c e32_ver */
    uint32_t module_flags;                  /* 0x10 e32_mflags */
    uint32_t module_page_count;             /* 0x14 e32_mpages */
    uint32_t start_object;                  /* 0x18 e32_startobj */
    uint32_t entry_offset;                  /* 0x1c e32_eip */
    uint32_t stack_object;                  /* 0x20 e32_stackobj */
    uint32_t stack_offset;                  /* 0x24 e32_esp */
    uint32_t page_size;                     /* 0x28 e32_pagesize */
    uint32_t last_page_size_or_shift;       /* 0x2c LE: e32_lastpagesize; LX: e32_pageshift */
    uint32_t fixup_size;                    /* 0x30 e32_fixupsize */
    uint32_t fixup_checksum;                /* 0x34 e32_fixupsum */
    uint32_t loader_size;                   /* 0x38 e32_ldrsize */
    uint32_t loader_checksum;               /* 0x3c e32_ldrsum */
    uint32_t object_table_offset;           /* 0x40 e32_objtab (header relative) */
    uint32_t object_count;                  /* 0x44 e32_objcnt */
    uint32_t object_page_map_offset;        /* 0x48 e32_objmap (header relative) */
    uint32_t iterated_pages_offset;         /* 0x4c e32_itermap (file relative) */
    uint32_t resource_table_offset;         /* 0x50 e32_rsrctab (header relative) */
    uint32_t resource_count;                /* 0x54 e32_rsrccnt */
    uint32_t resident_name_table_offset;    /* 0x58 e32_restab (header relative) */
    uint32_t entry_table_offset;            /* 0x5c e32_enttab (header relative) */
    uint32_t module_directive_offset;       /* 0x60 e32_dirtab (header relative) */
    uint32_t module_directive_count;        /* 0x64 e32_dircnt */
    uint32_t fixup_page_table_offset;       /* 0x68 e32_fpagetab (header relative) */
    uint32_t fixup_record_table_offset;     /* 0x6c e32_frectab (header relative) */
    uint32_t import_module_table_offset;    /* 0x70 e32_impmod (header relative) */
    uint32_t import_module_count;           /* 0x74 e32_impmodcnt */
    uint32_t import_procedure_table_offset; /* 0x78 e32_impproc (header relative) */
    uint32_t page_checksum_offset;          /* 0x7c e32_pagesum (header relative) */
    uint32_t data_pages_offset;             /* 0x80 e32_datapage (file relative) */
    uint32_t preload_page_count;            /* 0x84 e32_preload */
    uint32_t nonresident_name_table_offset; /* 0x88 e32_nrestab (file relative) */
    uint32_t nonresident_name_table_size;   /* 0x8c e32_cbnrestab */
    uint32_t nonresident_name_checksum;     /* 0x90 e32_nressum */
    uint32_t auto_data_object;              /* 0x94 e32_autodata */
    uint32_t debug_info_offset;             /* 0x98 e32_debuginfo (file relative) */
    uint32_t debug_info_size;               /* 0x9c e32_debuglen */
    uint32_t instance_preload_count;        /* 0xa0 e32_instpreload */
    uint32_t instance_demand_count;         /* 0xa4 e32_instdemand */
    uint32_t heap_size;                     /* 0xa8 e32_heapsize */
    /* LE only (Windows VxD header tail, IMAGE_VXD_HEADER); for LX these bytes
     * are reserved: has_vxd_fields is false and the fields are zero. */
    bool has_vxd_fields;                    /* LE with the full 0xc4-byte header in the file */
    uint32_t windows_resource_offset;       /* 0xb8 e32_winresoff (file relative) */
    uint32_t windows_resource_size;         /* 0xbc e32_winreslen */
    uint16_t device_id;                     /* 0xc0 e32_devid */
    uint16_t ddk_version;                   /* 0xc2 e32_ddkver */
} xx_linear_header_info;

/* Reads the linear header of the reader's file: at the base address when it
 * starts with the reader's signature, else at e_lfanew of an MS-DOS header.
 * False when the signature is missing or fewer than 0xac header bytes exist.
 * Works without (and does not change) the parsed base info. */
XXFC_API bool xx_linear_get_header_info(const xx_linear_executable *linear, xx_linear_header_info *info);

/* Tables the header describes. */
typedef enum xx_linear_table_e {
    XX_LINEAR_TABLE_OBJECTS = 0,        /* object table: object_count entries of 24 bytes */
    XX_LINEAR_TABLE_PAGE_MAP,           /* object page map: module_page_count entries (LE 4, LX 8 bytes) */
    XX_LINEAR_TABLE_ITERATED_PAGES,     /* iterated data pages (file relative, size not declared) */
    XX_LINEAR_TABLE_RESOURCES,          /* resource table: resource_count entries of 14 bytes */
    XX_LINEAR_TABLE_RESIDENT_NAMES,     /* resident name table (variable size) */
    XX_LINEAR_TABLE_ENTRY,              /* entry table (variable size) */
    XX_LINEAR_TABLE_MODULE_DIRECTIVES,  /* module format directives: module_directive_count entries of 8 bytes */
    XX_LINEAR_TABLE_PAGE_CHECKSUMS,     /* per-page checksums: module_page_count entries of 4 bytes */
    XX_LINEAR_TABLE_FIXUP_PAGES,        /* fixup page table: module_page_count + 1 entries of 4 bytes */
    XX_LINEAR_TABLE_FIXUP_RECORDS,      /* fixup record table (variable size) */
    XX_LINEAR_TABLE_IMPORT_MODULES,     /* import module names: import_module_count names (variable size) */
    XX_LINEAR_TABLE_IMPORT_PROCEDURES,  /* import procedure names (variable size) */
    XX_LINEAR_TABLE_DATA_PAGES,         /* start of the data pages (file relative, size not declared) */
    XX_LINEAR_TABLE_NONRESIDENT_NAMES,  /* non-resident name table (file relative, declared size) */
    XX_LINEAR_TABLE_DEBUG,              /* debug information (file relative, declared size) */
    XX_LINEAR_TABLE_VXD_RESOURCES,      /* LE VxD resources (file relative, declared size); absent for LX */
    XX_LINEAR_TABLE_COUNT
} xx_linear_table_t;

/* Where one table is. relative_offset is from the base address (header
 * offset added for header-relative tables) and is computed even when the
 * stored offset is zero; present tells whether the stored offset is nonzero.
 * size is count * entry_size for fixed tables, the declared size for the
 * file-relative sized tables, and 0 when the size is not declared. */
typedef struct xx_linear_table_info_s {
    xx_linear_table_t table;
    bool present;            /* the stored offset field is nonzero */
    bool header_relative;    /* the stored offset is relative to the linear header */
    uint32_t stored_offset;  /* the offset field as stored */
    uint64_t relative_offset;/* offset from the base address */
    uint64_t count;          /* declared entries (0 when the header declares no count) */
    uint32_t entry_size;     /* bytes per entry (0 for variable tables) */
    uint64_t size;           /* bytes (0 when not declared) */
    bool in_file;            /* [relative_offset, relative_offset + size) lies inside the file */
    int64_t file_offset;     /* absolute device offset when in_file, else -1 */
} xx_linear_table_info;

/* Describes one table of the header. False when the header cannot be read or
 * the table id is unknown. */
XXFC_API bool xx_linear_get_table_info(const xx_linear_executable *linear, xx_linear_table_t table, xx_linear_table_info *info);

/* One object page map entry and the physical layout it declares. */
typedef struct xx_linear_page_info_s {
    uint32_t index;                /* 0-based entry index */
    uint32_t logical_page;         /* 1-based logical page number (objects refer to it) */
    uint32_t data_offset;          /* LE: 1-based physical page number; LX: page data offset (before the shift) */
    uint16_t raw_data_size;        /* LX: stored data size; LE: 0 */
    uint16_t flags;                /* stored flags (LE: one byte) */
    xx_linear_page_type_t type;    /* flags & 7 */
    uint32_t data_size;            /* LE: page size, or e32_lastpagesize for the last physical page; LX: stored data size */
    bool has_data;                 /* the entry declares data in the file: legal pages (LE: nonzero number), LX iterated/compressed pages with a nonzero size */
    uint64_t declared_offset;      /* when has_data: data offset from the base (LE: data pages + (number - 1) * page size; LX: data pages + (offset << shift)) */
    uint64_t declared_size;        /* when has_data: bytes on disk (LX legal pages: stored size, or the page size when it is 0) */
    bool file_backed;              /* has_data and the declared bytes lie inside the file */
    int64_t file_offset;           /* absolute device offset when file_backed, else -1 */
} xx_linear_page_info;

/* Number of object page map entries the header declares (e32_mpages); 0 when
 * the header cannot be read. Entries past the end of the file are reported
 * by xx_linear_get_page_info as absent. */
XXFC_API uint32_t xx_linear_get_number_of_pages(const xx_linear_executable *linear);

/* Reads object page map entry index (0-based). False when the header cannot
 * be read, index >= e32_mpages, or the entry lies outside the file. LE pages
 * other than legal ones have no file data here (LE iterated pages live in a
 * separate area this reader does not decode). */
XXFC_API bool xx_linear_get_page_info(const xx_linear_executable *linear, uint32_t index, xx_linear_page_info *info);

/* Largest page size xx_linear_expand_page accepts. */
#define XX_LINEAR_MAX_EXPANDED_PAGE_SIZE UINT32_C(0x100000)

/* Expands page index (0-based) to its logical contents: page_size bytes in
 * buffer (buffer_size must be at least e32_pagesize, at most
 * XX_LINEAR_MAX_EXPANDED_PAGE_SIZE is supported). Legal pages are copied
 * from the file, LX iterated pages (EXEPACK1: WORD count, WORD length, bytes)
 * and LX compressed pages (EXEPACK2) are decoded, zero-filled pages give
 * zeros; the rest of the page after the decoded data is zero-filled. Every
 * read and write is bounded by the stored data size and the page size;
 * malformed data, invalid, range and reserved pages, LE iterated pages and
 * out-of-file data return false with an error in pd. decoded (optional)
 * receives the bytes produced by the data before the zero fill. */
XXFC_API bool xx_linear_expand_page(const xx_linear_executable *linear, uint32_t index, uint8_t *buffer, size_t buffer_size, size_t *decoded,
                                    xx_pd_struct *pd);

/* One fixup page table entry: the fixup records of logical page index + 1
 * are [record_offset, end_offset) of the fixup record table. */
typedef struct xx_linear_fixup_page_s {
    uint64_t index;              /* 0-based entry index (0 .. e32_mpages) */
    int64_t entry_file_offset;   /* absolute device offset of the 4-byte entry */
    uint32_t record_offset;      /* stored offset into the fixup record table */
    uint32_t end_offset;         /* the next entry's offset; record_offset for the last entry or when the next entry is outside the file */
    uint32_t records_size;       /* end_offset - record_offset, 0 when end_offset is smaller */
    bool records_valid;          /* the records lie inside the fixup section (e32_fpagetab + e32_fixupsize) and the file */
    int64_t records_file_offset; /* absolute device offset of the records when records_valid, else -1 */
} xx_linear_fixup_page;

/* Fixup page table entries: e32_mpages + 1 when e32_fpagetab is nonzero, else 0. */
XXFC_API uint64_t xx_linear_get_number_of_fixup_pages(const xx_linear_executable *linear);

/* Reads fixup page table entry index. False when the header cannot be read,
 * index is out of range or the entry lies outside the file. */
XXFC_API bool xx_linear_get_fixup_page(const xx_linear_executable *linear, uint64_t index, xx_linear_fixup_page *entry);

/* One module format directive (LX e32_dirtab entry, 8 bytes). */
typedef struct xx_linear_module_directive_s {
    uint32_t index;            /* 0-based entry index */
    int64_t entry_file_offset; /* absolute device offset of the entry */
    uint16_t directive;        /* directive number; 0x8000 = resident data */
    uint16_t data_length;      /* length of the directive data */
    uint32_t data_offset;      /* stored data offset: header relative when resident, else file relative */
    bool resident;             /* directive & 0x8000 */
    bool data_in_file;         /* the data lies inside the file */
    int64_t data_file_offset;  /* absolute device offset of the data when data_in_file, else -1 */
} xx_linear_module_directive;

/* Module directives: e32_dircnt when e32_dirtab is nonzero, else 0. */
XXFC_API uint32_t xx_linear_get_number_of_module_directives(const xx_linear_executable *linear);

/* Reads module directive index. False when the header cannot be read, index
 * is out of range or the entry lies outside the file. */
XXFC_API bool xx_linear_get_module_directive(const xx_linear_executable *linear, uint32_t index, xx_linear_module_directive *directive);

/* Reads object table entry index (0-based) exactly as stored. Unlike
 * xx_le_get_object / xx_lx_get_object (the parsed objects, whose page_count
 * is clamped to the page map), this needs no successful parse. False when the
 * header cannot be read, index >= e32_objcnt or the entry lies outside the
 * file. entry_file_offset (optional) receives the entry's device offset. */
XXFC_API bool xx_linear_get_raw_object(const xx_linear_executable *linear, uint32_t index, xx_linear_object *object, int64_t *entry_file_offset);

/* One resource table entry (14 bytes) as stored. */
typedef struct xx_linear_resource_entry_s {
    uint32_t index;            /* 0-based entry index */
    int64_t entry_file_offset; /* absolute device offset of the entry */
    uint16_t type_id;          /* resource type */
    uint16_t name_id;          /* resource name (ordinal) */
    uint32_t size;             /* resource size */
    uint16_t object;           /* 1-based object holding the resource */
    uint32_t offset;           /* offset inside that object */
} xx_linear_resource_entry;

/* Reads resource table entry index (0-based). False when the header cannot
 * be read, index >= e32_rsrccnt or the entry lies outside the file. The
 * import/export/resource stream cursors remain the decoded view. */
XXFC_API bool xx_linear_get_resource_entry(const xx_linear_executable *linear, uint32_t index, xx_linear_resource_entry *entry);

static inline Abstractformat *xx_le_to_format(xx_le *le)
{
    return le ? &le->format : NULL;
}

static inline const Abstractformat *xx_le_to_format_const(const xx_le *le)
{
    return le ? &le->format : NULL;
}

#ifdef __cplusplus
}
#endif

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_le_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_le_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_le_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_le_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_le_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif /* XXFCLIB_FORMAT_LE_H */
