/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/archive/legacy_archive_engine/xx_legacy_archive_engine.h"
#include "xxfclib/formats/archive/uharc/xx_uharc.h"
extern Abstractformat *xx_dgca_native_create(xx_io_device *, int64_t);
extern void xx_dgca_native_free(Abstractformat *);
/* UHARC payloads are read by the native reader (xx_uharc.c); no helper program is involved. */
Abstractformat *xx_uharc_payload_create(xx_io_device *d, int64_t base)
{
    return (Abstractformat *)xx_uharc_create(d, base);
}
Abstractformat *xx_dgca_create(xx_io_device *d, int64_t base)
{
    return xx_dgca_native_create(d, base);
}
void xx_legacy_archive_free(Abstractformat *f)
{
    if (!f) return;
    if (f->file_type == XX_FILE_TYPE_DGCA) xx_dgca_native_free(f);
    else xx_uharc_free((xx_uharc *)f);
}
