/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_UNITY_STREAM_H
#define XX_UNITY_STREAM_H

#include "../../../io/xx_io_policy.h"

#define UNITY_STREAM_MAX_NAME 1024U

static xx_io_device *unity_sidecar_open(Abstractformat *f, const char *suffix, uint64_t offset, uint64_t bytes)
{
    const char *path = f->base_address == 0 ? xx_io_source_path(f->device) : NULL;
    char *sibling;
    xx_io_device *input;
    int64_t size;
    if (!path || offset > INT64_MAX) return NULL;
    sibling = xx_str_concat3(path, suffix, "");
    if (!sibling) return NULL;
    input = xx_io_file_open_regular_ro(sibling);
    xx_str_free(sibling);
    if (!input) return NULL;
    size = xx_io_size(input);
    if (size >= 0 && offset <= (uint64_t)size && bytes <= (uint64_t)size - offset &&
        xx_io_seek64(input, (int64_t)offset, SEEK_SET) == 0) return input;
    xx_io_close(input);
    return NULL;
}

/* A StreamingInfo reference can name the selected file's predictable sidecar.
 * Its characters are only compared, so an archive-supplied path never reaches
 * the filesystem. Permit the plain leaf or the Unity archive URI spelling. */
static bool unity_sidecar_matches(Abstractformat *f, const char *suffix, const uint8_t *reference, size_t length)
{
    static const char prefix[] = "archive:/";
    const char *file = f->base_address == 0 ? xx_io_source_path(f->device) : NULL;
    const char *leaf = file, *p;
    size_t leaf_size, suffix_size = xx_rt_strlen(suffix);
    if (!file || !length || length > UNITY_STREAM_MAX_NAME) return false;
    for (p = file; *p; ++p) {
        if (*p == '/' || *p == '\\') leaf = p + 1U;
    }
    leaf_size = (size_t)(p - leaf);
    if (!leaf_size || leaf_size > UNITY_STREAM_MAX_NAME - suffix_size) return false;
    for (p = leaf; *p; ++p) {
        if ((unsigned char)*p < 32U || *p == ':') return false;
    }
    if (length >= sizeof(prefix) - 1U && !xx_rt_memcmp(reference, prefix, sizeof(prefix) - 1U)) {
        reference += sizeof(prefix) - 1U;
        length -= sizeof(prefix) - 1U;
        if (length == leaf_size * 2U + suffix_size + 1U && reference[leaf_size] == '/' && !xx_rt_memcmp(reference, leaf, leaf_size)) {
            reference += leaf_size + 1U;
            length -= leaf_size + 1U;
        }
    }
    return length == leaf_size + suffix_size && !xx_rt_memcmp(reference, leaf, leaf_size) &&
           !xx_rt_memcmp(reference + leaf_size, suffix, suffix_size);
}

static xx_io_device *unity_stream_open(Abstractformat *f, uint64_t offset, uint32_t bytes)
{
    return unity_sidecar_open(f, ".resS", offset, bytes);
}

static bool unity_stream_matches(Abstractformat *f, const uint8_t *reference, size_t length)
{
    return unity_sidecar_matches(f, ".resS", reference, length);
}

#endif /* XX_UNITY_STREAM_H */
