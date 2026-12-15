/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded FamiStudio project metadata reader. */
#include "xx_die_engine_api_internal.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"
#include <stdint.h>

#define FMS_LIMIT (4U * 1024U * 1024U)
#define FMS_STR_LIMIT 4096U
static uint32_t fms_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static bool fms_append(char *out, size_t cap, size_t *at, uint8_t ch) {
    static const char hex[] = "0123456789abcdef";
    if (ch < 32) {
        if (*at > cap - 6) return false;
        out[(*at)++]='\\'; out[(*at)++]='u'; out[(*at)++]='0'; out[(*at)++]='0'; out[(*at)++]=hex[ch>>4]; out[(*at)++]=hex[ch&15];
    } else {
        if (*at > cap - 2) return false;
        if (ch == '"' || ch == '\\') out[(*at)++]='\\';
        out[(*at)++]=(char)ch;
    }
    return true;
}
static bool fms_codepoint(char *out, size_t cap, size_t *at, uint32_t c) {
    if (c < 0x80) return fms_append(out,cap,at,(uint8_t)c);
    if (c < 0x800) return fms_append(out,cap,at,(uint8_t)(0xc0|(c>>6))) && fms_append(out,cap,at,(uint8_t)(0x80|(c&63)));
    if (c < 0x10000) return fms_append(out,cap,at,(uint8_t)(0xe0|(c>>12))) && fms_append(out,cap,at,(uint8_t)(0x80|((c>>6)&63))) && fms_append(out,cap,at,(uint8_t)(0x80|(c&63)));
    return fms_append(out,cap,at,(uint8_t)(0xf0|(c>>18))) && fms_append(out,cap,at,(uint8_t)(0x80|((c>>12)&63))) && fms_append(out,cap,at,(uint8_t)(0x80|((c>>6)&63))) && fms_append(out,cap,at,(uint8_t)(0x80|(c&63)));
}
JSVal die_engine_famistudio_fields(DieEngine *e, JSCtx *ctx) {
    int64_t file_size = xx_io_total_size(e->device);
    uint8_t header[12], *input=NULL, *data=NULL; char *out=NULL;
    uint32_t version, expected; size_t input_size, written=0, pos=4, at=0, i, j;
    const size_t cap=(size_t)FMS_STR_LIMIT*18U+128U;
    const char *names[] = {"title", "author", "copyright"};
    JSVal result = js_str(ctx, ""); bool any=false, ok=false;
    if (file_size <= 12 || file_size > FMS_LIMIT || e->bStop || xx_pd_is_stopped(e->pd) || !xx_io_read_at(e->device, 0, header, 12) || xx_rt_memcmp(header,"FMS!",4)) return result;
    version=fms_u32(header+4); expected=fms_u32(header+8);
    if (version < 2 || version > 19 || expected < 4 || expected > FMS_LIMIT) return result;
    input_size=(size_t)file_size-12U; input=(uint8_t*)xx_mem_alloc(input_size); data=(uint8_t*)xx_mem_alloc(expected); out=(char*)xx_mem_alloc(cap);
    if (!input || !data || !out || !xx_io_read_at(e->device,12,input,input_size) || !xx_deflate_decompress_memory_flags(input,input_size,data,expected,&written,false,XX_DEFLATE_UNPACK_ZLIB_STRICT) || written != expected || xx_pd_is_stopped(e->pd)) goto done;
    if (version >= 15) {
        if (expected - pos < 4) goto done;
        for (i=0;i<4;i++) if (data[pos++] > 1) goto done;
    }
    out[at++]='{';
    for (i=0;i<3;i++) {
        uint32_t length; bool has=false; size_t mark;
        if (pos > expected || expected-pos<4) goto done;
        length=fms_u32(data+pos); pos+=4;
        if (length==0xffffffffU) continue;
        if (length>FMS_STR_LIMIT || length>expected-pos || (version>=14 && (length&1))) goto done;
        /* Reserve a field header. Empty/zero-only strings are discarded. */
        mark=at;
        if (any) out[at++]=',';
        out[at++]='"'; for (j=0;names[i][j];j++) out[at++]=names[i][j]; out[at++]='"'; out[at++]=':'; out[at++]='"';
        for (j=0;j<length;) {
            uint32_t c;
            if (version<14) { c=data[pos+j++]; if (c>=128) c='?'; }
            else {
                c=(uint32_t)data[pos+j] | ((uint32_t)data[pos+j+1]<<8); j+=2;
                if (c>=0xd800 && c<=0xdbff) {
                    uint32_t low;
                    if (length-j<2) goto done;
                    low=(uint32_t)data[pos+j] | ((uint32_t)data[pos+j+1]<<8); j+=2;
                    if (low<0xdc00 || low>0xdfff) goto done;
                    c=0x10000+((c-0xd800)<<10)+(low-0xdc00);
                } else if (c>=0xdc00 && c<=0xdfff) goto done;
            }
            if (c) { has=true; if (!fms_codepoint(out,cap,&at,c)) goto done; }
        }
        pos+=length;
        if (!has) at=mark;
        else { out[at++]='"'; any=true; }
    }
    out[at++]='}'; out[at]=0; ok=true;
    if (ok && !e->bStop && !xx_pd_is_stopped(e->pd)) { js_release(ctx,result); result=js_str(ctx,out); }
done:
    xx_mem_free(out); xx_mem_free(data); xx_mem_free(input); return result;
}
