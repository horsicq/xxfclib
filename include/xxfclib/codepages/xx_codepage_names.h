/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Member names of an archive whose format does not say how they are encoded.
 */
#ifndef XX_CODEPAGE_NAMES_H
#define XX_CODEPAGE_NAMES_H
#include "xxfclib/global/xx_global.h"
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Makes the names of one archive UTF-8. names[i] is the address of a
 * NUL-terminated name from xx_mem_alloc, or of NULL; a name that is not UTF-8
 * is replaced by one from xx_mem_alloc, and the old one is freed.
 *
 * All names that are not UTF-8 are taken to be in one codepage, which the
 * names themselves decide: Windows-1251, KOI8, CP866 or ISO 8859-5 where
 * bytes from 0x80 stand together in words, by the letter pairs of Russian;
 * else Windows-1252 or CP850. No locale is used, so an archive has the same
 * names on every system. Other scripts come out unreadable, but whole:
 *  - names that differ stay different; a name that would become equal to one
 *    that was UTF-8 already is read in another codepage,
 *  - equal names stay equal, so that links find their targets,
 *  - ASCII, '/' and '\' too, is not touched.
 * A UTF-8 name that an archiver cut inside its last character keeps the
 * characters before it. Beside CP866 names, a UTF-8 name that reads as a
 * Russian word there is taken for CP866, unless another name can only be UTF-8.
 *
 * Returns false when memory runs out; then no name is changed. */
XXFC_API bool xx_codepage_names_to_utf8(char **const *names, size_t count);
#ifdef __cplusplus
}
#endif
#endif
