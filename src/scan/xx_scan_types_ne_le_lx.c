/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xx_scan_types_internal.h"

/* XNE::isValid and XLE::isValid: the signature at e_lfanew decides. The full
 * readers also refuse damaged tables, but such a file is still an NE, LE or
 * LX for the rules. */
xx_file_type_t xx_scan_type_detect_ne_le_lx(xx_io_device *device)
{
    uint8_t dos[64];
    uint8_t signature[4];
    int64_t offset;
    if (!xx_scan_type_read_at(device, 0, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') return XX_FILE_TYPE_UNKNOWN;
    offset = (int64_t)xx_scan_type_u32(dos + 0x3c, false);
    if (!xx_scan_type_read_at(device, offset, signature, 2U)) return XX_FILE_TYPE_UNKNOWN;
    if (signature[0] == 'N' && signature[1] == 'E') return XX_FILE_TYPE_NE;
    if (signature[0] != 'L' || !xx_scan_type_read_at(device, offset, signature, 4U) || signature[2] || signature[3]) return XX_FILE_TYPE_UNKNOWN;
    if (signature[1] == 'E') return XX_FILE_TYPE_LE;
    return signature[1] == 'X' ? XX_FILE_TYPE_LX : XX_FILE_TYPE_UNKNOWN;
}
