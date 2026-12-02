/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Reader-only layout and helpers. Never installed or included by xxsymbols. */
#ifndef XX_MICROSOFT_PDB_INTERNAL_H
#define XX_MICROSOFT_PDB_INTERNAL_H

#include "xx_microsoft_pdb_status.h"

typedef struct pdb_chunk {
    struct pdb_chunk *next;
    size_t used;
    size_t capacity;
} pdb_chunk;

typedef struct pdb_istr {
    const char *string;
    uint32_t hash;
    uint32_t length;
} pdb_istr;

typedef struct pdb_pmap_entry {
    const char *key; /* interned string */
    uint32_t value;
} pdb_pmap_entry;

typedef struct pdb_pmap {
    pdb_pmap_entry *entries;
    size_t capacity;
    size_t count;
} pdb_pmap;

typedef struct pdb_stream_rec {
    uint32_t size; /* a nil stream holds 0, as in XPDB */
    uint32_t block_count;
    uint32_t dir_offset; /* offset of the block numbers inside the directory */
    bool is_nil;
} pdb_stream_rec;

typedef struct pdb_named {
    const char *name;
    uint32_t index;
} pdb_named;

struct xx_ms_pdb {
    xx_io_device *device;
    xx_pd_struct *pd;
    int64_t file_size;
    xx_ms_pdb_type type;
    bool is_legacy; /* JG: the 16t / ST records are normalised, see pdb_legacy_record */
    bool strict;    /* xx_ms_pdb_set_strict: decode correctly instead of the XPDB way */
    bool oom;       /* sticky: an allocation failed; results are incomplete, see xx_ms_pdb_oom */
    xx_ms_pdb_msf_header msf;

    /* string arena + intern table */
    pdb_chunk *chunks;
    pdb_istr *intern;
    size_t intern_capacity;
    size_t intern_count;
    uint8_t *scratch;
    size_t scratch_size;

    /* stream directory */
    bool streams_loaded;
    uint8_t *directory;
    int32_t directory_size;
    int32_t block_width; /* bytes per block number: 4 (DS) or 2 (JG) */
    pdb_stream_rec *streams;
    int32_t stream_count;

    /* cached stream headers */
    bool pdb_info_loaded;
    xx_ms_pdb_info pdb_info;
    uint32_t *features;
    pdb_named *named;
    size_t named_count;
    bool named_sorted;
    pdb_pmap named_map; /* name -> slot of `named` */

    bool tpi_loaded;
    xx_ms_pdb_tpi_info tpi_info;
    bool ipi_loaded;
    xx_ms_pdb_tpi_info ipi_info;

    bool dbi_loaded;
    xx_ms_pdb_dbi_info dbi_info;
    uint16_t *dbg_streams;

    bool modules_loaded;
    xx_ms_pdb_module *modules;
    size_t module_count;

    bool sections_loaded;
    xx_ms_pdb_section_header *sections;
    size_t section_count;

    bool portable_loaded;
    xx_ms_pdb_portable_info portable_info;
    xx_ms_pdb_md_stream *md_streams;

    /* type record cache, filled by xx_ms_pdb_load_types */
    bool types_loaded;
    uint8_t *type_records;
    int32_t type_records_size;
    int32_t *type_offsets;
    int32_t *type_sizes; /* legacy (JG) only: sizes of the normalised records */
    uint32_t type_offset_count;
    uint32_t type_index_begin;
    uint32_t type_index_end;
    pdb_pmap unique_names;
    pdb_pmap names;
    pdb_pmap hash_adjusters;
    uint8_t *names_stream;
    int32_t names_stream_size;
    bool names_stream_loaded;

    /* IPI record offsets, filled by the first xx_ms_pdb_get_id_by_index */
    bool ids_loaded;
    uint32_t *id_offsets; /* stream offsets of the records (header included) */
    uint32_t id_offset_count;
    uint32_t id_index_begin;
    uint8_t *id_record; /* one record, 0x10002 bytes at most */
};

/* Internal linkage across reader translation units; not a DLL export. */
void xx_ms_pdb_note_oom(xx_ms_pdb *pdb);

#endif
