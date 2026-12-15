/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded J2B/MUSE zlib metadata reader. */
#include "xx_die_engine_api_internal.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"
#include <stdint.h>

#define J2B_LIMIT (4U * 1024U * 1024U)
static uint32_t j2b_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
JSVal die_engine_jazz2_fields(DieEngine *e, JSCtx *ctx) {
    int64_t total = xx_io_total_size(e->device);
    uint8_t header[24], *packed=NULL, *plain=NULL; size_t written=0, pos=12, n=0, at=0; uint32_t packed_size, expected; int chunks=0; bool am; JSVal result = js_str(ctx, "");
    char title[385], json[600];
    if (total < 30 || total > J2B_LIMIT || e->bStop || xx_pd_is_stopped(e->pd) || !xx_io_read_at(e->device, 0, header, sizeof(header)) || xx_rt_memcmp(header,"MUSE",4)) return result;
    if (xx_rt_memcmp(header+4, "\xde\xad\xbe\xaf", 4) && xx_rt_memcmp(header+4, "\xde\xad\xba\xbe", 4)) return result;
    packed_size=j2b_u32(header+16); expected=j2b_u32(header+20);
    if (j2b_u32(header+8)!=(uint32_t)total || packed_size!=(uint32_t)total-24U || packed_size<6 || expected<12 || expected>J2B_LIMIT) return result;
    packed=(uint8_t*)xx_mem_alloc(packed_size); plain=(uint8_t*)xx_mem_alloc(expected);
    if (!packed || !plain || !xx_io_read_at(e->device,24,packed,packed_size) || xx_crc32(XX_CRC_TYPE_CRC32,packed,packed_size)!=j2b_u32(header+12) ||
        !xx_zlib_stream_header_is_valid(packed,packed_size) ||
        !xx_deflate_decompress_memory_flags(packed+2,packed_size-6,plain,expected,&written,false,XX_DEFLATE_UNPACK_ZLIB_STRICT) ||
        written!=expected || !xx_zlib_stream_trailer_matches(packed,packed_size,plain,expected) || xx_pd_is_stopped(e->pd)) goto done;
    if (xx_rt_memcmp(plain,"RIFF",4) || j2b_u32(plain+4)!=expected-8) goto done;
    am = !xx_rt_memcmp(plain+8,"AM  ",4);
    if (!am && xx_rt_memcmp(plain+8,"AMFF",4)) goto done;
    while (pos<expected && chunks++<4096) {
        uint32_t len, pad; const uint8_t *id;
        if (expected-pos<8) goto done;
        id=plain+pos; len=j2b_u32(plain+pos+4); pos+=8;
        if (len>expected-pos) goto done;
        if (!xx_rt_memcmp(id,am?"INIT":"MAIN",4)) {
            uint8_t channels, speed, tempo;
            if (len<73) goto done;
            channels=plain[pos+65]; speed=plain[pos+66]; tempo=plain[pos+67];
            if (!channels || len<73U+channels) goto done;
            while (n<64 && plain[pos+n]) {
                uint8_t c=plain[pos+n++];
                if (c<32) { /* JSON escaped C0 controls */
                    static const char hex[]="0123456789abcdef";
                    title[at++]='\\'; title[at++]='u'; title[at++]='0'; title[at++]='0'; title[at++]=hex[c>>4]; title[at++]=hex[c&15];
                } else if (c=='"' || c=='\\') {title[at++]='\\';title[at++]=(char)c;}
                else if (c<128) title[at++]=(char)c;
                else {title[at++]=(char)(0xc0|(c>>6));title[at++]=(char)(0x80|(c&63));}
            }
            title[at]=0;
            if (e->bStop || xx_pd_is_stopped(e->pd)) goto done;
            xx_rt_snprintf(json,sizeof(json),"{\"title\":\"%s\",\"channels\":%u,\"speed\":%u,\"tempo\":%u}",title,(unsigned)channels,(unsigned)speed,(unsigned)tempo);
            js_release(ctx,result); result=js_str(ctx,json); goto done;
        }
        pad=am?(len&1U):0U;
        if (pad>expected-pos-len) goto done;
        pos+=len+pad;
    }
done:
    xx_mem_free(plain); xx_mem_free(packed); return result;
}
