/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XXFCLIB_FORMAT_PE_H
#define XXFCLIB_FORMAT_PE_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_PE_SIGNATURE UINT32_C(0x00004550)
#define XX_PE_MAGIC_32 UINT16_C(0x010b)
#define XX_PE_MAGIC_64 UINT16_C(0x020b)

/* The ids are defined by xxdatastructs src/datastructs/pe.xxds and must match it. */
typedef enum xx_pe_data_struct_id_e {
    XX_PE_DATA_STRUCT_UNKNOWN = 0,
    XX_PE_DATA_STRUCT_DOS_HEADER,
    XX_PE_DATA_STRUCT_NT_SIGNATURE,
    XX_PE_DATA_STRUCT_FILE_HEADER,
    XX_PE_DATA_STRUCT_OPTIONAL_HEADER32,
    XX_PE_DATA_STRUCT_DATA_DIRECTORY,
    XX_PE_DATA_STRUCT_SECTION_HEADER,
    XX_PE_DATA_STRUCT_OPTIONAL_HEADER64,
    XX_PE_DATA_STRUCT_DOS_STUB,
    XX_PE_DATA_STRUCT_COFF_SYMBOL,
    XX_PE_DATA_STRUCT_COFF_AUX_SYMBOL,
    XX_PE_DATA_STRUCT_COFF_AUX_FUNCTION_DEFINITION,
    XX_PE_DATA_STRUCT_COFF_AUX_BF_EF,
    XX_PE_DATA_STRUCT_COFF_AUX_WEAK_EXTERNAL,
    XX_PE_DATA_STRUCT_COFF_AUX_FILE,
    XX_PE_DATA_STRUCT_COFF_AUX_SECTION_DEFINITION,
    XX_PE_DATA_STRUCT_COFF_AUX_CLR_TOKEN,
    XX_PE_DATA_STRUCT_COFF_STRING_TABLE_HEADER,
    XX_PE_DATA_STRUCT_COFF_STRING,
    XX_PE_DATA_STRUCT_COFF_RELOCATION,
    XX_PE_DATA_STRUCT_COFF_LINE_NUMBER,
    XX_PE_DATA_STRUCT_EXPORT_DIRECTORY,
    XX_PE_DATA_STRUCT_EXPORT_ADDRESS_TABLE,
    XX_PE_DATA_STRUCT_EXPORT_NAME_POINTER_TABLE,
    XX_PE_DATA_STRUCT_EXPORT_ORDINAL_TABLE,
    XX_PE_DATA_STRUCT_EXPORT_FORWARDER,
    XX_PE_DATA_STRUCT_IMPORT_DESCRIPTOR,
    XX_PE_DATA_STRUCT_THUNK32,
    XX_PE_DATA_STRUCT_THUNK64,
    XX_PE_DATA_STRUCT_IMPORT_BY_NAME,
    XX_PE_DATA_STRUCT_ASCII_STRING,
    XX_PE_DATA_STRUCT_RESOURCE_DIRECTORY,
    XX_PE_DATA_STRUCT_RESOURCE_DIRECTORY_ENTRY,
    XX_PE_DATA_STRUCT_RESOURCE_STRING,
    XX_PE_DATA_STRUCT_RESOURCE_DATA_ENTRY,
    XX_PE_DATA_STRUCT_RESOURCE_PAYLOAD,
    XX_PE_DATA_STRUCT_RUNTIME_FUNCTION_X64,
    XX_PE_DATA_STRUCT_RUNTIME_FUNCTION_IA64,
    XX_PE_DATA_STRUCT_RUNTIME_FUNCTION_ARM,
    XX_PE_DATA_STRUCT_RUNTIME_FUNCTION_ARM64,
    XX_PE_DATA_STRUCT_RUNTIME_FUNCTION_MIPS,
    XX_PE_DATA_STRUCT_RUNTIME_FUNCTION_ALPHA32,
    XX_PE_DATA_STRUCT_RUNTIME_FUNCTION_ALPHA64,
    XX_PE_DATA_STRUCT_RUNTIME_FUNCTION_CE,
    XX_PE_DATA_STRUCT_UNWIND_INFO,
    XX_PE_DATA_STRUCT_UNWIND_CODE,
    XX_PE_DATA_STRUCT_UNWIND_HANDLER,
    XX_PE_DATA_STRUCT_UNWIND_CHAINED_FUNCTION,
    XX_PE_DATA_STRUCT_ARM64_XDATA_HEADER,
    XX_PE_DATA_STRUCT_ARM64_XDATA_EXTENDED,
    XX_PE_DATA_STRUCT_ARM64_EPILOG_SCOPE,
    XX_PE_DATA_STRUCT_WIN_CERTIFICATE,
    XX_PE_DATA_STRUCT_BASE_RELOCATION_BLOCK,
    XX_PE_DATA_STRUCT_BASE_RELOCATION_ENTRY,
    XX_PE_DATA_STRUCT_DEBUG_DIRECTORY,
    XX_PE_DATA_STRUCT_DEBUG_COFF_SYMBOLS_HEADER,
    XX_PE_DATA_STRUCT_CODEVIEW_RSDS,
    XX_PE_DATA_STRUCT_CODEVIEW_NB10,
    XX_PE_DATA_STRUCT_DEBUG_MISC,
    XX_PE_DATA_STRUCT_DEBUG_FPO,
    XX_PE_DATA_STRUCT_DEBUG_OMAP,
    XX_PE_DATA_STRUCT_DEBUG_VC_FEATURE,
    XX_PE_DATA_STRUCT_DEBUG_POGO_HEADER,
    XX_PE_DATA_STRUCT_DEBUG_POGO_ENTRY,
    XX_PE_DATA_STRUCT_DEBUG_EMBEDDED_PORTABLE_PDB,
    XX_PE_DATA_STRUCT_DEBUG_REPRO_HASH_HEADER,
    XX_PE_DATA_STRUCT_DEBUG_GUID,
    XX_PE_DATA_STRUCT_DEBUG_EX_DLL_CHARACTERISTICS,
    XX_PE_DATA_STRUCT_DEBUG_RAW,
    XX_PE_DATA_STRUCT_ARCHITECTURE_HEADER,
    XX_PE_DATA_STRUCT_ARCHITECTURE_ENTRY,
    XX_PE_DATA_STRUCT_TLS_DIRECTORY32,
    XX_PE_DATA_STRUCT_TLS_DIRECTORY64,
    XX_PE_DATA_STRUCT_TLS_CALLBACK32,
    XX_PE_DATA_STRUCT_TLS_CALLBACK64,
    XX_PE_DATA_STRUCT_TLS_TEMPLATE,
    XX_PE_DATA_STRUCT_LOAD_CONFIG32,
    XX_PE_DATA_STRUCT_LOAD_CONFIG64,
    XX_PE_DATA_STRUCT_LOAD_CONFIG_CODE_INTEGRITY,
    XX_PE_DATA_STRUCT_LOAD_CONFIG_SE_HANDLER,
    XX_PE_DATA_STRUCT_LOAD_CONFIG_GUARD_FUNCTION,
    XX_PE_DATA_STRUCT_LOAD_CONFIG_GUARD_IAT_ENTRY,
    XX_PE_DATA_STRUCT_LOAD_CONFIG_GUARD_LONGJUMP,
    XX_PE_DATA_STRUCT_LOAD_CONFIG_GUARD_EH_CONTINUATION,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION_TABLE,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION32,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION64,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION32_V2,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION64_V2,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION_PROLOGUE,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION_EPILOGUE,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION_IMPORT_CONTROL,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION_ARM64_IMPORT_CONTROL,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION_INDIR,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION_SWITCHTABLE,
    XX_PE_DATA_STRUCT_FUNCTION_OVERRIDE_HEADER,
    XX_PE_DATA_STRUCT_FUNCTION_OVERRIDE_ENTRY,
    XX_PE_DATA_STRUCT_BDD_INFO,
    XX_PE_DATA_STRUCT_BDD_NODE,
    XX_PE_DATA_STRUCT_HOT_PATCH_INFO,
    XX_PE_DATA_STRUCT_HOT_PATCH_BASE,
    XX_PE_DATA_STRUCT_HOT_PATCH_MACHINE,
    XX_PE_DATA_STRUCT_HOT_PATCH_HASHES,
    XX_PE_DATA_STRUCT_ENCLAVE_CONFIG32,
    XX_PE_DATA_STRUCT_ENCLAVE_CONFIG64,
    XX_PE_DATA_STRUCT_ENCLAVE_IMPORT,
    XX_PE_DATA_STRUCT_VOLATILE_METADATA,
    XX_PE_DATA_STRUCT_BOUND_IMPORT_DESCRIPTOR,
    XX_PE_DATA_STRUCT_BOUND_FORWARDER_REF,
    XX_PE_DATA_STRUCT_DELAY_IMPORT_DESCRIPTOR,
    XX_PE_DATA_STRUCT_IAT32,
    XX_PE_DATA_STRUCT_IAT64,
    XX_PE_DATA_STRUCT_RESERVED_112,
    XX_PE_DATA_STRUCT_RESERVED_113,
    XX_PE_DATA_STRUCT_RESERVED_114,
    XX_PE_DATA_STRUCT_RESERVED_115,
    XX_PE_DATA_STRUCT_RESERVED_116,
    XX_PE_DATA_STRUCT_RESERVED_117,
    XX_PE_DATA_STRUCT_RESERVED_DIRECTORY_RAW,
    XX_PE_DATA_STRUCT_ARM32_XDATA_HEADER,
    XX_PE_DATA_STRUCT_ARM32_EPILOG_SCOPE,
    XX_PE_DATA_STRUCT_DYNAMIC_RELOCATION_ARM64X,
    XX_PE_DATA_STRUCT_ARM64X_FIXUP,
    XX_PE_DATA_STRUCT_ARM64X_DELTA,
    XX_PE_DATA_STRUCT_DEBUG_PDB_CHECKSUM,
    XX_PE_DATA_STRUCT_DEBUG_R2R_PERFMAP,
    XX_PE_DATA_STRUCT_CHPE_METADATA,
    XX_PE_DATA_STRUCT_ARM64EC_METADATA,
    XX_PE_DATA_STRUCT_CHPE_CODE_RANGE_ENTRY,
    XX_PE_DATA_STRUCT_CHPE_CODE_RANGE_TO_ENTRY_POINT,
    XX_PE_DATA_STRUCT_CHPE_REDIRECTION_ENTRY,
    XX_PE_DATA_STRUCT_VOLATILE_ACCESS,
    XX_PE_DATA_STRUCT_VOLATILE_INFO_RANGE,
    XX_PE_DATA_STRUCT_ARM32_XDATA_EXTENDED,
    XX_PE_DATA_STRUCT_DEBUG_FUNCTION_ENTRY32,
    XX_PE_DATA_STRUCT_DEBUG_FUNCTION_ENTRY64,
    XX_PE_DATA_STRUCT_POLICY_METADATA,
    XX_PE_DATA_STRUCT_POLICY_ENTRY32,
    XX_PE_DATA_STRUCT_POLICY_ENTRY64,
    /* 139..: the Rich header and resource contents */
    XX_PE_DATA_STRUCT_RICH_HEADER,
    XX_PE_DATA_STRUCT_RICH_ENTRY,
    XX_PE_DATA_STRUCT_RICH_FOOTER,
    XX_PE_DATA_STRUCT_VS_VERSIONINFO,
    XX_PE_DATA_STRUCT_VS_FIXEDFILEINFO,
    XX_PE_DATA_STRUCT_VS_STRINGFILEINFO,
    XX_PE_DATA_STRUCT_VS_STRINGTABLE,
    XX_PE_DATA_STRUCT_VS_STRING,
    XX_PE_DATA_STRUCT_VS_VARFILEINFO,
    XX_PE_DATA_STRUCT_VS_VAR,
    XX_PE_DATA_STRUCT_GRPICONDIR,
    XX_PE_DATA_STRUCT_GRPICONDIRENTRY,
    XX_PE_DATA_STRUCT_GRPCURSORDIRENTRY,
    XX_PE_DATA_STRUCT_CURSOR_HOTSPOT,
    XX_PE_DATA_STRUCT_BITMAPCOREHEADER,
    XX_PE_DATA_STRUCT_BITMAPINFOHEADER,
    XX_PE_DATA_STRUCT_BITMAPV4HEADER,
    XX_PE_DATA_STRUCT_BITMAPV5HEADER,
    XX_PE_DATA_STRUCT_RESOURCE_PNG,
    XX_PE_DATA_STRUCT_RESOURCE_STRING_TABLE_ENTRY,
    XX_PE_DATA_STRUCT_MESSAGE_RESOURCE_DATA,
    XX_PE_DATA_STRUCT_MESSAGE_RESOURCE_BLOCK,
    XX_PE_DATA_STRUCT_MESSAGE_RESOURCE_ENTRY,
    XX_PE_DATA_STRUCT_ACCELTABLEENTRY,
    XX_PE_DATA_STRUCT_DLGTEMPLATE,
    XX_PE_DATA_STRUCT_DLGTEMPLATEEX,
    XX_PE_DATA_STRUCT_MENUHEADER,
    XX_PE_DATA_STRUCT_MENUEX_TEMPLATE_HEADER,
    XX_PE_DATA_STRUCT_RESOURCE_TEXT,
    /* 168: the whole Rich header as one special (XX_DATA_STRUCT_TYPE_SPEC) structure */
    XX_PE_DATA_STRUCT_RICH_SIGNATURE,
    /* 169..170: the encrypted payload of a PE stub (header without magic) */
    XX_PE_DATA_STRUCT_PE_STUB_HEADER,
    XX_PE_DATA_STRUCT_PE_STUB_CIPHERTEXT,
    XX_PE_DATA_STRUCT_LAST = XX_PE_DATA_STRUCT_PE_STUB_CIPHERTEXT
} xx_pe_data_struct_id_t;

