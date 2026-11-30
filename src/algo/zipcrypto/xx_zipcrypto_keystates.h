/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Declarations for the generated ZipCrypto key-state dictionary
 * (xx_zipcrypto_keystates.c). The table holds post-password PKWARE key triples
 * used to recover legacy self-extractors that store no in-file password.
 */

#ifndef XX_ZIPCRYPTO_KEYSTATES_H
#define XX_ZIPCRYPTO_KEYSTATES_H

#include <stddef.h>
#include <stdint.h>

#define XX_ZIPCRYPTO_KEYSTATE_COUNT 399U

extern const uint32_t xx_zipcrypto_keystate_table[XX_ZIPCRYPTO_KEYSTATE_COUNT][3];

#endif /* XX_ZIPCRYPTO_KEYSTATES_H */
