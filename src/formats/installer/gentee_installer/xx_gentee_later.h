/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Aron Strandberg (gea-unpack format reference).
 * Copyright (c) 2006-2009 The Gentee Group. All rights reserved.
 * See LICENSE.gea-unpack and LICENSE.GENTEE. */
#ifndef XX_GENTEE_LATER_H
#define XX_GENTEE_LATER_H
#include <stdint.h>
#include <stddef.h>
/* A NULL volume means the original input. Other names come only from the
 * validated disk%i.pak pattern. Return zero on every read/size error.
 * The callback context and input must remain alive until close. */
typedef int (*xx_later_read_fn)(void *, const char *, uint64_t, void *, size_t);
typedef uint64_t (*xx_later_size_fn)(void *, const char *);
typedef struct xx_later_member_s {
    char *name;
    uint64_t size, packed, offset, filetime;
    uint32_t attributes, crc, group, password, version[2];
    unsigned flags;
    int missing;
} xx_later_member;
typedef struct xx_later_archive_s {
    xx_later_member *members;
    size_t count;
    uint64_t gea, end, data_start, packed;
    unsigned version, flags, volumes, memory_mb;
    uint32_t block_bytes, solid_bytes, moved;
    char pattern[4097];
    void *private_state;
} xx_later_archive;
/* PE headers plus a few bytes at section starts/overlay; no payload scan. */
int xx_later_probe(xx_later_read_fn, void *, uint64_t size);
xx_later_archive *xx_later_open(xx_later_read_fn, xx_later_size_fn, void *);
void xx_later_close(xx_later_archive *);
/* Decodes solid prerequisites when called out of order. Publishes only after
 * the requested member's size and CRC pass. Caller uses xx_mem_free. */
int xx_later_extract(xx_later_archive *, size_t, uint8_t **, size_t *);
#endif
