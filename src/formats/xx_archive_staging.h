/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
#ifndef XX_ARCHIVE_STAGING_H
#define XX_ARCHIVE_STAGING_H

#include "xxfclib/io/xx_io.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/rt/xx_rt.h"

/* Private staging mechanics. Callers supply their unchanged suffix and comparator.
 * On success the caller owns the open device and allocated stage path; it also
 * owns closing, publication and removal after failure. The suffix format must
 * be a reviewed .xx_<identifier>.tmp.%u literal fitting the 48-byte buffer.
 * Keep destination/output-pointer preconditions and the 128 exclusive tries. */
static inline xx_io_device *xx_archive_stage_file(
    const char *destination, char **stage_path, const char *suffix_format,
    bool (*equal)(const char *, const char *))
{
    unsigned attempt;
    size_t i, parent = 0U;
    char *directory = xx_str_dup(destination);
    *stage_path = NULL;
    if (!directory) return NULL;
    for (i = 0U; directory[i]; ++i)
        if (directory[i] == '/' || directory[i] == '\\') parent = i + 1U;
    directory[parent] = 0;
    for (attempt = 0U; attempt < 128U; ++attempt) {
        char suffix[48], *candidate;
        xx_io_device *output;
        xx_rt_snprintf(suffix, sizeof(suffix), suffix_format, attempt);
        candidate = xx_str_concat(directory, suffix);
        if (!candidate) break;
        if (equal(candidate, destination)) {
            xx_str_free(candidate);
            continue;
        }
        output = xx_io_file_open(candidate, "wbx");
        if (output) {
            *stage_path = candidate;
            xx_str_free(directory);
            return output;
        }
        xx_str_free(candidate);
    }
    xx_str_free(directory);
    return NULL;
}

#endif /* XX_ARCHIVE_STAGING_H */
