/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Derived from SpecAbstract/modules/nfd_binary.cpp and XBinary's text
 * classifiers.
 */

#include "xx_nfd_engine_internal.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/strings/xx_string.h"

#include <limits.h>

static int plain_text_data(const unsigned char *input, int64_t size)
{
    int64_t i;
    int64_t control = 0;
    int64_t printable = 0;
    int64_t extended = 0;
    if (size >= 3 && input[0] == 0xef && input[1] == 0xbb && input[2] == 0xbf) return 0;
    if (size >= 2 && ((input[0] == 0xff && input[1] == 0xfe) || (input[0] == 0xfe && input[1] == 0xff))) return 0;
    for (i = 0; i < size; ++i) {
        unsigned char byte = input[i];
        if (!byte) return 0;
        if (byte < 0x09)
            ++control;
        else if (byte == 0x09 || byte == 0x0a || byte == 0x0d)
            ++printable;
        else if (byte >= 0x20 && byte <= 0x7e)
            ++printable;
        else if (byte >= 0x80)
            ++extended;
        else
            ++control;
    }
    if (size) {
        double total = (double)size;
        double printable_ratio = (double)(printable + extended) / total;
        double control_ratio = (double)control / total;
        double extended_ratio = (double)extended / total;
        return printable_ratio >= 0.85 && control_ratio <= 0.05 && extended_ratio <= 0.50;
    }
    return 0;
}

static int utf8_text_data(const unsigned char *input, int64_t size)
{
    int64_t i = 0;
    int64_t start = 0;
    int64_t valid = 0;
    int64_t multibyte = 0;
    int64_t printable = 0;
    bool bom = false;
    if (size >= 3 && input[0] == 0xef && input[1] == 0xbb && input[2] == 0xbf) {
        bom = true;
        start = 3;
    }
    for (i = start; i < size;) {
        unsigned char byte = input[i];
        if (!byte) return 0;
        if (byte < 0x80) {
            if (byte >= 0x20 || byte == 0x09 || byte == 0x0a || byte == 0x0d) ++printable;
            ++valid;
            ++i;
        } else if ((byte & 0xe0) == 0xc0) {
            if (i + 1 >= size || (input[i + 1] & 0xc0) != 0x80 || byte < 0xc2) return 0;
            ++multibyte;
            ++valid;
            i += 2;
        } else if ((byte & 0xf0) == 0xe0) {
            if (i + 2 >= size || (input[i + 1] & 0xc0) != 0x80 || (input[i + 2] & 0xc0) != 0x80 || (byte == 0xe0 && input[i + 1] < 0xa0) ||
                (byte == 0xed && input[i + 1] >= 0xa0))
                return 0;
            ++multibyte;
            ++valid;
            i += 3;
        } else if ((byte & 0xf8) == 0xf0) {
            if (i + 3 >= size || (input[i + 1] & 0xc0) != 0x80 || (input[i + 2] & 0xc0) != 0x80 || (input[i + 3] & 0xc0) != 0x80 ||
                (byte == 0xf0 && input[i + 1] < 0x90) || byte > 0xf4 || (byte == 0xf4 && input[i + 1] > 0x8f))
                return 0;
            ++multibyte;
            ++valid;
            i += 4;
        } else
            return 0;
    }
    if (bom) return valid > 0;
    if (valid) return ((double)multibyte / (double)valid) > 0.05 && ((double)printable / (double)valid) >= 0.70;
    return 0;
}

static int unicode_text_data(const unsigned char *bytes, int64_t size, int64_t total)
{
    int64_t i, even = 0, odd = 0, printable = 0, sample = size < 512 ? size : 512;
    if (size >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) return 1;
    if (size >= 2 && bytes[0] == 0xfe && bytes[1] == 0xff) return 2;
    if (sample <= 4 || (total & 1)) return 0;
    for (i = 0; i < sample; ++i) {
        if (!bytes[i]) {
            if (i & 1)
                ++odd;
            else
                ++even;
        } else if (bytes[i] >= 0x20 && bytes[i] <= 0x7e)
            ++printable;
    }
    if ((odd + even) * 10 < sample * 3 || printable * 10 < sample * 3) return 0;
    /* Check the whole header. Binary padding tends to contain zeros in both lanes. */
    for (; i + 1 < size; i += 2) {
        even += bytes[i] == 0;
        odd += bytes[i + 1] == 0;
    }
    if (even * 4 > odd && odd * 4 > even) return 0;
    return odd > even ? 1 : 2;
}