/* Source compatibility with the original PE32-only identifier. */
#define XX_PE_DATA_STRUCT_OPTIONAL_HEADER XX_PE_DATA_STRUCT_OPTIONAL_HEADER32

typedef struct xx_pe_section {
    char name[9];
    uint32_t virtual_size;
    uint32_t virtual_address;
    uint32_t raw_size;
    uint32_t raw_offset;
    uint32_t characteristics;
} xx_pe_section;

typedef struct xx_pe {
    Abstractformat format;
    uint32_t pe_offset;
    uint16_t machine;
    uint16_t number_of_sections;
    uint32_t timestamp;
    uint16_t optional_header_size;
    uint16_t characteristics;
    uint16_t optional_magic;
    uint32_t entry_point_rva;
    uint64_t image_base;
    uint32_t section_alignment;
    uint32_t file_alignment;
    uint32_t size_of_image;
    uint32_t size_of_headers;
    uint16_t subsystem;
    uint16_t dll_characteristics;
    uint32_t number_of_data_directories;
    uint32_t data_directory_rva[16];
    uint32_t data_directory_size[16];
    xx_pe_section *sections;
} xx_pe;

typedef xx_pe xx_pe_t;
typedef xx_pe XPE;

/** Semantic exception-region kind decoded from PE32+ unwind metadata. */
typedef enum xx_pe_exception_kind_e {
    XX_PE_EXCEPTION_UNSPECIFIED = 0,
    XX_PE_EXCEPTION_CATCH,
    XX_PE_EXCEPTION_FILTER,
    XX_PE_EXCEPTION_FINALLY
} xx_pe_exception_kind_t;

