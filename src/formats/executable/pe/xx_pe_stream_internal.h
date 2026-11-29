/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_PE_STREAM_INTERNAL_H
#define XX_PE_STREAM_INTERNAL_H
#include "xxfclib/formats/executable/pe/xx_pe.h"

static inline bool pe_stream_fail(xx_pd_struct *pd, const char *message)
{
    xx_pd_set_error(pd, XXFC_ERR_IO, message);
    return false;
}

static inline bool pe_stream_allocation_failed(xx_pd_struct *pd, const char *message)
{
    xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, message);
    return false;
}

bool xx_pe_stream_prepare(Abstractformat *format, xx_pd_struct *pd);
bool xx_pe_stream_read(Abstractformat *format, int64_t absolute_offset, void *buffer, size_t size, xx_pd_struct *pd);
bool xx_pe_stream_rva(Abstractformat *format, uint64_t rva, uint64_t size, int64_t *absolute_offset, xx_pd_struct *pd);
#endif