static bool read_header_text(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    int64_t size = state->region->size < 0x8000 ? state->region->size : 0x8000;
    int64_t header = size < 0x1000 ? size : 0x1000;
    unsigned char *bytes;
    bool shebang;
    if (!size) return true;
    bytes = (unsigned char *)xx_rt_malloc((size_t)size);
    if (!bytes) goto no_memory;
    if (!xx_io_read_at(state->device, 0, bytes, (size_t)size)) {
        xx_rt_free(bytes);
        xx_pd_set_error(pd, XXFC_ERR_IO, "Cannot read NFD text header");
        return false;
    }
    state->is_plain_text = plain_text_data(bytes, size) != 0;
    state->is_utf8 = utf8_text_data(bytes, size < 0x2000 ? size : 0x2000) != 0;
    state->unicode_type = unicode_text_data(bytes, header, state->region->size);
    shebang = size >= 2 && bytes[0] == '#' && bytes[1] == '!';
    if (state->unicode_type) {
        bool bom = (bytes[0] == 0xff && bytes[1] == 0xfe) || (bytes[0] == 0xfe && bytes[1] == 0xff);
        state->header_text = xx_str_read_unicode(state->device, bom ? 2 : 0, header, state->unicode_type == 2);
    } else if (state->is_utf8) {
        bool bom = size >= 3 && !xx_rt_memcmp(bytes, "\xef\xbb\xbf", 3);
        state->header_text = xx_str_read_utf8(state->device, bom ? 3 : 0, header);
    } else if (state->is_plain_text || shebang) {
        if (shebang && !state->is_plain_text) header = size < 0x4000 ? size : 0x4000;
        state->header_text = xx_str_read_ansi(state->device, 0, header);
    }
    xx_rt_free(bytes);
    if (!state->is_plain_text && !state->is_utf8 && !state->unicode_type && !shebang) return true;
    if (state->header_text) return xx_nfd_text_scan(state, pd);
no_memory:
    xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NFD text header");
    return false;
}

const xx_nfd_signature_row *xx_nfd_header_get(const xx_nfd_binary_state *state, const char *name)
{
    size_t i;
    for (i = 0; i < state->header_count; ++i) {
        if (xx_rt_strcmp(state->headers[i]->basic.record_name, name) == 0) return state->headers[i];
    }
    return NULL;
}

static bool header_add(xx_nfd_binary_state *state, const xx_nfd_signature_row *row, xx_pd_struct *pd)
{
    const xx_nfd_signature_row **items;
    size_t capacity;
    if (xx_nfd_header_get(state, row->basic.record_name)) return true;
    if (state->header_count == state->header_capacity) {
        capacity = state->header_capacity ? state->header_capacity * 2 : 16;
        if (capacity < state->header_capacity || capacity > SIZE_MAX / sizeof(*items)) goto no_memory;
        items = (const xx_nfd_signature_row **)xx_rt_realloc(state->headers, capacity * sizeof(*items));
        if (!items) goto no_memory;
        state->headers = items;
        state->header_capacity = capacity;
    }
    state->headers[state->header_count++] = row;
    return true;
no_memory:
    xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot grow NFD header matches");
    return false;
}

