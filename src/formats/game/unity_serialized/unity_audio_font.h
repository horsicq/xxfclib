/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Unity Font and AudioClip object layouts documented in AssetStudio.
 */
#ifndef XX_UNITY_AUDIO_FONT_H
#define XX_UNITY_AUDIO_FONT_H

#include "unity_stream.h"

typedef struct unity_audio_range {
    uint64_t offset, size;
    uint32_t subsound;
} unity_audio_range;

static bool unity_media_skip(uint64_t *at, uint64_t end, uint64_t bytes)
{
    if (!span(*at, bytes, end)) return false;
    *at += bytes;
    return true;
}

static bool unity_media_word(Abstractformat *f, uint64_t *at, uint64_t end, uint32_t *value, bool be, xx_pd_struct *pd)
{
    uint8_t bytes[4];
    if (!take(f, at, end, bytes, sizeof(bytes), pd)) return false;
    *value = xx_data_get_u32(bytes, sizeof(bytes), 0, be);
    return true;
}

static bool unity_media_name(Abstractformat *f, uint64_t *at, uint64_t end, bool be, xx_pd_struct *pd)
{
    uint32_t length;
    return unity_media_word(f, at, end, &length, be, pd) && length <= 4096U &&
           unity_media_skip(at, end, ((uint64_t)length + 3U) & ~UINT64_C(3));
}

static bool unity_media_rename(pm_member *member, const char *suffix)
{
    size_t n = xx_rt_strlen(member->name);
    char *name;
    if (n < 4U || xx_rt_memcmp(member->name + n - 4U, ".bin", 4U)) return false;
    name = xx_str_dup(member->name);
    if (!name) return false;
    xx_rt_memcpy(name + n - 4U, suffix, 4U);
    member->display_name = name;
    return true;
}

static const char *unity_font_sfnt(Abstractformat *f, uint64_t at, uint32_t bytes, xx_pd_struct *pd)
{
    uint8_t header[12], rows[128U * 16U], magic[4];
    uint32_t count, i, j;
    bool ttf, head = false, cmap = false, maxp = false, outlines = false, loca = false;
    if (bytes < sizeof(header) || !pm_read(f, (int64_t)at, header, sizeof(header))) return NULL;
    ttf = xx_rt_memcmp(header, "\0\1\0\0", 4U) == 0;
    if (!ttf && xx_rt_memcmp(header, "OTTO", 4U)) return NULL;
    count = xx_data_get_u16(header, sizeof(header), 4U, true);
    if (!count || count > 128U || !span(sizeof(header), count * 16U, bytes) ||
        !pm_read(f, (int64_t)(at + sizeof(header)), rows, count * 16U)) return NULL;
    for (i = 0; i < count; ++i) {
        const uint8_t *row = rows + i * 16U;
        uint32_t offset = xx_data_get_u32(row, 16U, 8U, true), size = xx_data_get_u32(row, 16U, 12U, true);
        if (stop(pd) || (offset & 3U) || offset < sizeof(header) + count * 16U || !span(offset, size, bytes)) return NULL;
        for (j = 0; j < i; ++j) {
            const uint8_t *other = rows + j * 16U;
            uint32_t start = xx_data_get_u32(other, 16U, 8U, true), length = xx_data_get_u32(other, 16U, 12U, true);
            if (!xx_rt_memcmp(row, other, 4U) || (size && length && offset < (uint64_t)start + length && start < (uint64_t)offset + size))
                return NULL;
        }
        if (!xx_rt_memcmp(row, "head", 4U)) {
            if (size < 54U || !pm_read(f, (int64_t)(at + offset + 12U), magic, sizeof(magic)) ||
                xx_data_get_u32(magic, sizeof(magic), 0, true) != 0x5f0f3cf5U) return NULL;
            head = true;
        } else if (!xx_rt_memcmp(row, "cmap", 4U)) cmap = size >= 4U;
        else if (!xx_rt_memcmp(row, "maxp", 4U)) maxp = size >= 6U;
        else if (ttf && !xx_rt_memcmp(row, "loca", 4U)) loca = size >= 2U;
        else if (ttf && !xx_rt_memcmp(row, "glyf", 4U)) outlines = true;
        else if (!ttf && (!xx_rt_memcmp(row, "CFF ", 4U) || !xx_rt_memcmp(row, "CFF2", 4U))) outlines = size >= 4U;
    }
    return head && cmap && maxp && outlines && (!ttf || loca) ? (ttf ? ".ttf" : ".otf") : NULL;
}

