/* Copyright (c) 2019-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Private helpers for bounded SpecAbstract archive probes. Callers establish
 * the enclosing header's size before accessing individual fields.
 */
#ifndef XX_NFD_ENGINE_ARCHIVE_H
#define XX_NFD_ENGINE_ARCHIVE_H

#include "xx_nfd_engine_internal.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/rt/xx_rt.h"
#include <stdio.h>

static inline uint16_t le16(const uint8_t *p) { return xx_data_get_u16(p, 2, 0, false); }
static inline uint16_t be16(const uint8_t *p) { return xx_data_get_u16(p, 2, 0, true); }
static inline uint32_t le32(const uint8_t *p) { return xx_data_get_u32(p, 4, 0, false); }
static inline uint32_t be32(const uint8_t *p) { return xx_data_get_u32(p, 4, 0, true); }
static inline uint64_t le64(const uint8_t *p) { return xx_data_get_u64(p, 8, 0, false); }
static inline uint64_t be64(const uint8_t *p) { return xx_data_get_u64(p, 8, 0, true); }
static inline bool span(uint64_t offset, uint64_t length, uint64_t end) { return offset <= end && length <= end - offset; }
static inline bool restore_position(xx_io_device *device, int64_t saved, xx_pd_struct *pd)
{
    if (saved >= 0 && xx_io_tell(device) != saved && xx_io_seek64(device, saved, SEEK_SET) != 0) {
        xx_pd_set_error(pd, XXFC_ERR_IO, "Cannot restore NFD archive input position");
        return false;
    }
    return !xx_pd_is_stopped(pd);
}
#endif