static bool scan_header_table(xx_nfd_binary_state *state, const char *table_name, xx_pd_struct *pd)
{
    const xx_nfd_table *table = xx_nfd_find_table(table_name, XX_NFD_TABLE_SIGNATURE);
    const xx_nfd_signature_row *rows;
    size_t i;
    if (!table) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Missing NFD header table");
        return false;
    }
    rows = (const xx_nfd_signature_row *)table->rows;
    for (i = 0; i < table->row_count; ++i) {
        if (xx_pd_is_stopped(pd)) return false;
        if (!xx_nfd_header_get(state, rows[i].basic.record_name) && xx_nfd_signature_match(&rows[i], state->device, 0, NULL, NULL) &&
            !header_add(state, &rows[i], pd))
            return false;
    }
    return true;
}

bool xx_nfd_put_header(xx_nfd_binary_state *state, xx_nfd_result_group group, const char *name, const char *version, const char *info, xx_pd_struct *pd)
{
    const xx_nfd_signature_row *row = xx_nfd_header_get(state, name);
    return !row || xx_nfd_put_basic(state, group, &row->basic, version, info, pd);
}

static bool handle_formats(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    static const char *const names[] = {"PDF",
                                        "MICROSOFTCOMPOUND",
                                        "MICROSOFTCOMPILEDHTMLHELP",
                                        "AUTOIT",
                                        "RTF",
                                        "LUACOMPILED",
                                        "JAVACOMPILEDCLASS",
                                        "COFF",
                                        "DEX",
                                        "SWF",
                                        "MICROSOFTWINHELP",
                                        "MP3",
                                        "MP4",
                                        "WINDOWSMEDIA",
                                        "FLASHVIDEO",
                                        "WAV",
                                        "AU",
                                        "AVI",
                                        "WEBP",
                                        "TTF",
                                        "ANDROIDARSC",
                                        "ANDROIDXML"};
    xx_io_device *device = state->device;
    int64_t size = state->region->size;
    size_t i;
    unsigned char iso[7];
    if (!size) return xx_nfd_pending_put(state, XX_NFD_GROUP_FORMAT, "EMPTYFILE", "Format", "Empty File", "", "", false, false, false, pd);
    for (i = 0; i < sizeof(names) / sizeof(*names) && size >= 8; ++i) {
        const char *name = names[i];
        const xx_nfd_signature_row *row = xx_nfd_header_get(state, name);
        const char *info = NULL;
        char version[48] = {0};
        if (!row) continue;
        if (!xx_rt_strcmp(name, "PDF") || !xx_rt_strcmp(name, "DEX")) {
            if (!xx_io_read_at(device, name[0] == 'P' ? 5 : 4, version, 3)) return false;
        } else if (!xx_rt_strcmp(name, "MICROSOFTCOMPOUND")) {
            if (!xx_nfd_cfbf_scan(state, pd)) return false;
            break;
        } else if (!xx_rt_strcmp(name, "JAVACOMPILEDCLASS")) {
            if (!xx_nfd_java_scan(state, pd)) return false;
            break;
        } else if (!xx_rt_strcmp(name, "COFF")) {
            int64_t offset;
            uint16_t machine;
            if (size < 76) continue;
            offset = (int64_t)xx_io_get_u32(device, 72, true) + 58;
            if (offset > size - 4 || xx_io_get_u16(device, offset, true) != 0x600a) break;
            machine = xx_io_get_u16(device, offset + 2, false);
            if (!machine && offset <= size - 10 && xx_io_get_u16(device, offset + 4, false) == 0xffff) machine = xx_io_get_u16(device, offset + 8, false);
            if (machine == 0x14c)
                info = "I386";
            else if (machine == 0x8664)
                info = "AMD64";
            else
                break;
        } else if (!xx_rt_strcmp(name, "SWF")) {
            xx_rt_snprintf(version, sizeof(version), "%u", (unsigned)xx_io_get_u8(device, 3));
        }
        if (!xx_nfd_put_basic(state, XX_NFD_GROUP_FORMAT, &row->basic, *version ? version : NULL, info, pd)) return false;
        break;
    }
    if (size >= 0x8010 && xx_io_read_at(device, 0x8000, iso, sizeof(iso)) && !xx_rt_memcmp(iso, "\001CD001\001", sizeof(iso)))
        return xx_nfd_pending_put(state, XX_NFD_GROUP_FORMAT, "ISO9660", "Format", xx_nfd_record_name("ISO9660"), "", "", false, false, false, pd);
    return true;
}