static void unity_font_attach(Abstractformat *f, pm_member *member, bool be, xx_pd_struct *pd)
{
    uint64_t at = (uint64_t)(member->offset - f->base_address), end = at + (uint64_t)member->size;
    uint32_t count, bytes;
    const char *suffix;
    /* Modern runtime Font uses two 12-byte PPtrs followed by arrays of
     * CharacterInfo and kerning pairs before the length-prefixed SFNT. */
    if (!unity_media_name(f, &at, end, be, pd) || !unity_media_skip(&at, end, 52U) ||
        !unity_media_word(f, &at, end, &count, be, pd) || !unity_media_skip(&at, end, (uint64_t)count * 44U) ||
        !unity_media_word(f, &at, end, &count, be, pd) || !unity_media_skip(&at, end, (uint64_t)count * 8U + 4U) ||
        !unity_media_word(f, &at, end, &bytes, be, pd) || !span(at, bytes, end)) return;
    suffix = unity_font_sfnt(f, at, bytes, pd);
    if (!suffix || !unity_media_rename(member, suffix)) return;
    member->offset = f->base_address + (int64_t)at;
    member->size = member->packed_size = bytes;
}

static bool unity_audio_fsb5(const uint8_t *header, const unity_audio_range *range)
{
    uint32_t version = xx_data_get_le32(header + 4U), samples = xx_data_get_le32(header + 8U);
    uint32_t headers = xx_data_get_le32(header + 12U), names = xx_data_get_le32(header + 16U), bytes = xx_data_get_le32(header + 20U);
    uint32_t base = version == 0U ? 64U : 60U;
    return !xx_rt_memcmp(header, "FSB5", 4U) && version <= 1U && range->subsound < samples &&
           headers >= (uint64_t)samples * 8U && (!names || names >= (uint64_t)samples * 4U) && bytes &&
           (uint64_t)base + headers + names + bytes == range->size;
}

static xx_io_device *unity_audio_open(Abstractformat *f, const unity_audio_range *range)
{
    uint8_t header[24];
    xx_io_device *input = unity_sidecar_open(f, ".resource", range->offset, range->size);
    if (!input) return NULL;
    if (xx_io_read_at(input, (int64_t)range->offset, header, sizeof(header)) && unity_audio_fsb5(header, range)) return input;
    xx_io_close(input);
    return NULL;
}

static bool unity_audio_read_all(Abstractformat *f, pm_member *member, xx_io_device *output, xx_pd_struct *pd)
{
    const unity_audio_range *range = (const unity_audio_range *)member->context;
    uint64_t left = range->size;
    uint8_t bytes[8192];
    xx_io_device *input = unity_audio_open(f, range);
    if (!input) return false;
    while (left && !stop(pd)) {
        size_t n = left < sizeof(bytes) ? (size_t)left : sizeof(bytes);
        ssize_t got = xx_io_read(input, bytes, n);
        if (got <= 0 || (size_t)got > n || !unity_dds_write(output, bytes, (size_t)got, pd)) break;
        left -= (size_t)got;
    }
    xx_io_close(input);
    return !left;
}

static void unity_audio_attach(Abstractformat *f, pm_member *member, bool be, xx_pd_struct *pd)
{
    uint64_t at = (uint64_t)(member->offset - f->base_address), end = at + (uint64_t)member->size;
    unity_audio_range range, *owned;
    uint32_t length;
    uint8_t name[UNITY_STREAM_MAX_NAME], header[24];
    xx_io_device *input;
    /* Unity 5+ AudioClip stores a StreamedResource after the clip properties.
     * Preserve the FSB5 bank as-is, including its FMOD codec data. */
    if (!unity_media_name(f, &at, end, be, pd) || !unity_media_skip(&at, end, 24U) ||
        !unity_media_word(f, &at, end, &range.subsound, be, pd) || !unity_media_skip(&at, end, 4U) ||
        !unity_media_word(f, &at, end, &length, be, pd) || length > sizeof(name) ||
        !take(f, &at, end, name, length, pd) || !unity_media_skip(&at, end, (4U - (length & 3U)) & 3U) ||
        !take(f, &at, end, header, 20U, pd)) return;
    range.offset = xx_data_get_u64(header, 20U, 0, be);
    range.size = xx_data_get_u64(header, 20U, 8U, be);
    if (range.size < 68U || range.size > INT64_MAX) return;
    if (!length) {
        if (range.offset || !span(at, range.size, end) || end - at - range.size > 3U ||
            !pm_read(f, (int64_t)at, header, sizeof(header)) || !unity_audio_fsb5(header, &range) ||
            !unity_media_rename(member, ".fsb")) return;
        member->offset = f->base_address + (int64_t)at;
        member->size = member->packed_size = (int64_t)range.size;
        return;
    }
    if (at != end || !unity_sidecar_matches(f, ".resource", name, length)) return;
    input = unity_audio_open(f, &range);
    if (!input) return;
    xx_io_close(input);
    owned = (unity_audio_range *)xx_mem_alloc(sizeof(*owned));
    if (!owned) return;
    if (!unity_media_rename(member, ".fsb")) {
        xx_mem_free(owned);
        return;
    }
    *owned = range;
    member->context = owned;
    member->free_context = xx_mem_free;
    member->read_all = unity_audio_read_all;
    member->size = (int64_t)range.size;
}

#endif /* XX_UNITY_AUDIO_FONT_H */
