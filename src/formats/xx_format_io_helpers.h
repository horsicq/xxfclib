/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Internal absolute-read primitive. Legacy wrappers retain their contracts.
 */
#ifndef XX_FORMAT_IO_HELPERS_H
#define XX_FORMAT_IO_HELPERS_H

#include "xxfclib/io/xx_io.h"

/* Always seek, including size == 0. No cursor restoration on success/error.
 * Buffer validation belongs to the wrapper: E2/E15 historically have none.
 * SIZE_MAX leaves requests uncapped. No runtime/CRT calls are introduced.
 */
static inline bool xx_format_read_exact_abs(xx_io_device *device, int64_t offset, void *buffer, size_t size, size_t max_request)
{
    size_t done = 0U;
    if (!device || offset < 0 || xx_io_seek64(device, offset, SEEK_SET) != 0) return false;
    while (done < size) {
        size_t request = size - done;
        ssize_t amount;
        if (request > max_request) request = max_request;
        amount = xx_io_read(device, (uint8_t *)buffer + done, request);
        if (amount <= 0 || (size_t)amount > request) return false;
        done += (size_t)amount;
    }
    return true;
}

/* Batch 04 E20: shared exact-body primitive. */
static inline ssize_t xx_format_read_chunks(xx_io_device *device, void *buffer, size_t size, size_t capacity)
{
    size_t done = 0;
    if (size > (SIZE_MAX >> 1)) return -1;
    while (done < size) {
        size_t take = size - done;
        ssize_t n;
        if (take > capacity) take = capacity;
        n = xx_io_read(device, (uint8_t *)buffer + done, take);
        if (n < 0 || (size_t)n > take) return -1;
        if (!n) break;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

/* Batch 04 E21: shared exact-body primitive. */
static inline ssize_t xx_format_write_chunks(xx_io_device *device, const void *buffer, size_t size, size_t capacity)
{
    size_t done = 0;
    if (size > (SIZE_MAX >> 1)) return -1;
    while (done < size) {
        size_t take = size - done;
        ssize_t n;
        if (take > capacity) take = capacity;
        n = xx_io_write(device, (const uint8_t *)buffer + done, take);
        if (n < 0 || (size_t)n > take) return -1;
        if (!n) break;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

/* Batch 04 E29: shared exact-body primitive. */
#include "xxfclib/data/xx_pd.h"

static inline bool xx_format_write_all(xx_io_device *device, const void *data, size_t size, xx_pd_struct *pd)
{
    size_t done = 0U;
    if (!device || (!data && size != 0U)) return false;
    while (done < size) {
        ssize_t amount;
        if (pd && xx_pd_is_stopped(pd)) return false;
        amount = xx_io_write(device, (const uint8_t *)data + done, size - done);
        if (amount <= 0 || (size_t)amount > size - done) return false;
        done += (size_t)amount;
    }
    return true;
}

#endif /* XX_FORMAT_IO_HELPERS_H */
