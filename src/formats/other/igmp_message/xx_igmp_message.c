#include "../../xx_archive_reader_templates.h"
/* Copyright (c)2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT. Bounded typed components; payloads never executed.
 */
/* Primary: https://www.rfc-editor.org/rfc/rfc3376.html */
#include "xxfclib/formats/other/igmp_message/xx_igmp_message.h"
#include "xxfclib/data/xx_data.h"
#include "../../common/xx_network_fields.h"

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    memory_blob b;
    uint64_t at = 8;
    bool ok = false;
    if (!blob_load(f, &b, pd)) return false;
    BLOB_NEED(b.n >= 16 && b.p[0] == 34 && !b.p[1] && !xx_data_get_u16(b.p + 4, 2, 0, true) && packet_checksum(&b, 0, b.n, 0) &&
              blob_add(f, s, &b, "igmp-report-header", 0, 8));
    unsigned records = xx_data_get_u16(b.p + 6, 2, 0, true);
    BLOB_NEED(records && records <= 512);
    for (unsigned i = 0; i < records; ++i) {
        uint64_t start = at;
        BLOB_NEED(protocol_take(&b, &at, b.n, 8));
        unsigned type = b.p[(size_t)start], aux = b.p[(size_t)start + 1], sources = xx_data_get_u16(b.p + (size_t)start + 2, 2, 0, true);
        BLOB_NEED(type >= 1 && type <= 6 && sources <= 512 && network_ip4(b.p + (size_t)start + 4, true) && blob_add(f, s, &b, "group-record-fields", start, 8));
        for (unsigned j = 0; j < sources; ++j) {
            uint64_t p = at;
            BLOB_NEED(protocol_take(&b, &at, b.n, 4) && network_ip4(b.p + (size_t)p, false) && blob_add(f, s, &b, "source-ipv4-address", p, 4));
        }
        if (aux) {
            uint64_t p = at, n = (uint64_t)aux * 4;
            BLOB_NEED(protocol_take(&b, &at, b.n, n) && blob_add(f, s, &b, "encoded-auxiliary-data", p, n));
        }
    }
    BLOB_NEED(at == b.n);
    s->size = (int64_t)b.n;
    ok = true;
done:
    xx_mem_free(b.p);
    return ok;
}

void xx_igmp_message_init(xx_igmp_message *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_IGMP_MESSAGE, "bin")
xx_igmp_message *xx_igmp_message_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_igmp_message, r, xx_igmp_message_init, d, b)
void xx_igmp_message_destroy(xx_igmp_message *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_igmp_message_free(xx_igmp_message *r)
{
    if (r) {
        xx_igmp_message_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_igmp_message_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_igmp_message_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