static bool handle_images(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    static const char *const names[] = {"JPEG", "GIF", "TIFF", "WINDOWSICON", "WINDOWSCURSOR", "WINDOWSBITMAP", "PNG", "DJVU"};
    const int64_t size = state->region->size;
    xx_io_device *device = state->device;
    size_t i;
    for (i = 0; i < sizeof(names) / sizeof(*names) && size >= 8; ++i) {
        const xx_nfd_signature_row *row = xx_nfd_header_get(state, names[i]);
        char info[48] = {0}, version[16] = {0};
        if (!row) continue;
        if (!xx_rt_strcmp(names[i], "JPEG") && size >= 13) {
            xx_rt_snprintf(version, sizeof(version), "%u.%02u", (unsigned)xx_io_get_u8(device, 11), (unsigned)xx_io_get_u8(device, 12));
        } else if (!xx_rt_strcmp(names[i], "WINDOWSICON") || !xx_rt_strcmp(names[i], "WINDOWSCURSOR")) {
            if (size < 20) continue;
        } else if (!xx_rt_strcmp(names[i], "WINDOWSBITMAP")) {
            if (size < 40 || xx_io_get_u32(device, 2, false) > (uint64_t)size) continue;
            switch (xx_io_get_u32(device, 14, false)) {
                case 40: version[0] = '3'; break;
                case 108: version[0] = '4'; break;
                case 124: version[0] = '5'; break;
                default: continue;
            }
        } else if (!xx_rt_strcmp(names[i], "PNG")) {
            if (size < 24) continue;
            xx_rt_snprintf(info, sizeof(info), "%ux%u", (unsigned)xx_io_get_u32(device, 16, true), (unsigned)xx_io_get_u32(device, 20, true));
        }
        return xx_nfd_put_basic(state, XX_NFD_GROUP_IMAGE, &row->basic, *version ? version : NULL, *info ? info : NULL, pd);
    }
    return true;
}

static bool debug_record(xx_nfd_binary_state *state, const char *name, const char *version, uint32_t size, bool watcom, xx_pd_struct *pd)
{
    char info[48];
    xx_rt_snprintf(info, sizeof(info), "0x%x bytes%s", (unsigned)size, watcom ? ", Watcom" : "");
    return xx_nfd_pending_put(state, XX_NFD_GROUP_DEBUG_DATA, name, "Debug data", xx_nfd_record_name(name), version, info, false, false, false, pd);
}

/* The Watcom and CodeView lengths include their trailers. TIS stores the
 * preceding payload length. All offsets are relative to the bounded region. */
