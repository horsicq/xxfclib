/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XXFCLIB_FORMAT_NE_H
#define XXFCLIB_FORMAT_NE_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_NE_SIGNATURE UINT16_C(0x454e)

/* The ids are defined by xxdatastructs src/datastructs/ne.xxds and must match it. */
typedef enum xx_ne_data_struct_id_e {
    XX_NE_DATA_STRUCT_UNKNOWN = 0,
    XX_NE_DATA_STRUCT_DOS_HEADER,
    XX_NE_DATA_STRUCT_HEADER,
    XX_NE_DATA_STRUCT_SEGMENT_TABLE,
    XX_NE_DATA_STRUCT_RESOURCE_TABLE,
    XX_NE_DATA_STRUCT_ENTRY_TABLE,
    XX_NE_DATA_STRUCT_NONRESIDENT_NAME_TABLE,
    XX_NE_DATA_STRUCT_RESIDENT_NAME_TABLE,
    XX_NE_DATA_STRUCT_MODULE_REFERENCE_TABLE,
    XX_NE_DATA_STRUCT_IMPORTED_NAME_TABLE,
    XX_NE_DATA_STRUCT_SEGMENT_RELOCATIONS,
    XX_NE_DATA_STRUCT_RELOCATION,
    XX_NE_DATA_STRUCT_SEGMENT_DATA,
    XX_NE_DATA_STRUCT_RESOURCE_DATA,
    XX_NE_DATA_STRUCT_DOS_STUB
} xx_ne_data_struct_id_t;

typedef struct xx_ne_segment_s {
    uint16_t sector_offset;
    uint16_t file_size_field;
    uint16_t flags;
    uint16_t minimum_allocation;
    int64_t file_offset;
    int64_t file_size;
} xx_ne_segment;

/** Kind of an xx_ne_entry (appended to xx_ne_entry; see there). */
typedef enum xx_ne_entry_kind_e {
    XX_NE_ENTRY_KIND_INITIAL = 0, /**< the header's initial CS:IP (ordinal 0) */
    XX_NE_ENTRY_KIND_FIXED,       /**< fixed-segment bundle (bundle type 1..0xFD) */
    XX_NE_ENTRY_KIND_MOVABLE,     /**< movable bundle (0xFF): INT 3Fh thunk record */
    XX_NE_ENTRY_KIND_CONSTANT     /**< constant bundle (segment 0xFE): segment_offset is a value */
} xx_ne_entry_kind_t;

/** One decoded NE entry point. Offsets are relative to the start of the NE
 * file. The initial CS:IP record has ordinal zero and is_initial set; entry
 * table ordinals start at one and include skipped bundles.
 * The fields after is_movable were appended later. For a constant entry
 * (kind CONSTANT) segment_index is 0xFE, segment_offset holds the constant
 * and offset is 0. For an entry into an iterated (NSITER) segment
 * segment_offset is a logical offset in the expanded data and offset is 0:
 * the stored file bytes are iteration records, not code. has_file_offset is
 * true only when offset names stored, non-iterated bytes of the segment. */
typedef struct xx_ne_entry_s {
    uint32_t ordinal;
    uint16_t segment_index;
    uint16_t segment_offset;
    uint64_t offset;
    bool is_initial;
    bool is_movable;
    xx_ne_entry_kind_t kind;
    /** Bundle indicator byte (0 for the initial record, 0xFE constant, 0xFF movable). */
    uint8_t bundle_type;
    /** Entry flag byte (bit 0 exported, bit 1 shared data; 0 for the initial record). */
    uint8_t flags;
    bool is_constant;
    bool is_iterated;
    bool has_file_offset;
} xx_ne_entry;

/** Every field of the 64-byte DOS (MZ) header, as stored (little endian). */
typedef struct xx_ne_dos_header_s {
    uint16_t e_magic;
    uint16_t e_cblp;
    uint16_t e_cp;
    uint16_t e_crlc;
    uint16_t e_cparhdr;
    uint16_t e_minalloc;
    uint16_t e_maxalloc;
    uint16_t e_ss;
    uint16_t e_sp;
    uint16_t e_csum;
    uint16_t e_ip;
    uint16_t e_cs;
    uint16_t e_lfarlc;
    uint16_t e_ovno;
    uint16_t e_res[4];
    uint16_t e_oemid;
    uint16_t e_oeminfo;
    uint16_t e_res2[10];
    uint32_t e_lfanew;
} xx_ne_dos_header;

