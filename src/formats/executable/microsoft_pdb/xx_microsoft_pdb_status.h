/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Private bridge between xxfclib and xxsymbols, rebuilt together. Only the
 * three declarations below are exported. This is not an installed SDK
 * header; public headers and existing public signatures stay unchanged. */

#ifndef XX_MICROSOFT_PDB_STATUS_H
#define XX_MICROSOFT_PDB_STATUS_H

#include "xxfclib/formats/executable/microsoft_pdb/xx_microsoft_pdb.h"
#include "xxfclib/formats/executable/microsoft_pdb/xx_microsoft_pdb_debug.h"

#ifdef __cplusplus
extern "C" {
#endif

XXFC_API bool xx_ms_pdb_oom(const xx_ms_pdb *pdb);

/* Private companions preserve failure detail without changing public headers. */
XXFC_API xx_ms_pdb *xx_ms_pdb_open_status(xx_io_device *device, xx_pd_struct *pd, bool *oom);
XXFC_API char *xx_ms_pdb_sourcelink_map_checked(xx_ms_pdb *pdb, const xx_ms_pdb_sourcelink *sl, const char *path);

#ifdef __cplusplus
}
#endif

#endif