static bool handle_debug_data(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    const int64_t end = state->region->size;
    xx_io_device *device = state->device;
    unsigned char tail[16];
    uint32_t bytes;
    char version[24];
    if (end >= 16 && xx_nfd_header_get(state, "BORLANDDEBUGINFO")) {
        if (xx_io_get_u16(device, 0, false) == 0x52fb) {
            unsigned count = xx_io_get_u16(device, 14, false);
            char description[48] = "TDS";
            unsigned number = (unsigned)xx_io_get_u8(device, 3) * 100 + xx_io_get_u8(device, 2);
            xx_rt_snprintf(version, sizeof(version), "%u.%02u", number / 100, number % 100);
            if (count) xx_rt_snprintf(description, sizeof(description), "TDS, %u symbols", count);
            if (!xx_nfd_put_header(state, XX_NFD_GROUP_DEBUG_DATA, "BORLANDDEBUGINFO", version, description, pd)) return false;
        } else if (!xx_nfd_put_header(state, XX_NFD_GROUP_DEBUG_DATA, "BORLANDDEBUGINFO", NULL, NULL, pd))
            return false;
    }
    if (end <= 16) return true;
    if (!xx_io_read_at(device, end - 16, tail, sizeof(tail))) return false;
    bytes = xx_data_get_u32(tail, sizeof(tail), 12, false);
    if (!bytes || bytes > (uint64_t)end) return true;
    if (bytes >= 14 && tail[2] == 0x86 && tail[3] == 0x83) {
        xx_rt_snprintf(version, sizeof(version), "%u.%u", (unsigned)tail[4], (unsigned)tail[5]);
        if (!debug_record(state, "WATCOMDEBUGINFO", version, bytes, false, pd)) return false;
    }
    if (bytes >= 8 && tail[8] == 'N' && tail[9] == 'B' &&
        ((tail[10] == '0' && (tail[11] == '5' || (tail[11] >= '7' && tail[11] <= '9'))) || (tail[10] == '1' && (tail[11] == '0' || tail[11] == '1'))))
        return debug_record(state, "CODEVIEWDEBUGINFO", "4.0", bytes, false, pd);
    if (bytes >= 6 && bytes <= (uint64_t)(end - 16) && !xx_rt_memcmp(tail, "TIS\0\0\0\0\0\0\0\0\0", 12)) {
        unsigned major = xx_io_get_u16(device, end - 16 - bytes + 4, false);
        if (major <= 7) {
            xx_rt_snprintf(version, sizeof(version), "%u.0", major);
            return debug_record(state, "DWARFDEBUGINFO", version, bytes, true, pd);
        }
    }
    return true;
}

static bool handle_simple_groups(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    static const struct {
        const char *name;
        xx_nfd_result_group group;
        int64_t minimum;
    } items[] = {{"WINAUTH", XX_NFD_GROUP_CERTIFICATE, 8},
                 {"PDB", XX_NFD_GROUP_DATABASE, 32},
                 {"MICROSOFTLINKERDATABASE", XX_NFD_GROUP_DATABASE, 32},
                 {"MICROSOFTACCESS", XX_NFD_GROUP_DATABASE, 128},
                 {"MINGW", XX_NFD_GROUP_DEBUG_DATA, 8},
                 {"PDBFILELINK", XX_NFD_GROUP_DEBUG_DATA, 8},
                 {"INNOSETUP", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"INSTALLANYWHERE", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"GHOSTINSTALLER", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"NSIS", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"SIXXPACK", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"THINSTALL", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"SMARTINSTALLMAKER", XX_NFD_GROUP_INSTALLER_DATA, 30},
                 {"TARMAINSTALLER", XX_NFD_GROUP_INSTALLER_DATA, 20},
                 {"CLICKTEAM", XX_NFD_GROUP_INSTALLER_DATA, 20},
                 {"QTINSTALLER", XX_NFD_GROUP_INSTALLER_DATA, 20},
                 {"ADVANCEDINSTALLER", XX_NFD_GROUP_INSTALLER_DATA, 20},
                 {"OPERA", XX_NFD_GROUP_INSTALLER_DATA, 20},
                 {"GPINSTALL", XX_NFD_GROUP_INSTALLER_DATA, 20},
                 {"AVASTANTIVIRUS", XX_NFD_GROUP_INSTALLER_DATA, 20},
                 {"INSTALLSHIELD", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"SETUPFACTORY", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"ACTUALINSTALLER", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"INSTALL4J", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"VMWARE", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"NOSINSTALLER", XX_NFD_GROUP_INSTALLER_DATA, 8},
                 {"WINRAR", XX_NFD_GROUP_SFX_DATA, 20},
                 {"SQUEEZSFX", XX_NFD_GROUP_SFX_DATA, 20},
                 {"FISHNET", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"XENOCODE", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"MOLEBOXULTRA", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"1337EXECRYPTER", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"ACTIVEMARK", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"AGAINNATIVITYCRYPTER", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"ARCRYPT", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"NOXCRYPT", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"FASTFILECRYPT", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"LIGHTNINGCRYPTERSCANTIME", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"ZELDACRYPT", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"WOUTHRSEXECRYPTER", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"WLCRYPT", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"DOTNETSHRINK", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"SPOONSTUDIO", XX_NFD_GROUP_PROTECTOR_DATA, 8},
                 {"SECUROM", XX_NFD_GROUP_PROTECTOR_DATA, 30},
                 {"SERGREENAPPACKER", XX_NFD_GROUP_PROTECTOR_DATA, 30}};
    size_t i;
    xx_nfd_result_group last = XX_NFD_GROUP_OPERATION_SYSTEM;
    for (i = 0; i < sizeof(items) / sizeof(*items); ++i) {
        const char *name = items[i].name;
        const char *version = NULL;
        char text[64] = {0};
        if (items[i].group == last || state->region->size < items[i].minimum || !xx_nfd_header_get(state, name)) continue;
        if (!xx_rt_strcmp(name, "WINAUTH") && xx_io_get_u32(state->device, 0, false) < (uint64_t)state->region->size) continue;
        if (!xx_rt_strcmp(name, "MICROSOFTACCESS")) {
            switch (xx_io_get_u32(state->device, 0x14, false)) {
                case 0: version = "JET3"; break;
                case 1: version = "JET4"; break;
                case 2: version = "2007"; break;
                case 0x103: version = "2010"; break;
            }
        } else if (!xx_rt_strcmp(name, "SMARTINSTALLMAKER")) {
            if (!xx_io_read_at(state->device, 23, text, 7)) return false;
            version = text;
        } else if (!xx_rt_strcmp(name, "SECUROM")) {
            size_t length = state->region->size < 71 ? (size_t)state->region->size - 8 : 63;
            if (!xx_io_read_at(state->device, 8, text, length)) return false;
            version = text;
        }
        if (!xx_nfd_put_header(state, items[i].group, name, version, NULL, pd)) return false;
        last = items[i].group;
    }
    return true;
}

