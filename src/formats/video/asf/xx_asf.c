/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Microsoft Advanced Systems Format, top-level object extraction.
 */
#include "../../xx_payload_members.h"
#include "../../adapters/xx_reader_adapter.h"
#include "xxfclib/data/xx_data.h"

#define ASF_OBJECT_HEADER 24U
#define ASF_HEADER_SIZE 30U
#define ASF_DATA_SIZE 50U
#define ASF_OBJECT_LIMIT 4096U

static const uint8_t asf_header_id[16] = {0x30, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11, 0xa6, 0xd9, 0, 0xaa, 0, 0x62, 0xce, 0x6c};
static const uint8_t asf_data_id[16] = {0x36, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11, 0xa6, 0xd9, 0, 0xaa, 0, 0x62, 0xce, 0x6c};
static const uint8_t asf_file_id[16] = {0xa1, 0xdc, 0xab, 0x8c, 0x47, 0xa9, 0xcf, 0x11, 0x8e, 0xe4, 0, 0xc0, 0x0c, 0x20, 0x53, 0x65};
static const uint8_t asf_stream_id[16] = {0x91, 0x07, 0xdc, 0xb7, 0xb7, 0xa9, 0xcf, 0x11, 0x8e, 0xe6, 0, 0xc0, 0x0c, 0x20, 0x53, 0x65};

static bool asf_object(Abstractformat *f, uint64_t at, uint64_t end, uint8_t *header, uint64_t *size)
{
    if (at > end || end - at < ASF_OBJECT_HEADER || !pm_read(f, (int64_t)at, header, ASF_OBJECT_HEADER)) return false;
    *size = xx_data_get_u64(header + 16, 8, 0, false);
    return *size >= ASF_OBJECT_HEADER && *size <= end - at;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t available = pm_available(f);
    uint8_t header[ASF_HEADER_SIZE], object[104], file_id[16];
    uint64_t at, header_size, size, packet_bytes, packet_count = 0;
    uint32_t child_count, smallest = 0, largest = 0;
    bool found_file = false, found_stream = false;
    unsigned index = 0;
    char name[32];

    if (available < ASF_HEADER_SIZE + ASF_DATA_SIZE || !pm_read(f, 0, header, sizeof(header)) ||
        xx_rt_memcmp(header, asf_header_id, sizeof(asf_header_id)) || header[28] != 1 || header[29] != 2) return false;
    header_size = xx_data_get_u64(header + 16, 8, 0, false);
    child_count = xx_data_get_u32(header + 24, 4, 0, false);
    if (header_size < ASF_HEADER_SIZE || header_size > (uint64_t)available || !child_count || child_count > ASF_OBJECT_LIMIT) return false;

    at = ASF_HEADER_SIZE;
    for (uint32_t i = 0; i < child_count; ++i) {
        if ((pd && xx_pd_is_stopped(pd)) || !asf_object(f, at, header_size, object, &size)) return false;
        if (!xx_rt_memcmp(object, asf_file_id, sizeof(asf_file_id))) {
            if (found_file || size < sizeof(object) || !pm_read(f, (int64_t)at, object, sizeof(object))) return false;
            xx_rt_memcpy(file_id, object + 24, sizeof(file_id));
            packet_count = xx_data_get_u64(object + 56, 8, 0, false);
            smallest = xx_data_get_u32(object + 92, 4, 0, false);
            largest = xx_data_get_u32(object + 96, 4, 0, false);
            /* Broadcast streams may not declare a final packet count. */
            if ((xx_data_get_u32(object + 88, 4, 0, false) & 1) || !smallest || smallest > largest) return false;
            found_file = true;
        } else if (!xx_rt_memcmp(object, asf_stream_id, sizeof(asf_stream_id))) {
            if (size < 78) return false;
            found_stream = true;
        }
        at += size;
    }
    if (at != header_size || !found_file || !found_stream ||
        !asf_object(f, at, (uint64_t)available, object, &size) || size < ASF_DATA_SIZE ||
        !pm_read(f, (int64_t)at, object, ASF_DATA_SIZE) || xx_rt_memcmp(object, asf_data_id, sizeof(asf_data_id)) ||
        xx_rt_memcmp(object + 24, file_id, sizeof(file_id)) || xx_data_get_u64(object + 40, 8, 0, false) != packet_count ||
        object[48] != 1 || object[49] != 1) return false;
    packet_bytes = size - ASF_DATA_SIZE;
    if (packet_count > packet_bytes / smallest || packet_count < packet_bytes / largest + (packet_bytes % largest != 0)) return false;
    if (!pm_add_disjoint(f, s, "header.asf-object", 0, header_size, (uint64_t)available, ASF_OBJECT_LIMIT) ||
        !pm_add_disjoint(f, s, "data.asf-object", at, size, (uint64_t)available, ASF_OBJECT_LIMIT)) return false;

    at += size;
    while (at < (uint64_t)available) {
        if ((pd && xx_pd_is_stopped(pd)) || !asf_object(f, at, (uint64_t)available, object, &size) ||
            !xx_rt_memcmp(object, asf_header_id, sizeof(asf_header_id)) || !xx_rt_memcmp(object, asf_data_id, sizeof(asf_data_id))) return false;
        xx_rt_snprintf(name, sizeof(name), "object-%u.asf-object", ++index);
        if (!pm_add_disjoint(f, s, name, at, size, (uint64_t)available, ASF_OBJECT_LIMIT)) return false;
        at += size;
    }
    s->size = (int64_t)at;
    return true;
}

static Abstractformat *xx_reader_only_asf_open(xx_io_device *device)
{
    Abstractformat *f = xx_format_create(device, 0);
    if (f) pm_init(f, device, 0, XX_FILE_TYPE_ASF, "asf");
    return f;
}

static void xx_reader_only_asf_close(Abstractformat *f)
{
    xx_format_free(f);
}

XX_FORMAT_DEFINE_READER_DESCRIPTOR(asf, XX_FILE_TYPE_ASF)