/** Every field of the 64-byte NE header, as stored. Table offsets are relative
 * to the NE header except nonresident_name_table_offset (file relative). */
typedef struct xx_ne_header_s {
    uint16_t signature;                       /**< 0x00 "NE" */
    uint8_t linker_version;                   /**< 0x02 */
    uint8_t linker_revision;                  /**< 0x03 */
    uint16_t entry_table_offset;              /**< 0x04 */
    uint16_t entry_table_size;                /**< 0x06 */
    uint32_t file_load_crc;                   /**< 0x08 */
    uint16_t flags;                           /**< 0x0C program/library flags */
    uint16_t auto_data_segment;               /**< 0x0E */
    uint16_t heap_size;                       /**< 0x10 initial local heap */
    uint16_t stack_size;                      /**< 0x12 */
    uint32_t initial_cs_ip;                   /**< 0x14 IP low word, CS segment number high word */
    uint32_t initial_ss_sp;                   /**< 0x18 SP low word, SS segment number high word */
    uint16_t segment_count;                   /**< 0x1C */
    uint16_t module_reference_count;          /**< 0x1E */
    uint16_t nonresident_name_table_size;     /**< 0x20 */
    uint16_t segment_table_offset;            /**< 0x22 */
    uint16_t resource_table_offset;           /**< 0x24 */
    uint16_t resident_name_table_offset;      /**< 0x26 */
    uint16_t module_reference_table_offset;   /**< 0x28 */
    uint16_t imported_name_table_offset;      /**< 0x2A */
    uint32_t nonresident_name_table_offset;   /**< 0x2C file relative */
    uint16_t movable_entry_count;             /**< 0x30 */
    uint16_t alignment_shift;                 /**< 0x32 (0 means 9) */
    uint16_t resource_segment_count;          /**< 0x34 OS/2 resource count */
    uint8_t target_os;                        /**< 0x36 */
    uint8_t other_flags;                      /**< 0x37 */
    uint16_t gangload_offset;                 /**< 0x38 return-thunk / fast-load area offset (sectors) */
    uint16_t gangload_size;                   /**< 0x3A segment-reference thunks / fast-load length (sectors) */
    uint16_t minimum_code_swap_size;          /**< 0x3C */
    uint16_t expected_windows_version;        /**< 0x3E */
} xx_ne_header;

typedef struct xx_ne {
    Abstractformat format;
    uint32_t ne_offset;
    uint16_t entry_table_offset;
    uint16_t entry_table_size;
    uint32_t file_load_crc;
    uint16_t flags;
    uint32_t initial_cs_ip;
    uint32_t initial_ss_sp;
    uint16_t segment_count;
    uint16_t module_reference_count;
    uint16_t nonresident_name_table_size;
    uint16_t segment_table_offset;
    uint16_t resource_table_offset;
    uint16_t resident_name_table_offset;
    uint16_t module_reference_table_offset;
    uint16_t imported_name_table_offset;
    uint32_t nonresident_name_table_offset;
    uint16_t movable_entry_count;
    uint16_t alignment_shift;
    uint16_t resource_segment_count;
    uint8_t target_os;
    uint8_t other_flags;
    uint16_t expected_version;
    /** Number of complete segment records available in the input. This may
     * be smaller than segment_count for damaged files. */
    uint16_t parsed_segment_count;
    /** Bounded alignment used for segment and entry offsets (maximum 15). */
    uint16_t effective_alignment_shift;
    /** Input-bounded spans used by the data-structure stream. The raw header
     * sizes and offsets above are retained for inspection. */
    uint32_t parsed_entry_table_size;
    uint32_t parsed_resource_table_size;
    uint32_t parsed_nonresident_name_table_size;
    xx_ne_segment *segments;
    uint32_t entry_count;
    xx_ne_entry *entries;
} xx_ne;

typedef xx_ne xx_ne_t;
typedef xx_ne XNE;

XXFC_API void xx_ne_init(xx_ne *ne, xx_io_device *device, int64_t base_address);
XXFC_API xx_ne *xx_ne_create(xx_io_device *device, int64_t base_address);
XXFC_API void xx_ne_destroy(xx_ne *ne);
XXFC_API void xx_ne_free(xx_ne *ne);