static bool handle_resource(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    static const struct {
        const char *token;
        const char *id;
        int64_t minimum;
    } resources[] = {{"RESOURCE_VERSIONINFO", "16", 30}, {"BITMAPINFOHEADER", NULL, 30}, {"RESOURCE_STRINGTABLE", "6", 0}, {"RESOURCE_DIALOG", "5", 0},
                     {"RESOURCE_ICON", "3", 0},          {"RESOURCE_CURSOR", "1", 0},    {"RESOURCE_MENU", "4", 0}};
    const char *id = state->options->resource_type;
    size_t i;
    if (state->region->part != XX_SCAN_PART_RESOURCE) return true;
    for (i = 0; i < sizeof(resources) / sizeof(*resources); ++i) {
        const char *token = resources[i].token;
        const xx_nfd_signature_row *row = xx_nfd_header_get(state, token);
        if (state->region->size < resources[i].minimum) continue;
        if (row) {
            char info[48] = {0};
            if (!resources[i].id)
                xx_rt_snprintf(info, sizeof(info), "%ux%u", (unsigned)xx_io_get_u32(state->device, 4, false), (unsigned)xx_io_get_u32(state->device, 8, false));
            return xx_nfd_put_basic(state, XX_NFD_GROUP_RESOURCE, &row->basic, NULL, *info ? info : NULL, pd);
        }
        if (!state->header_count && id && resources[i].id && !xx_rt_strcmp(resources[i].id, id))
            return xx_nfd_pending_put(state, XX_NFD_GROUP_RESOURCE, token, "Format", xx_nfd_record_name(token), "", "", false, false, false, pd);
    }
    return true;
}

bool xx_nfd_binary_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    if (!scan_header_table(state, "g_binary_records", pd) || !scan_header_table(state, "g_archive_records", pd)) return false;
    if (state->region->part == XX_SCAN_PART_OVERLAY && !scan_header_table(state, "g_PE_overlay_records", pd)) return false;
    return read_header_text(state, pd) && handle_formats(state, pd) && handle_images(state, pd) && xx_nfd_archive_scan(state, pd) &&
           handle_simple_groups(state, pd) && handle_debug_data(state, pd) && handle_resource(state, pd);
}
