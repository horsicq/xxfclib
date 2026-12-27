/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Private state for the PE and CLI passes of the NFD engine.
 */
#ifndef XX_NFD_ENGINE_PE_H
#define XX_NFD_ENGINE_PE_H

#include "xx_nfd_engine_internal.h"
#include "xxfclib/formats/executable/dotnet/xx_dotnet_reader.h"
#include "xxfclib/rt/xx_rt.h"

typedef struct nfd_pe_match {
    const char *name;
    const xx_nfd_basic_info *header;
    const xx_nfd_basic_info *entry;
    const xx_nfd_basic_info *imports;
    const xx_nfd_basic_info *section;
    const xx_nfd_basic_info *resource;
    const xx_nfd_basic_info *overlay;
    const xx_nfd_basic_info *code;
    const xx_nfd_basic_info *entry_section;
} nfd_pe_match;

typedef struct nfd_pe_scan {
    xx_nfd_binary_state *state;
    xx_pd_struct *pd;
    xx_dotnet_inspection image;
    const xx_pe_inspect_section *code;
    const xx_pe_inspect_section *entry;
    const xx_pe_inspect_section *rdata;
    const xx_pe_inspect_section *data;
    bool checked_tobject;
    bool found_tobject;
    nfd_pe_match *matches;
    size_t count;
    size_t capacity;
} nfd_pe_scan;

static inline bool pe_equal(const char *a, const char *b) { return a && b && xx_rt_strcmp(a, b) == 0; }

static inline bool pe_put(nfd_pe_scan *scan, xx_nfd_result_group group, const char *type, const char *name, const char *version, const char *info)
{
    const xx_nfd_basic_info basic = {0, "PE", type, name, version, info};
    return xx_nfd_put_basic(scan->state, group, &basic, NULL, NULL, scan->pd);
}

const nfd_pe_match *xx_nfd_pe_match(const nfd_pe_scan *scan, const char *name);
bool xx_nfd_pe_after_marker(nfd_pe_scan *scan, const xx_pe_inspect_section *section, const char *marker, char *out, size_t capacity);
bool xx_nfd_dotnet_scan(nfd_pe_scan *scan);

#endif
