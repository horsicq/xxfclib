/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XFILEUNPACKER_SPLIT_BACKEND_H
#define XFILEUNPACKER_SPLIT_BACKEND_H

#include "core.h"
#include <xxfclib/io/xx_io.h>

bool xfu_split_is_first_volume(const char *path);
int xfu_split_run(const xfu_request *request, xx_pd_struct *pd);
/* The volumes of a complete split series as one read-only device, with the
 * payload's name (free it); NULL when the series does not hold up, which
 * xfu_split_run then explains. */
xx_io_device *xfu_split_open(const char *path, char **name, xx_pd_struct *pd);

#endif