/** One protected address range and its language/runtime handler. */
typedef struct xx_pe_exception_region_s {
    uint64_t source;
    uint64_t from;
    uint64_t to;
    uint64_t handler;
    uint64_t filter;
    int64_t type_filter;
    xx_pe_exception_kind_t kind;
    bool catch_all;
    /** Best-effort MSVC RTTI type name. Empty for SEH and catch-all clauses. */
    char type[256];
} xx_pe_exception_region;

/** Streaming state for semantic PE exception regions. */
typedef struct xx_pe_exception_state_s {
    Abstractformat *format;
    xx_pe_exception_region current_region;
    bool has_region;
    int64_t current_index;
    int64_t total_regions;
    void *internal_state;
    void (*free_internal)(void *ptr);
} xx_pe_exception_state;

/** Optional stream providers, available when their build module is enabled. */
XXFC_API const StreamImport *xx_pe_get_stream_import(void);
XXFC_API const StreamExport *xx_pe_get_stream_export(void);
XXFC_API const StreamResources *xx_pe_get_stream_resources(void);
XXFC_API const StreamMetadata *xx_pe_get_stream_metadata(void);
XXFC_API const StreamSymbols *xx_pe_get_stream_symbols(void);

XXFC_API void xx_pe_init(xx_pe *pe, xx_io_device *device, int64_t base_address);
XXFC_API xx_pe *xx_pe_create(xx_io_device *device, int64_t base_address);
XXFC_API void xx_pe_destroy(xx_pe *pe);
XXFC_API void xx_pe_free(xx_pe *pe);

