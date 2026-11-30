/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Aron Strandberg (gea-unpack format reference).
 * Copyright (c) 2006-2009 The Gentee Group. All rights reserved.
 * See LICENSE.gea-unpack and LICENSE.GENTEE. */
#ifndef XX_GENTEE_LZGE_H
#define XX_GENTEE_LZGE_H
#include <stddef.h>
#include <stdint.h>
/* Output is private to the caller until this returns success. */
int xx_gentee_lzge(const uint8_t *src, size_t packed,
                   const uint8_t *history, size_t history_size,
                   uint8_t *out, size_t size, size_t *used);
#endif
