/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/macho/xx_query_uuid.h"
#include <string.h>

int xx_query_macho_uuid(const xx_query_image *v, uint8_t uuid[16])
{
    uint64_t i;
    uint64_t at;
    if (!v || !uuid)
    {
        return -1;
    }
    at = v->section_offset;
    for (i = 0; i < v->section_count; i++)
    {
        const uint8_t *p = v->data + (size_t)at;
        uint64_t len = xx_query_read_uint(p + 4, 4, v->big_endian);
        if (xx_query_read_uint(p, 4, v->big_endian) == 0x1b)
        {
            if (len != 24)
            {
                return -1;
            }
            memcpy(uuid, p + 8, 16);
            return 0;
        }
        at += len;
    }
    return 1;
}