/** Quickly check MZ and PE signatures at an absolute device offset. */
XXFC_API bool xx_pe_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_pe_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
/** Return the largest section raw offset plus its FileAlignment-rounded raw size.
 * This is a file-layout extent for either is_mapped value; invalid headers return -1. */
XXFC_API int64_t xx_pe_size(xx_io_device *device, int64_t base_address, bool is_mapped);
/** PE detection, sizing, and streaming-search callbacks. */
XXFC_API Abstractextractor *xx_pe_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_pe_get_abstract_detector(void);
XXFC_API bool xx_pe_check_is_valid(Abstractformat *self, xx_pd_struct *pd);
XXFC_API bool xx_pe_handle_base_info(Abstractformat *self, xx_pd_struct *pd);
XXFC_API int64_t xx_pe_get_format_size(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_pe_get_number_of_imports(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_pe_get_number_of_exports(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_pe_get_number_of_resources(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_pe_get_number_of_metadata(Abstractformat *self, xx_pd_struct *pd);
XXFC_API uint64_t xx_pe_get_number_of_symbols(Abstractformat *self, xx_pd_struct *pd);

/** Decode x86-64 SEH scope tables and MSVC __CxxFrameHandler3 try blocks.
 * Malformed and cyclic unwind chains are bounded and skipped. */
XXFC_API uint64_t xx_pe_get_number_of_exception_regions(Abstractformat *self, xx_pd_struct *pd);
XXFC_API xx_pe_exception_state *xx_pe_create_exception_regions_reading(Abstractformat *self, xx_pd_struct *pd);
XXFC_API const xx_pe_exception_region *xx_pe_get_current_exception_region(Abstractformat *self, xx_pe_exception_state *state);
XXFC_API bool xx_pe_exception_region_move_to_next(Abstractformat *self, xx_pe_exception_state *state, xx_pd_struct *pd);
XXFC_API void xx_pe_free_exception_regions_reading(Abstractformat *self, xx_pe_exception_state *state);

XXFC_API xx_symbol_state *xx_pe_create_symbols_reading(Abstractformat *self, xx_pd_struct *pd);
XXFC_API const xx_symbol_record *xx_pe_get_current_symbol(Abstractformat *self, xx_symbol_state *state);
XXFC_API bool xx_pe_symbol_move_to_next(Abstractformat *self, xx_symbol_state *state, xx_pd_struct *pd);
XXFC_API void xx_pe_free_symbols_reading(Abstractformat *self, xx_symbol_state *state);

XXFC_API xx_import_state *xx_pe_create_imports_reading(Abstractformat *self, xx_pd_struct *pd);
XXFC_API const xx_import_record *xx_pe_get_current_import(Abstractformat *self, xx_import_state *state);
XXFC_API bool xx_pe_import_move_to_next(Abstractformat *self, xx_import_state *state, xx_pd_struct *pd);
XXFC_API void xx_pe_free_imports_reading(Abstractformat *self, xx_import_state *state);

XXFC_API xx_export_state *xx_pe_create_exports_reading(Abstractformat *self, xx_pd_struct *pd);
XXFC_API const xx_export_record *xx_pe_get_current_export(Abstractformat *self, xx_export_state *state);
XXFC_API bool xx_pe_export_move_to_next(Abstractformat *self, xx_export_state *state, xx_pd_struct *pd);
XXFC_API void xx_pe_free_exports_reading(Abstractformat *self, xx_export_state *state);

XXFC_API xx_resource_state *xx_pe_create_resources_reading(Abstractformat *self, xx_pd_struct *pd);
XXFC_API const xx_resource_record *xx_pe_get_current_resource(Abstractformat *self, xx_resource_state *state);
XXFC_API bool xx_pe_resource_move_to_next(Abstractformat *self, xx_resource_state *state, xx_pd_struct *pd);
XXFC_API void xx_pe_free_resources_reading(Abstractformat *self, xx_resource_state *state);

XXFC_API xx_metadata_state *xx_pe_create_metadata_reading(Abstractformat *self, xx_pd_struct *pd);
XXFC_API const xx_metadata_record *xx_pe_get_current_metadata(Abstractformat *self, xx_metadata_state *state);
XXFC_API bool xx_pe_metadata_move_to_next(Abstractformat *self, xx_metadata_state *state, xx_pd_struct *pd);
XXFC_API void xx_pe_free_metadata_reading(Abstractformat *self, xx_metadata_state *state);
XXFC_API bool xx_pe_get_memory_map(Abstractformat *self, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd);

/* XPE::getMode: the COFF machine (not the optional-header magic) selects the
 * 32- or 64-bit optional-header layout. */
XXFC_API bool xx_pe_machine_is_64(uint16_t machine);
XXFC_API bool xx_pe_is_64(const xx_pe *pe);
XXFC_API uint16_t xx_pe_get_machine(const xx_pe *pe);
XXFC_API uint32_t xx_pe_get_entry_point_rva(const xx_pe *pe);
XXFC_API uint64_t xx_pe_get_image_base(const xx_pe *pe);
XXFC_API uint16_t xx_pe_get_number_of_sections(const xx_pe *pe);
XXFC_API const xx_pe_section *xx_pe_get_section(const xx_pe *pe, uint16_t index);

/* ---- CodeView debug record (the PDB an image was linked with) ---------------- */

#define XX_PE_CODEVIEW_SIGNATURE_RSDS 0x53445352u /* "RSDS": PDB 7.00 (GUID + age) */
#define XX_PE_CODEVIEW_SIGNATURE_NB10 0x3031424Eu /* "NB10": PDB 2.00 (signature + age) */
#define XX_PE_CODEVIEW_PATH_MAX 1024              /* bytes of pdb_path, terminator included */

/** The first CodeView record of the debug directory
 *  (IMAGE_DEBUG_TYPE_CODEVIEW, CV_INFO_PDB70 or CV_INFO_PDB20). */
typedef struct xx_pe_codeview_info {
    uint32_t signature;                     /**< XX_PE_CODEVIEW_SIGNATURE_RSDS or _NB10 */
    uint8_t guid[16];                       /**< RSDS: the GUID as stored (Data1..3 little endian); NB10: zero */
    uint32_t nb10_signature;                /**< NB10: the time stamp signature; RSDS: 0 */
    uint32_t nb10_offset;                   /**< NB10: the CodeView offset (0); RSDS: 0 */
    uint32_t age;                           /**< The age the PDB must have (its DBI age) */
    char pdb_path[XX_PE_CODEVIEW_PATH_MAX]; /**< PDB path as stored (bytes up to the first zero), NUL terminated */
    bool is_path_truncated;                 /**< The stored path did not fit pdb_path */
    int64_t record_offset;                  /**< Device offset of the record */
    uint32_t record_size;                   /**< SizeOfData of its debug directory entry */
} xx_pe_codeview_info;

/** Read the first RSDS or NB10 CodeView record of the debug directory.
 *  Handles the base info (headers, sections) first when that was not done.
 *  The record is taken from PointerToRawData (from AddressOfRawData when that
 *  is 0); entries whose data lie outside the input are skipped. At most 256
 *  directory entries are looked at. Returns false (out zeroed) when there is
 *  no such record. */
XXFC_API bool xx_pe_get_codeview_info(xx_pe *pe, xx_pe_codeview_info *out);

/** The GUID of an RSDS record as text: "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}"
 *  (with_braces) or the 32 upper case hex digits of a symbol store path
 *  (without). out needs 39 / 33 bytes. Returns false if it is too small. */
XXFC_API bool xx_pe_codeview_guid_to_string(const uint8_t guid[16], bool with_braces, char *out, size_t out_size);

static inline Abstractformat *xx_pe_to_format(xx_pe *pe)
{
    return pe ? &pe->format : NULL;
}

static inline const Abstractformat *xx_pe_to_format_const(const xx_pe *pe)
{
    return pe ? &pe->format : NULL;
}

#include "xxfclib/formats/executable/pe/xx_pe_inspect.h"

#ifdef __cplusplus
}
#endif

#endif
