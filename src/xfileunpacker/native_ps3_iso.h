/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * The PS3 plain-disc system area and volume fields used by makeps3iso.
 * Included by native_extra_formats.c after the ISO write helpers.
 */
#ifndef XFU_NATIVE_PS3_ISO_H
#define XFU_NATIVE_PS3_ISO_H

#include "../io/platforms/xx_io_platform.h"
#include <xxfclib/data/xx_data.h>

/* ISO 9660 level 2 primary identifier. File version consumes two of the
 * 31 identifier bytes. A valid identifier is still checked among siblings. */
static bool xfu_ps3_iso_identifier(char out[32], const char *name, bool directory)
{
    size_t i, length = strlen(name), dots = 0;
    if (!length || length > (directory ? 31U : 29U)) return false;
    for (i = 0; i < length; ++i) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c == '.' && !directory) {
            if (++dots > 1U || !i || i == length - 1U) return false;
        } else if (!(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '_') {
            return false;
        }
        out[i] = c;
    }
    if (!directory) {
        out[i++] = ';';
        out[i++] = '1';
    }
    out[i] = '\0';
    return true;
}

static bool xfu_ps3_iso_parse_title_id(const unsigned char *data, size_t size, char title_id[11])
{
    static const char key_name[] = "TITLE_ID";
    uint32_t keys, values, count;
    uint32_t i;
    if (size < 20U || memcmp(data, "\0PSF", 4U) != 0 || xx_data_get_le32(data + 4U) != 0x101U) return false;
    keys = xx_data_get_le32(data + 8U);
    values = xx_data_get_le32(data + 12U);
    count = xx_data_get_le32(data + 16U);
    if (keys < 20U || count > (keys - 20U) / 16U || keys > values || values > size) return false;
    for (i = 0; i < count; ++i) {
        const unsigned char *entry = data + 20U + i * 16U;
        unsigned key = xx_data_get_le16(entry);
        uint32_t length, capacity, offset;
        size_t letters = 0, digits = 0, j;
        const unsigned char *value;
        if (key >= values - keys || sizeof(key_name) > values - keys - key || memcmp(data + keys + key, key_name, sizeof(key_name)) != 0) continue;
        length = xx_data_get_le32(entry + 4U);
        capacity = xx_data_get_le32(entry + 8U);
        offset = xx_data_get_le32(entry + 12U);
        if (xx_data_get_le16(entry + 2U) != 0x0204U || length < 10U || length > 11U || capacity < length ||
            offset > size - values || capacity > size - values - offset) return false;
        value = data + values + offset;
        if (value[length - 1U] != '\0') return false;
        for (j = 0; j < 4U; ++j) {
            if (value[j] < 'A' || value[j] > 'Z') return false;
            title_id[letters++] = (char)value[j];
        }
        if (length == 11U && value[4] != '-') return false;
        title_id[4] = '-';
        for (j = length - 6U; j < length - 1U; ++j) {
            if (value[j] < '0' || value[j] > '9') return false;
            title_id[5U + digits++] = (char)value[j];
        }
        title_id[10] = '\0';
        return true;
    }
    return false;
}

/* Keep explicitly rooted game trees. If every source instead shares a
 * single outer directory containing the game tree, move its children to
 * the ISO root. Only the archive names change, never the source paths. */
static bool xfu_ps3_iso_strip_wrapper(const xfu_request *request, extra_source *sources, xx_pd_struct *pd)
{
    const char *top, *separator;
    size_t i, length;
    bool has_game = false;
    if (!request->file_count) return true;
    top = sources[0].name;
    separator = strchr(top, '/');
    length = separator ? (size_t)(separator - top) : strlen(top);
    if (length == sizeof("PS3_GAME") - 1U && !xx_str_nicmp(top, "PS3_GAME", length)) return true;
    for (i = 0; i < request->file_count; ++i) {
        const char *name = sources[i].name;
        if (extra_cancelled(request, pd)) return false;
        if (strncmp(top, name, length)) return true;
        if (!name[length] && sources[i].directory) continue;
        if (name[length] != '/') return true;
        if (!sources[i].directory && !xx_str_icmp(name + length + 1U, "PS3_GAME/PARAM.SFO")) has_game = true;
    }
    if (has_game) {
        for (i = 0; i < request->file_count; ++i) {
            char *name = sources[i].name;
            if (name[length]) memmove(name, name + length + 1U, strlen(name + length + 1U) + 1U);
            else name[0] = '\0';
        }
    }
    return true;
}

static bool xfu_ps3_iso_read_title_id(const xfu_request *request, const extra_source *sources, char title_id[11], xx_pd_struct *pd)
{
    size_t i;
    for (i = 0; i < request->file_count; ++i) {
        const xfu_native_member *member = sources[i].member;
        unsigned char *data;
        xx_io_device *input;
        bool okay;
        if (extra_cancelled(request, pd)) return false;
        if (member->directory || xx_str_icmp(sources[i].name, "PS3_GAME/PARAM.SFO") != 0) continue;
        if (member->size < 20 || member->size > 4 * 1024 * 1024) break;
        input = xfu_native_open_member(member);
        if (!input) {
            char why[128];
            extra_log(request, "%s: %s", member->path, xfu_native_open_failure(errno, why, sizeof(why)));
            return false;
        }
        data = (unsigned char *)malloc((size_t)member->size);
        okay = data && xx_io_read_at(input, 0, data, (size_t)member->size) && xfu_ps3_iso_parse_title_id(data, (size_t)member->size, title_id);
        free(data);
        if (xx_io_close(input) != 0) return false;
        if (okay) return true;
        break;
    }
    extra_log(request, "PS3 ISO requires a valid PS3_GAME/PARAM.SFO with a TITLE_ID such as BLUS12345");
    return false;
}

static bool xfu_ps3_iso_write_system_area(xx_io_device *output, const char title_id[11], uint32_t sectors)
{
    unsigned char header[2U * EXTRA_ISO_BLOCK] = {0};
    if (!sectors || !xx_io_platform_secure_random(header + 0x840U, 0x1c0U)) return false;
    extra_put32be(header, 1U);
    extra_put32be(header + 12U, sectors - 1U);
    memcpy(header + 0x800U, "PlayStation3", sizeof("PlayStation3"));
    memset(header + 0x810U, ' ', 32U);
    memcpy(header + 0x810U, title_id, 10U);
    return extra_write(output, header, sizeof(header)) && extra_iso_zero(output, 14U * EXTRA_ISO_BLOCK);
}

static void xfu_ps3_iso_profile_pvd(unsigned char pvd[EXTRA_ISO_BLOCK])
{
    memset(pvd + 8U, ' ', 64U);
    memcpy(pvd + 40U, "PS3VOLUME", 9U);
    memset(pvd + 190U, ' ', 128U);
    memcpy(pvd + 190U, "PS3VOLUME", 9U);
}

#endif
