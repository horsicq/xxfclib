/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Aron Strandberg (gea-unpack format reference).
 * Copyright (c) 2006-2009 The Gentee Group. All rights reserved.
 * See LICENSE.gea-unpack and LICENSE.GENTEE for MIT permission notices. */
#include "xx_gentee_later.h"
#include "xx_gentee_lzge.h"
#include "xx_gentee_ppm.h"
#include <string.h>
#include <stdio.h>
#ifdef XX_GENTEE_PPM_STANDALONE
#include <stdlib.h>
#define xx_mem_alloc malloc
#define xx_mem_free free
#else
#include "xxfclib/memory/xx_memory.h"
#endif
#define LT_TABLE 0x1000000U
#define LT_MEMBER 0x20000000U
typedef struct lt_segment_s {
    uint64_t start, end, physical;
    unsigned volume;
    int missing;
} lt_segment;
typedef struct lt_state_s {
    xx_later_read_fn read;
    xx_later_size_fn size;
    void *context;
    lt_segment *segments;
    size_t segment_count, next;
    xx_gentee_ppm *ppm;
    uint8_t *history;
    size_t history_size;
} lt_state;
static unsigned lt_u16(const uint8_t *p) { return p[0] | ((unsigned)p[1] << 8); }
static uint32_t lt_u32(const uint8_t *p) { return p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
static uint64_t lt_u64(const uint8_t *p) { return lt_u32(p) | ((uint64_t)lt_u32(p+4)<<32); }
static int lt_span(uint64_t p, uint64_t n, uint64_t size) { return p <= size && n <= size-p; }
static uint32_t lt_crc(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffU;
    size_t i; unsigned k;
    for (i=0; i<n; ++i) {
        c ^= p[i];
        for (k=0; k<8; ++k) c = (c>>1) ^ ((c&1) ? 0xedb88320U : 0);
    }
    return c;
}
static int lt_pe(xx_later_read_fn read, void *ctx, uint64_t size, uint64_t *overlay, int *launcher)
{
    uint8_t h[64], nt[24], s[40], mark[24];
    uint32_t pe, optional, n, i;
    uint64_t tab, off, bytes;
    *overlay = 0; *launcher = 0;
    if (size<64 || !read(ctx,NULL,0,h,64) || memcmp(h,"MZ",2)) return 0;
    pe=lt_u32(h+60);
    if (pe<64 || pe>65536 || !lt_span(pe,24,size) || !read(ctx,NULL,pe,nt,24) || memcmp(nt,"PE\0\0",4)) return 0;
    n=lt_u16(nt+6); optional=lt_u16(nt+20); tab=(uint64_t)pe+24+optional;
    if (!n || n>96 || optional<64 || optional>4096 || !lt_span(tab,n*40U,size)) return 0;
    for (i=0; i<n; ++i) {
        if (!read(ctx,NULL,tab+i*40,s,40)) return 0;
        bytes=lt_u32(s+16); off=lt_u32(s+20);
        if (bytes) {
            if (!lt_span(off,bytes,size)) return 0;
            if (off+bytes>*overlay) *overlay=off+bytes;
        }
        /* Observed launcher descriptor begins .rdata with the product name.
         * It is a gate only; the full container parser checks actual bounds. */
        if (!memcmp(s,".rdata",6)) {
            if (bytes>=8+sizeof(mark) && read(ctx,NULL,off+8,mark,sizeof(mark)) &&
                !memcmp(mark,"Gentee Launcher\0",16)) *launcher=1;
            if (bytes>=176+sizeof(mark) && read(ctx,NULL,off+176,mark,sizeof(mark)) &&
                !memcmp(mark,"Gentee Launcher\0",16)) *launcher=1;
        }
    }
    return *overlay && lt_span(*overlay,73,size);
}
int xx_later_probe(xx_later_read_fn read, void *ctx, uint64_t size)
{
    uint64_t overlay; int launcher; uint8_t b[12];
    if (!read || size<73 || !read(ctx,NULL,0,b,sizeof(b))) return 0;
    if (!memcmp(b,"GEA\0\0\0",6) && (lt_u16(b+10)==1 || lt_u16(b+10)==2)) return 1;
    if (!lt_pe(read,ctx,size,&overlay,&launcher) || !read(ctx,NULL,overlay,b,sizeof(b))) return 0;
    return launcher || (!memcmp(b,"GEA\0\0\0",6) && (lt_u16(b+10)==1 || lt_u16(b+10)==2));
}
static int lt_trailer(xx_later_read_fn read, void *ctx, uint64_t end, uint64_t size)
{
    uint8_t b[64], nt[24], opt[4096], pad[8];
    uint64_t cert, bytes, p, q; uint32_t n; unsigned pe, os, dd, i;
    if (end==size) return 1;
    if (end>size || !read(ctx,NULL,0,b,64) || memcmp(b,"MZ",2)) return 0;
    pe=lt_u32(b+60);
    if (!read(ctx,NULL,pe,nt,24)) return 0;
    os=lt_u16(nt+20);
    if (os<2 || os>4096 || !read(ctx,NULL,(uint64_t)pe+24,opt,os)) return 0;
    dd=lt_u16(opt)==0x10b ? 96 : lt_u16(opt)==0x20b ? 112 : 0;
    if (!dd || os<dd+40 || lt_u32(opt+dd-4)<5) return 0;
    cert=lt_u32(opt+dd+32); bytes=lt_u32(opt+dd+36);
    if (cert!=((end+7)&~(uint64_t)7) || bytes<8 || !lt_span(cert,bytes,size) || cert+bytes!=size) return 0;
    if (!read(ctx,NULL,end,pad,(size_t)(cert-end))) return 0;
    for (i=0;i<cert-end;++i) if (pad[i]) return 0;
    for (p=cert;p<size;p=q) {
        if (!lt_span(p,8,size) || !read(ctx,NULL,p,b,8)) return 0;
        n=lt_u32(b); q=(p+n+7)&~(uint64_t)7;
        if (n<8 || q>size || (lt_u16(b+4)!=0x100 && lt_u16(b+4)!=0x200) || lt_u16(b+6)!=2) return 0;
        if (!read(ctx,NULL,p+n,pad,(size_t)(q-p-n))) return 0;
        for (i=0;i<q-p-n;++i) if (pad[i]) return 0;
    }
    return 1;
}
/* The volume-number field of the pattern, as CreateInstall and the XArchive
 * reader (ciFormatVolumeName) take it: one '%', an optional '0' fill flag,
 * at most two width digits (<= 10), then 'i' or 'd'.  On success *start and
 * *end bound the field and *width/*zero describe it. */
static int lt_field(const char *pattern, size_t *start, size_t *end, unsigned *width, int *zero)
{
    const char *pct=strchr(pattern,'%'), *p;
    unsigned w=0, digits=0;
    if (!pct || strchr(pct+1,'%')) return 0;
    p=pct+1; *zero=0;
    if (*p=='0') { *zero=1; ++p; }
    while (*p>='0' && *p<='9') {
        if (++digits>2) return 0;
        w=w*10+(unsigned)(*p-'0');
        if (w>10) return 0;
        ++p;
    }
    if (*p!='i' && *p!='d') return 0;
    *start=(size_t)(pct-pattern); *end=(size_t)(p+1-pattern); *width=w;
    return 1;
}
static int lt_volume(const xx_later_archive *a, unsigned index, char *out)
{
    size_t start, end, o, k, digits=0;
    unsigned width, v;
    int zero;
    char number[16];
    if (!index) { out[0]=0; return 1; }
    if (!lt_field(a->pattern,&start,&end,&width,&zero)) return 0;
    v=index+1;
    do { number[digits++]=(char)('0'+v%10); v/=10; } while (v && digits<sizeof(number));
    if (start+(width>digits ? width : digits)+strlen(a->pattern+end)+1>4097) return 0;
    memcpy(out,a->pattern,start); o=start;
    for (k=digits; k<width; ++k) out[o++]=zero ? '0' : ' ';
    for (k=digits; k>0; --k) out[o++]=number[k-1];
    memcpy(out+o,a->pattern+end,strlen(a->pattern+end)+1);
    return 1;
}
static int lt_read(xx_later_archive *a, uint64_t offset, void *out, size_t n)
{
    lt_state *s=(lt_state *)a->private_state;
    size_t i, k; char name[4097];
    if (n>LT_TABLE || !lt_span(offset,n,a->packed)) return 0;
    for (i=0; i<s->segment_count && n; ++i) {
        lt_segment *seg=&s->segments[i];
        if (seg->start<=offset && offset<seg->end) {
            k=n; if ((uint64_t)k>seg->end-offset) k=(size_t)(seg->end-offset);
            if (seg->missing || !lt_volume(a,seg->volume,name) || !s->read(s->context,seg->volume ? name : NULL,seg->physical+offset-seg->start,out,k)) return 0;
            offset+=k; out=(uint8_t *)out+k; n-=k;
        }
    }
    return n==0;
}
static int lt_string(const uint8_t *raw, size_t n, size_t *p, const uint8_t **str, size_t *len)
{
    size_t q=*p;
    while (q<n && raw[q] && q-*p<=4096) ++q;
    if (q==n || q-*p>4096) return 0;
    *str=raw+*p; *len=q-*p; *p=q+1;
    return 1;
}
static int lt_descriptions(xx_later_archive *a, const uint8_t *raw, size_t n)
{
    size_t p=0, cap=n/23+1, fixed=a->version==2 ? 30 : 22, fn=0, nn, k, length;
    const uint8_t *folder=(const uint8_t *)"", *name;
    uint32_t attr=0, group=0, password=0;
    uint64_t logical=0;
    xx_later_member *m;
    if (cap>100000) cap=100000;
    a->members=(xx_later_member *)xx_mem_alloc(cap*sizeof(*a->members));
    if (!a->members) return 0;
    memset(a->members,0,cap*sizeof(*a->members));
    while (p<n) {
        if (a->count>=cap || !lt_span(p,fixed,n)) return 0;
        m=&a->members[a->count++];
        m->flags=lt_u16(raw+p); m->filetime=lt_u64(raw+p+2);
        if (m->flags&~0x1f1U) return 0;
        if (a->version==2) { m->size=lt_u64(raw+p+10); m->packed=lt_u64(raw+p+18); m->crc=lt_u32(raw+p+26); }
        else { m->size=lt_u32(raw+p+10); m->packed=lt_u32(raw+p+14); m->crc=lt_u32(raw+p+18); }
        p+=fixed;
        if (m->size>LT_MEMBER) return 0;
        if (m->flags&1) { if (!lt_span(p,4,n)) return 0; attr=lt_u32(raw+p); p+=4; }
        if (m->flags&32) { if (!lt_span(p,8,n)) return 0; m->version[0]=lt_u32(raw+p); m->version[1]=lt_u32(raw+p+4); p+=8; }
        if (m->flags&64) { if (!lt_span(p,4,n)) return 0; group=lt_u32(raw+p); p+=4; }
        if (m->flags&128) { if (!lt_span(p,4,n)) return 0; password=lt_u32(raw+p); p+=4; }
        if (!lt_string(raw,n,&p,&name,&nn) || !nn) return 0;
        if ((m->flags&16) && !lt_string(raw,n,&p,&folder,&fn)) return 0;
        while (fn && (folder[fn-1]=='/' || folder[fn-1]=='\\')) --fn;
        length=nn+(fn ? fn+1 : 0);
        m->name=(char *)xx_mem_alloc(length+1);
        if (!m->name) return 0;
        for (k=0; k<fn; ++k) m->name[k]=folder[k]=='\\' ? '/' : (char)folder[k];
        if (fn) m->name[fn]='/';
        memcpy(m->name+(fn ? fn+1 : 0),name,nn); m->name[length]=0;
        m->attributes=attr; m->group=group; m->password=password; m->offset=logical;
        if (m->packed>a->packed-logical) return 0;
        logical+=m->packed;
    }
    return logical==a->packed;
}
void xx_later_close(xx_later_archive *a)
{
    size_t i; lt_state *s;
    if (!a) return;
    if (a->members) {
        for (i=0; i<a->count; ++i) if (a->members[i].name) xx_mem_free(a->members[i].name);
        xx_mem_free(a->members);
    }
    s=(lt_state *)a->private_state;
    if (s) {
        if (s->segments) xx_mem_free(s->segments);
        if (s->history) xx_mem_free(s->history);
        xx_gentee_ppm_free(s->ppm);
        xx_mem_free(s);
    }
    xx_mem_free(a);
}
xx_later_archive *xx_later_open(xx_later_read_fn read, xx_later_size_fn get_size, void *ctx)
{
    xx_later_archive *a=NULL;
    lt_state *s=NULL;
    uint8_t header[73]={0}, prefix[10], *probe=NULL, *head=NULL, *raw=NULL;
    uint64_t size, overlay=0, gea=UINT64_MAX, main_end, last_end, volume_size, cursor=0, physical, bytes, expected;
    uint32_t hb, db, unique; size_t bound, i, stop, used, q; unsigned index; int launcher, ok=0;
    char name[4097];
    if (!read || !get_size || !(size=get_size(ctx,NULL)) || !xx_later_probe(read,ctx,size) || !read(ctx,NULL,0,prefix,2)) return NULL;
    if (!memcmp(prefix,"MZ",2) && !lt_pe(read,ctx,size,&overlay,&launcher)) return NULL;
    bound=(size-overlay)<65536 ? (size_t)(size-overlay) : 65536;
    probe=(uint8_t *)xx_mem_alloc(bound);
    if (!probe || !read(ctx,NULL,overlay,probe,bound)) goto done;
    for (i=0; i+73<=bound; ++i) {
        const uint8_t *b=probe+i;
        if (!memcmp(b,"GEA\0\0\0",6) && (lt_u16(b+10)==1 || lt_u16(b+10)==2) &&
            lt_u32(b+26)>73 && lt_u32(b+26)<=LT_TABLE && lt_u64(b+42)<=size) {
            if (gea!=UINT64_MAX) goto done;
            gea=overlay+i; memcpy(header,b,73);
        }
    }
    if (gea==UINT64_MAX) goto done;
    a=(xx_later_archive *)xx_mem_alloc(sizeof(*a));
    if (!a) goto done;
    memset(a,0,sizeof(*a));
    s=(lt_state *)xx_mem_alloc(sizeof(*s));
    if (!s) goto done;
    memset(s,0,sizeof(*s)); a->private_state=s;
    s->read=read; s->size=get_size; s->context=ctx;
    a->gea=gea; a->version=lt_u16(header+10); a->flags=lt_u32(header+20); a->volumes=lt_u16(header+24);
    unique=lt_u32(header+6); hb=lt_u32(header+26); db=lt_u32(header+38); a->packed=lt_u64(header+30);
    main_end=lt_u64(header+42); volume_size=lt_u64(header+50); last_end=lt_u64(header+58);
    a->moved=lt_u32(header+66); a->memory_mb=header[70]; a->block_bytes=header[71]*0x40000U; a->solid_bytes=header[72]*0x40000U;
    a->end=main_end; a->data_start=gea+hb;
    if ((a->flags&~6U) || !a->volumes || !db || db>LT_TABLE || !a->memory_mb || a->memory_mb>64 ||
        !a->block_bytes || a->block_bytes>0x800000U || a->solid_bytes>0x800000U || !lt_span(gea,hb,main_end) || main_end>size || a->moved>main_end-a->data_start) goto done;
    if ((a->version==2)!=!!(a->flags&4) || !lt_trailer(read,ctx,main_end,size)) goto done;
    head=(uint8_t *)xx_mem_alloc(hb); raw=(uint8_t *)xx_mem_alloc(db);
    if (!head || !raw || !read(ctx,NULL,gea,head,hb)) goto done;
    stop=73; while (stop<hb && head[stop] && stop-73<=4096) ++stop;
    if (stop==hb || stop-73>4096) goto done;
    memcpy(a->pattern,head+73,stop-73); a->pattern[stop-73]=0;
    if (a->flags&2) { if (!xx_gentee_lzge(head+stop+1,hb-stop-1,NULL,0,raw,db,&used)) goto done; }
    else { if (db!=hb-stop-1) goto done; memcpy(raw,head+stop+1,db); }
    if (!lt_descriptions(a,raw,db)) goto done;
    if (a->volumes==1 && last_end!=main_end) goto done;
    if (a->volumes>1) {
        size_t fs, fe; unsigned fw; int fz;
        if (!lt_field(a->pattern,&fs,&fe,&fw,&fz) || strpbrk(a->pattern,"/\\:")) goto done;
    }
    s->segments=(lt_segment *)xx_mem_alloc(((size_t)a->volumes+1)*sizeof(*s->segments));
    if (!s->segments) goto done;
    for (index=0; index<a->volumes; ++index) {
        lt_segment *seg=&s->segments[s->segment_count++];
        physical=index ? 10 : a->data_start+a->moved;
        expected=index ? (index==a->volumes-1 ? last_end : volume_size) : main_end;
        if (expected<physical || !lt_volume(a,index,name)) goto done;
        bytes=get_size(ctx,index ? name : NULL);
        seg->missing=bytes==0;
        if (!index && bytes && bytes!=size) goto done;
        /* A continuation volume of the wrong size, or whose 10-byte header
         * names another volume or archive, is a stale file: its members are
         * listed as missing, as when no file is there, and never read. */
        if (index && bytes && (bytes!=expected || !read(ctx,name,0,prefix,10) || memcmp(prefix,"GEA\0",4) || lt_u16(prefix+4)!=index || lt_u32(prefix+6)!=unique))
            seg->missing=1;
        seg->start=cursor; seg->physical=physical; seg->volume=index;
        if (expected-physical>a->packed-cursor) goto done;
        cursor+=expected-physical; seg->end=cursor;
    }
    if (a->moved) {
        lt_segment *seg=&s->segments[s->segment_count++];
        if (a->moved>a->packed-cursor) goto done;
        seg->start=cursor; cursor+=a->moved; seg->end=cursor;
        seg->physical=a->data_start; seg->volume=0; seg->missing=0;
    }
    if (cursor!=a->packed) goto done;
    for (i=0; i<a->count; ++i) for (q=0; q<s->segment_count; ++q) {
        lt_segment *seg=&s->segments[q]; xx_later_member *m=&a->members[i];
        if (seg->missing && m->offset<seg->end && m->offset+m->packed>seg->start) m->missing=1;
    }
    ok=1;
done:
    if (probe) xx_mem_free(probe);
    if (head) xx_mem_free(head);
    if (raw) xx_mem_free(raw);
    if (!ok) {
        if (a) { if (a->private_state!=s && s) xx_mem_free(s); xx_later_close(a); }
        else if (s) xx_mem_free(s);
        return NULL;
    }
    return a;
}
static void lt_reset(lt_state *s)
{
    s->next=0; s->history_size=0;
    xx_gentee_ppm_free(s->ppm); s->ppm=NULL;
}
static int lt_member(xx_later_archive *a, size_t index, uint8_t **output, size_t *out_size)
{
    lt_state *s=(lt_state *)a->private_state;
    xx_later_member *m=&a->members[index];
    uint8_t header[9], *packed=NULL, *out=NULL;
    uint64_t p=m->offset, end=p+m->packed, n64;
    size_t n, size=0, decoded, used, expect, bh=(a->flags&4) ? 9 : 5, blocks=0, keep;
    unsigned mode, codec, order;
    int ok=0;
    if (m->password || m->missing) return 0;
    out=(uint8_t *)xx_mem_alloc((size_t)m->size+1);
    if (!out) return 0;
    while (p<end) {
        if (!lt_span(p,bh,end) || !lt_read(a,p,header,bh)) goto done;
        mode=header[0]; n64=bh==9 ? lt_u64(header+1) : lt_u32(header+1);
        codec=(mode&127)>>4; order=(mode&15)+1;
        if (!!(mode&128)!=(blocks==0) || !n64 || n64>LT_TABLE || !lt_span(p+bh,n64,end) || codec>2) goto done;
        n=(size_t)n64;
        if (codec && n>a->block_bytes) goto done;
        packed=(uint8_t *)xx_mem_alloc(n);
        if (!packed || !lt_read(a,p+bh,packed,n)) goto done;
        expect=(size_t)m->size-size; if (expect>a->block_bytes) expect=a->block_bytes;
        if (!codec) {
            if (n>m->size-size) goto done;
            memcpy(out+size,packed,n); decoded=n; s->history_size=0;
            xx_gentee_ppm_free(s->ppm); s->ppm=NULL;
        } else if (codec==1) {
            if (order!=1) s->history_size=0;
            else if (s->history_size+expect>(size_t)a->block_bytes+a->solid_bytes) {
                keep=s->history_size; if (keep>a->solid_bytes) keep=a->solid_bytes;
                memmove(s->history,s->history+s->history_size-keep,keep); s->history_size=keep;
            }
            if (!xx_gentee_lzge(packed,n,s->history,s->history_size,out+size,expect,&used)) goto done;
            decoded=expect;
            if (!s->history) {
                s->history=(uint8_t *)xx_mem_alloc((size_t)a->block_bytes+a->solid_bytes);
                if (!s->history) goto done;
            }
            memcpy(s->history+s->history_size,out+size,decoded); s->history_size+=decoded;
            xx_gentee_ppm_free(s->ppm); s->ppm=NULL;
        } else {
            if (!s->ppm) {
                s->ppm=xx_gentee_ppm_create();
                if (!s->ppm || !xx_gentee_ppm_start(s->ppm,a->memory_mb)) goto done;
            }
            if (!xx_gentee_ppm_decode(s->ppm,packed,n,order,out+size,expect,&decoded,&used) || used!=n || decoded!=expect) goto done;
            s->history_size=0;
        }
        size+=decoded; p+=bh+n; ++blocks;
        xx_mem_free(packed); packed=NULL;
    }
    if (size!=m->size || lt_crc(out,size)!=m->crc) goto done;
    *output=out; *out_size=size; out=NULL; ok=1;
done:
    if (packed) xx_mem_free(packed);
    if (out) xx_mem_free(out);
    return ok;
}
int xx_later_extract(xx_later_archive *a, size_t member, uint8_t **output, size_t *size)
{
    lt_state *s; uint8_t *data, mode; size_t n, i; unsigned codec, order;
    if (output) *output=NULL;
    if (size) *size=0;
    if (!a || !output || !size || member>=a->count) return 0;
    s=(lt_state *)a->private_state;
    if (member<s->next) lt_reset(s);
    /* Replay only actual dependencies. This also permits an independent
     * member after an absent volume or failed earlier stream to be read. */
    for (i=member;i>s->next;--i) {
        if (!a->members[i].packed || !lt_read(a,a->members[i].offset,&mode,1)) continue;
        codec=(mode&127)>>4; order=(mode&15)+1;
        if (codec==0 || ((codec==1 || codec==2) && order>1)) {
            lt_reset(s); s->next=i; break;
        }
    }
    while (s->next<=member) {
        data=NULL; n=0;
        if (!lt_member(a,s->next,&data,&n)) { lt_reset(s); return 0; }
        ++s->next;
        if (s->next==member+1) { *output=data; *size=n; }
        else xx_mem_free(data);
    }
    return 1;
}
