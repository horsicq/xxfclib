/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * MTV ray tracer: ASCII width height newline, RGB24; concatenated frames.
 */
#include "xxfclib/formats/image/xx_image_codec.h"

static int mtv_header(const uint8_t *d,size_t n,size_t *p,uint32_t *w,uint32_t *h)
{
    uint32_t v[2]={0,0}; size_t start=*p;
    for(unsigned k=0;k<2;++k) {
        unsigned digits=0;
        while(*p<n && (d[*p]==' ' || d[*p]=='\t')) ++*p;
        while(*p<n && d[*p]>='0' && d[*p]<='9') {
            unsigned c=d[(*p)++]-'0';
            if(++digits>10 || v[k]>(UINT32_MAX-c)/10) return 0;
            v[k]=v[k]*10+c;
        }
        if(!digits || !v[k]) return 0;
        if(k==0 && (*p>=n || (d[*p]!=' ' && d[*p]!='\t'))) return 0;
    }
    while(*p<n && (d[*p]==' ' || d[*p]=='\t')) ++*p;
    if(*p<n && d[*p]=='\r') ++*p;
    if(*p>=n || d[(*p)++]!='\n' || *p-start>64) return 0;
    *w=v[0]; *h=v[1]; return 1;
}
static xx_image_status mtv_load(const uint8_t *d,size_t n,const xx_image_load_options *o,xx_image *img)
{
    size_t p=0; uint64_t total=0; uint32_t count=0;
    while(p<n) {
        uint32_t w,h; xx_image_status st; xx_image_frame *f;
        if(!mtv_header(d,n,&p,&w,&h)) return XX_IMAGE_ERR_FORMAT;
        st=xx_image_check_dimensions(w,h,o); if(st!=XX_IMAGE_OK) return st;
        total+=(uint64_t)w*h;
        if(total>xx_image_codec_max_pixels(o) || total>(1U<<28) || ++count>4096) return XX_IMAGE_ERR_LIMIT;
        if((uint64_t)w*h*3>n-p) return XX_IMAGE_ERR_CORRUPT;
        if(!o || !o->first_frame_only || count==1) {
            f=xx_image_add_frame(img,w,h); if(!f) return XX_IMAGE_ERR_MEMORY;
            for(size_t i=0;i<(size_t)w*h;++i) {f->rgba[i*4]=d[p+i*3];f->rgba[i*4+1]=d[p+i*3+1];f->rgba[i*4+2]=d[p+i*3+2];f->rgba[i*4+3]=255;}
        }
        p+=(size_t)w*h*3;
    }
    if(!count) return XX_IMAGE_ERR_FORMAT;
    img->info.frame_count=count; img->info.channels=3;img->info.bits_per_sample=8;img->info.bits_per_pixel=24;img->info.color_model=XX_IMAGE_COLOR_RGB;
    XX_IMAGE_SET_STR(img->info.compression,"none"); return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_mtv_image={"mtv_image","MTV ray tracer image","mtv","image/x-mtv",XX_IMAGE_CODEC_LOAD|XX_IMAGE_CODEC_MULTIFRAME,1224,NULL,mtv_load,NULL};