XXFC_API bool xx_ne_check_is_valid(Abstractformat *self, xx_pd_struct *pd);
XXFC_API bool xx_ne_handle_base_info(Abstractformat *self, xx_pd_struct *pd);
XXFC_API int64_t xx_ne_get_format_size(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_ne_get_number_of_imports(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_ne_get_number_of_exports(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_ne_get_number_of_resources(Abstractformat *self, xx_pd_struct *pd);
XXFC_API bool xx_ne_get_memory_map(Abstractformat *self, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd);

XXFC_API uint16_t xx_ne_get_number_of_segments(const xx_ne *ne);
XXFC_API const xx_ne_segment *xx_ne_get_segment(const xx_ne *ne, uint16_t index);
XXFC_API uint32_t xx_ne_get_number_of_entries(const xx_ne *ne);
XXFC_API const xx_ne_entry *xx_ne_get_entry(const xx_ne *ne, uint32_t index);

/* ------------------------------------------------------------------ headers */

/** Read every DOS header field of the reader's input. False when the input
 * has no complete 64-byte MZ header. Works before handle_base_info. */
XXFC_API bool xx_ne_get_dos_header(const xx_ne *ne, xx_ne_dos_header *header);
/** Read every NE header field from the located NE header (full e_lfanew or
 * the legacy low-word fallback, as the reader uses). False when the input
 * has no complete NE header. Works before handle_base_info. */
XXFC_API bool xx_ne_get_header(const xx_ne *ne, xx_ne_header *header);
/** File offset (relative to the reader base) of the located NE header, or -1. */
XXFC_API int64_t xx_ne_get_header_offset(const xx_ne *ne);

/* ------------------------------------------------- module reference cursor */

/** One module-reference table entry. index is the 1-based module number used
 * by import relocations. name holds the raw name bytes (no code page; NUL
 * terminated, name_length bytes, may contain NUL). When name_offset does not
 * point at a complete name inside the imported-name table, name_valid is
 * false and name is empty. Offsets are relative to the reader base. */
typedef struct xx_ne_module_reference_s {
    uint32_t index;
    int64_t offset;            /**< position of the 2-byte table entry */
    uint16_t name_offset;      /**< relative to the imported-name table */
    int64_t name_file_offset;  /**< position of the name's length byte, or -1 */
    bool name_valid;
    uint8_t name_length;
    char name[256];
} xx_ne_module_reference;

/** Streaming state of the module-reference cursor (same pattern as the
 * generic import cursor). damaged is set when the declared table extends past
 * the input: the complete entries before that point are still yielded.
 * failed is set on cancellation or allocation failure. */
typedef struct xx_ne_module_reference_state_s {
    Abstractformat *format;
    xx_ne_module_reference current_record;
    bool has_record;
    bool failed;
    bool damaged;
    int64_t current_index;
    int64_t total_records;
    void *internal_state;
} xx_ne_module_reference_state;

/** Number of records the module-reference cursor yields. */
XXFC_API uint64_t xx_ne_get_number_of_module_references(Abstractformat *format, xx_pd_struct *pd);
/** Open the cursor positioned on the first record (has_record false when the
 * table is absent or empty). Never NULL except on allocation failure; free it
 * with xx_ne_free_module_references_reading. The cursor does not need
 * handle_base_info and does not move the device position. */
XXFC_API xx_ne_module_reference_state *xx_ne_create_module_references_reading(Abstractformat *format, xx_pd_struct *pd);
/** Current record, or NULL when the cursor has none. */
XXFC_API const xx_ne_module_reference *xx_ne_get_current_module_reference(Abstractformat *format, xx_ne_module_reference_state *state);
/** Advance; false at the end (total_records set) or on failure (failed set). */
XXFC_API bool xx_ne_module_reference_move_to_next(Abstractformat *format, xx_ne_module_reference_state *state, xx_pd_struct *pd);
/** Free a cursor (NULL is accepted). */
XXFC_API void xx_ne_free_module_references_reading(Abstractformat *format, xx_ne_module_reference_state *state);

/* ------------------------------------------------------------ name cursor */

/** One record of the resident or non-resident name table. The first record
 * of each table (index 0) is the module name (resident) or the module
 * description (non-resident); is_module_name marks it. Names are raw bytes
 * as for xx_ne_module_reference. NE has no symbol table beyond these two name
 * tables (debug information, if any, lives in the overlay in a
 * compiler-specific format); this cursor is the NE symbol source. */
typedef struct xx_ne_name_s {
    uint32_t index;        /**< 0-based record index within its table */
    bool is_resident;
    bool is_module_name;
    uint16_t ordinal;
    int64_t offset;        /**< position of the length byte */
    uint8_t length;
    char name[256];
} xx_ne_name;

/** Streaming state of the name cursor: all resident names, then all
 * non-resident names. A table ends at a zero length byte, at its bound (the
 * next declared table for the resident table, the declared byte count clipped
 * to the input for the non-resident table) or at the first incomplete record;
 * an incomplete record sets damaged and the cursor continues with the next
 * table. At most 65536 records per table are yielded. */
typedef struct xx_ne_name_state_s {
    Abstractformat *format;
    xx_ne_name current_record;
    bool has_record;
    bool failed;
    bool damaged;
    int64_t current_index;
    int64_t total_records;
    void *internal_state;
} xx_ne_name_state;

/** Number of records the name cursor yields (both tables). */
XXFC_API uint64_t xx_ne_get_number_of_names(Abstractformat *format, xx_pd_struct *pd);
/** Open the name cursor on its first record; free with xx_ne_free_names_reading.
 * Same conventions as the module-reference cursor. */
XXFC_API xx_ne_name_state *xx_ne_create_names_reading(Abstractformat *format, xx_pd_struct *pd);
/** Current name record, or NULL. */
XXFC_API const xx_ne_name *xx_ne_get_current_name(Abstractformat *format, xx_ne_name_state *state);
/** Advance; false at the end or on failure. */
XXFC_API bool xx_ne_name_move_to_next(Abstractformat *format, xx_ne_name_state *state, xx_pd_struct *pd);
/** Free a name cursor (NULL is accepted). */
XXFC_API void xx_ne_free_names_reading(Abstractformat *format, xx_ne_name_state *state);

/* ------------------------------------------------------ relocation cursor */

/** Target kind of an NE relocation (low two bits of the record's flag byte). */
typedef enum xx_ne_relocation_target_e {
    XX_NE_RELOCATION_INTERNAL_REFERENCE = 0,
    XX_NE_RELOCATION_IMPORT_ORDINAL = 1,
    XX_NE_RELOCATION_IMPORT_NAME = 2,
    XX_NE_RELOCATION_OS_FIXUP = 3
} xx_ne_relocation_target_t;

/** Source (address) types of the record's first byte. */
#define XX_NE_RELOCATION_SOURCE_LOBYTE 0U
#define XX_NE_RELOCATION_SOURCE_SEGMENT 2U
#define XX_NE_RELOCATION_SOURCE_FAR_ADDR 3U
#define XX_NE_RELOCATION_SOURCE_OFFSET 5U
#define XX_NE_RELOCATION_SOURCE_FAR_ADDR48 11U
#define XX_NE_RELOCATION_SOURCE_OFFSET32 13U

/** One raw per-segment relocation record (8 bytes after the segment data).
 * source_offset is the first patch site in the segment's logical data; for a
 * non-additive record further sites follow as a chain (see
 * xx_ne_get_relocation_chain). source_file_offset is the stored position of
 * the first site, or -1 for an iterated segment or a site outside the stored
 * bytes. Internal references: target_segment is the low byte of target1
 * (0xFF = movable; target_offset then holds the entry ordinal). Imports:
 * module_index is target1; module and procedure names are resolved through
 * the module-reference and imported-name tables (raw bytes; *_valid false
 * when the index or name offset is invalid). OS fixups: os_fixup_type is
 * target1. Offsets are relative to the reader base. */
typedef struct xx_ne_relocation_s {
    uint16_t segment_number;      /**< 1-based segment that owns the record */
    uint32_t index;               /**< 0-based record index within the segment */
    int64_t offset;               /**< position of the 8-byte record */
    uint8_t source_type;          /**< byte 0 as stored (address type) */
    uint8_t flags;                /**< byte 1 as stored */
    xx_ne_relocation_target_t target_type;
    bool is_additive;             /**< flags bit 2 */
    uint16_t source_offset;
    int64_t source_file_offset;
    uint16_t target1;             /**< raw word at +4 */
    uint16_t target2;             /**< raw word at +6 */
    uint8_t target_segment;
    bool is_movable_target;
    uint16_t target_offset;
    uint16_t module_index;
    bool module_index_valid;
    bool module_name_valid;
    uint8_t module_name_length;
    char module_name[256];
    uint16_t ordinal;             /**< IMPORT_ORDINAL */
    uint16_t name_offset;         /**< IMPORT_NAME, relative to the imported-name table */
    bool name_valid;
    uint8_t name_length;
    char name[256];
    uint16_t os_fixup_type;
} xx_ne_relocation;

/** Streaming state of the relocation cursor. damaged is set when a segment's
 * relocation block is truncated by the end of input: its complete records
 * are yielded and the cursor goes on with the next segment. */
typedef struct xx_ne_relocation_state_s {
    Abstractformat *format;
    xx_ne_relocation current_record;
    bool has_record;
    bool failed;
    bool damaged;
    int64_t current_index;
    int64_t total_records;
    void *internal_state;
} xx_ne_relocation_state;

/** Location of a segment's relocation block: offset of its 16-bit count
 * (relative to the reader base) and the declared count. False when the
 * segment has no relocation flag, no stored data, or the count word is
 * outside the input. segment_number is 1-based. */
XXFC_API bool xx_ne_get_segment_relocation_table(Abstractformat *format, uint16_t segment_number, int64_t *offset, uint16_t *declared_count, xx_pd_struct *pd);
/** Relocation records of one segment (segment_number 1-based) or, with
 * segment_number 0, of every segment in table order. */
XXFC_API uint64_t xx_ne_get_number_of_relocations(Abstractformat *format, uint16_t segment_number, xx_pd_struct *pd);
/** Open the relocation cursor (segment_number 0 = all segments) on its first
 * record; free with xx_ne_free_relocations_reading. Same conventions as the
 * module-reference cursor. */
XXFC_API xx_ne_relocation_state *xx_ne_create_relocations_reading(Abstractformat *format, uint16_t segment_number, xx_pd_struct *pd);
/** Current relocation record, or NULL. */
XXFC_API const xx_ne_relocation *xx_ne_get_current_relocation(Abstractformat *format, xx_ne_relocation_state *state);
/** Advance; false at the end or on failure. */
XXFC_API bool xx_ne_relocation_move_to_next(Abstractformat *format, xx_ne_relocation_state *state, xx_pd_struct *pd);
/** Free a relocation cursor (NULL is accepted). */
XXFC_API void xx_ne_free_relocations_reading(Abstractformat *format, xx_ne_relocation_state *state);
/** Random access: decode relocation record `index` (0-based) of one segment
 * (segment_number 1-based) into *record, exactly as the cursor would yield
 * it, without walking the records before it. False when the segment has no
 * relocation block, index is at or past the records present in the file
 * (min of the declared count and what fits), or a read fails. */
XXFC_API bool xx_ne_get_relocation(Abstractformat *format, uint16_t segment_number, uint32_t index, xx_ne_relocation *record, xx_pd_struct *pd);

/** How a relocation chain walk ended. */
typedef enum xx_ne_chain_status_e {
    XX_NE_CHAIN_END = 0,      /**< reached the 0xFFFF terminator (or the record is additive) */
    XX_NE_CHAIN_LOOP,         /**< a link points back to a visited site */
    XX_NE_CHAIN_OUTSIDE_DATA, /**< a link word lies outside the segment's stored/expanded bytes */
    XX_NE_CHAIN_CAPACITY,     /**< offsets[] was full; count is the number stored */
    XX_NE_CHAIN_ERROR         /**< invalid segment, input error or cancellation */
} xx_ne_chain_status_t;

/** Walk the patch-site chain of a relocation through the segment's logical
 * bytes (file bytes; iterated segments are expanded first). An additive
 * record has exactly one site. Each site is visited at most once (a revisit
 * ends with LOOP), so the walk ends after at most 65536 steps. offsets may be
 * NULL with capacity 0 to count the sites. Returns the status; *count receives
 * the number of sites found (all of them unless CAPACITY or ERROR). */
XXFC_API xx_ne_chain_status_t xx_ne_get_relocation_chain(Abstractformat *format, const xx_ne_relocation *relocation, uint16_t *offsets, uint32_t capacity,
                                                         uint32_t *count, xx_pd_struct *pd);

/* --------------------------------------------------- OS/2 resource cursor */

/** One OS/2-layout resource. The OS/2 resource table is resource_segment_count
 * pairs of {type id, name id}; resource i lives in segment
 * segment_count - resource_segment_count + 1 + i. offset/size are the stored
 * bytes of that segment (relative to the reader base; -1/0 when the segment
 * has no stored data). */
typedef struct xx_ne_os2_resource_s {
    uint32_t index;          /**< 0-based */
    int64_t entry_offset;    /**< position of the 4-byte table entry */
    uint16_t type_id;
    uint16_t name_id;
    uint16_t segment_number; /**< 1-based; 0 when the segment table lacks it */
    int64_t offset;
    int64_t size;
    uint16_t segment_flags;
    uint16_t minimum_allocation;
} xx_ne_os2_resource;

/** Streaming state of the OS/2 resource cursor. damaged is set when the
 * declared table extends past the input or past the next table. */
typedef struct xx_ne_os2_resource_state_s {
    Abstractformat *format;
    xx_ne_os2_resource current_record;
    bool has_record;
    bool failed;
    bool damaged;
    int64_t current_index;
    int64_t total_records;
    void *internal_state;
} xx_ne_os2_resource_state;

/** True when the file uses the OS/2 resource layout: target OS 1 (OS/2) and a
 * non-zero resource count at header offset 0x34. Windows files use the
 * existing Windows-layout cursor (xx_format_create_resources_reading). */
XXFC_API bool xx_ne_has_os2_resources(Abstractformat *format, xx_pd_struct *pd);
/** Number of records the OS/2 resource cursor yields (0 for Windows files). */
XXFC_API uint64_t xx_ne_get_number_of_os2_resources(Abstractformat *format, xx_pd_struct *pd);
/** Open the OS/2 resource cursor on its first record (no records unless
 * xx_ne_has_os2_resources); free with xx_ne_free_os2_resources_reading. */
XXFC_API xx_ne_os2_resource_state *xx_ne_create_os2_resources_reading(Abstractformat *format, xx_pd_struct *pd);
/** Current OS/2 resource record, or NULL. */
XXFC_API const xx_ne_os2_resource *xx_ne_get_current_os2_resource(Abstractformat *format, xx_ne_os2_resource_state *state);
/** Advance; false at the end or on failure. */
XXFC_API bool xx_ne_os2_resource_move_to_next(Abstractformat *format, xx_ne_os2_resource_state *state, xx_pd_struct *pd);
/** Free an OS/2 resource cursor (NULL is accepted). */
XXFC_API void xx_ne_free_os2_resources_reading(Abstractformat *format, xx_ne_os2_resource_state *state);

/* ------------------------------------------- iterated segment expansion */

/** One NSITER iteration record: count repetitions of length pattern bytes. */
typedef struct xx_ne_iteration_record_s {
    int64_t offset;          /**< position of the 4-byte record head */
    uint16_t count;          /**< number of iterations */
    uint16_t length;         /**< bytes per iteration */
    int64_t data_offset;     /**< position of the pattern bytes */
    uint32_t logical_offset; /**< where the first iteration lands in the expanded data */
    uint32_t logical_size;   /**< count * length, clipped to the minimum allocation */
} xx_ne_iteration_record;

/** Result of an expansion. */
typedef enum xx_ne_expand_status_e {
    XX_NE_EXPAND_OK = 0,      /**< all stored records expanded within the allocation */
    XX_NE_EXPAND_NOT_ITERATED,/**< the segment is not iterated: the stored bytes are returned */
    XX_NE_EXPAND_CLIPPED,     /**< expansion reached the minimum allocation size and was cut */
    XX_NE_EXPAND_TRUNCATED,   /**< the stored records end in an incomplete record */
    XX_NE_EXPAND_ERROR        /**< invalid segment, no stored data, input error or cancellation */
} xx_ne_expand_status_t;

/** Iteration records of an iterated segment (segment_number 1-based), in
 * stored order. records may be NULL with capacity 0; *count receives the
 * total number of complete records (at most stored size / 4). Status as for
 * xx_ne_expand_segment. */
XXFC_API xx_ne_expand_status_t xx_ne_get_iteration_records(Abstractformat *format, uint16_t segment_number, xx_ne_iteration_record *records,
                                                           uint32_t capacity, uint32_t *count, xx_pd_struct *pd);
/** Logical (expanded) contents of a segment: for an iterated segment the
 * iteration records expanded and bounded by the minimum allocation size
 * (0 = 65536); for any other segment its stored bytes. Relocations are not
 * applied (the bytes stay the file's). buffer may be NULL with capacity 0 to
 * get the size; *size receives the full logical size, of which at most
 * capacity bytes are written. */
XXFC_API xx_ne_expand_status_t xx_ne_expand_segment(Abstractformat *format, uint16_t segment_number, uint8_t *buffer, uint32_t capacity,
                                                    uint32_t *size, xx_pd_struct *pd);

static inline Abstractformat *xx_ne_to_format(xx_ne *ne)
{
    return ne ? &ne->format : NULL;
}

static inline const Abstractformat *xx_ne_to_format_const(const xx_ne *ne)
{
    return ne ? &ne->format : NULL;
}

#ifdef __cplusplus
}
#endif

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_ne_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_ne_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_ne_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_ne_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_ne_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif /* XXFCLIB_FORMAT_NE_H */
