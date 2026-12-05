/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
#ifndef XX_ARCHIVE_INDEX_NAME_H
#define XX_ARCHIVE_INDEX_NAME_H
#include <stdbool.h>
#include <wchar.h>

/* The five callers format only a 32-bit unsigned decimal group number and
 * one slash. Keep their UTF-16 names independent of wide CRT formatting. */
static void xx_archive_index_name(wchar_t out[32], unsigned value, bool leading_slash)
{
    wchar_t digits[10];
    unsigned count = 0, at = 0;
    do {
        digits[count++] = (wchar_t)(L'0' + value % 10U);
        value /= 10U;
    } while (value);
    if (leading_slash) out[at++] = L'/';
    while (count) out[at++] = digits[--count];
    if (!leading_slash) out[at++] = L'/';
    out[at] = L'\0';
}
#endif
