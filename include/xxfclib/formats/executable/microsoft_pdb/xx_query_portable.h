/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_QUERY_PORTABLE_H
#define XX_QUERY_PORTABLE_H
#include "xxfclib/formats/executable/microsoft_pdb/xx_microsoft_pdb_portable.h"
#ifdef __cplusplus
extern "C"
{
#endif
    /* Format-only extension. Input bytes are borrowed until close. All other
     * pointers are borrowed from the decoder. No native address interpretation. */
    typedef enum xx_qp_status
    {
        XX_QP_OK,
        XX_QP_BAD,
        XX_QP_MEMORY,
        XX_QP_LIMIT,
        XX_QP_OTHER
    } xx_qp_status;
    typedef struct xx_qp_blob
    {
        const uint8_t *data;
        size_t size;
    } xx_qp_blob;
    typedef struct xx_qp_point
    {
        uint32_t offset, document, line, column, end_line, end_column;
        bool hidden;
    } xx_qp_point;
    typedef struct xx_qp_document
    {
        const char *name;
        uint8_t hash_algorithm[16], language[16];
        xx_qp_blob hash, embedded_source;
        bool has_embedded_source;
    } xx_qp_document;
    typedef struct xx_qp_local
    {
        const char *name;
        uint16_t attributes, slot;
        xx_qp_blob signature, value;
        uint8_t value_type;
        bool constant;
        /* A bad/unsupported constant is isolated to this row. Its raw signature
         * remains available and the provider returns an unavailable location. */
        xx_qp_status value_status;
    } xx_qp_local;
    typedef struct xx_qp_scope
    {
        uint32_t method, import_scope, start, end, parent;
        uint32_t variable_start, variable_count, constant_start, constant_count;
    } xx_qp_scope;
    typedef struct xx_qp_import
    {
        uint32_t kind, assembly, type;
        xx_qp_blob alias, target;
    } xx_qp_import;
    typedef struct xx_qp_import_scope
    {
        uint32_t parent;
        const xx_qp_import *imports;
        size_t count;
    } xx_qp_import_scope;
    typedef struct xx_qp_async_step
    {
        uint32_t yield_offset, resume_offset, resume_method;
    } xx_qp_async_step;
    typedef struct xx_qp_hoisted_scope
    {
        uint32_t start, end;
    } xx_qp_hoisted_scope;
    typedef struct xx_qp_custom
    {
        uint32_t parent_table, parent_row;
        uint8_t kind[16];
        xx_qp_blob value;
    } xx_qp_custom;
    typedef struct xx_qp_method
    {
        const xx_qp_point *points;
        size_t point_count;
        uint32_t first_scope, scope_count, local_signature, kickoff, move_next;
        bool has_catch_handler;
        bool has_async, has_hoisted;
        uint32_t catch_handler;
        const xx_qp_async_step *async_steps;
        size_t async_count;
        const xx_qp_hoisted_scope *hoisted;
        size_t hoisted_count;
    } xx_qp_method;
    typedef struct xx_qp_file
    {
        xx_ms_pdb_portable_details info;
        const xx_qp_document *documents;
        const xx_qp_method *methods;
        const xx_qp_scope *scopes;
        const xx_qp_local *variables, *constants;
        const xx_qp_import_scope *imports;
        size_t document_count, method_count, scope_count, variable_count, constant_count, import_count;
        /* methods has method_def_count slots even if the MDI table is absent.
         * method_count is the physical MDI row count, matching SRM enumeration. */
        size_t method_def_count;
        xx_qp_blob source_link;
        const xx_qp_custom *custom;
        size_t custom_count;
        void *private_data;
    } xx_qp_file;
    typedef struct xx_qp_pe
    {
        const uint8_t *bytes;
        size_t size;
        uint32_t sections, section_count, headers_size, cli_rva;
        uint16_t machine;
        uint8_t address_size;
        uint64_t image_base;
        uint32_t image_size;
        bool has_codeview, has_embedded;
        uint8_t guid[16];
        uint32_t stamp, age;
        const char *pdb_path;
        xx_qp_blob embedded;
    } xx_qp_pe;
    XXFC_API xx_qp_status xx_qp_open(const void *, size_t, size_t max_records, size_t max_bytes, xx_qp_file *);
    XXFC_API void xx_qp_close(xx_qp_file *);
    /* Signed integers use width-dependent sign extension, including negative
     * non-minimal-width representations. Reserved prefixes are rejected. */
    XXFC_API xx_qp_status xx_qp_uint(xx_qp_blob, size_t *, uint32_t *);
    XXFC_API xx_qp_status xx_qp_int(xx_qp_blob, size_t *, int32_t *);
    XXFC_API xx_qp_status xx_qp_pe_open(const void *, size_t, xx_qp_pe *);
    XXFC_API xx_qp_status xx_qp_pe_inflate(const xx_qp_pe *, size_t, uint8_t **, size_t *);
    XXFC_API xx_qp_status xx_qp_pe_match(const xx_qp_pe *, const xx_qp_file *);
    /* Returns method body lengths, indexed by MethodDef RID minus one; absent
     * bodies have length zero. Caller releases the array using xx_mem_free. */
    XXFC_API xx_qp_status xx_qp_pe_method_sizes(const xx_qp_pe *, size_t, uint32_t **, size_t *);
#ifdef __cplusplus
}
#endif
#endif
