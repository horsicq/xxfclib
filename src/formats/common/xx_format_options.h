/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_FORMAT_OPTIONS_H
#define XX_FORMAT_OPTIONS_H

#include "xxfclib/formats/xx_format.h"

/* Append to an initialized metadata list in source order. On failure the
 * destination still owns the entries appended successfully. */
bool xx_format_append_options(xx_list_s *destination, const xx_list_s *source);

/* Return the first matching entry from this list. A NULL list is empty. */
const xx_var *xx_format_find_option(const xx_list_s *options, uint32_t meta_id);

#endif
