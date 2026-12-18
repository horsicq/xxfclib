/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Softimage PIC 1.0/1.6, RGB/RGBA channel packets, stored/pure/mixed RLE.
 * 8-bit samples and 16-bit big-endian samples (high-byte display reduction).
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>

typedef struct pic_packet {unsigned bits,type,mask,size;} pic_packet;
static int pic_probe(const uint8_t *d,size_t n)
{
    return n>=104 && xx_image_rd_u32be(d)==0x5380f634U && !memcmp(d+88,"PICT",4) && xx_image_rd_u16be(d+92) && xx_image_rd_u16be(d+94) ? 100:0;
}
static void pic_pixel(uint8_t *out,const uint8_t *in,const pic_packet *q)
{
    for(unsigned k=0;k<4;++k) if(q->mask&(128U>>k)) {out[k]=*in;in+=q->bits/8;}
}
static xx_image_status pic_load(const uint8_t *d,size_t n,const xx_image_load_options *o,xx_image *img)
{
    uint32_t w,h,version,ratio; unsigned seen=0,num=0,bpp=0,bits=0;size_t p=104,start;pic_packet q[4];xx_image_frame *f=NULL;xx_image_status st;
    if(!pic_probe(d,n)) return XX_IMAGE_ERR_FORMAT;
    version=xx_image_rd_u32be(d+4);ratio=xx_image_rd_u32be(d+96);
    if((version!=0x3f800000U && version!=0x3fcccccdU) || xx_image_rd_u16be(d+100)>3 || xx_image_rd_u16be(d+102)) return XX_IMAGE_ERR_UNSUPPORTED;
    if((ratio&0x80000000U) || !(ratio&0x7fffffffU) || (ratio&0x7f800000U)==0x7f800000U) return XX_IMAGE_ERR_CORRUPT;
    w=xx_image_rd_u16be(d+92);h=xx_image_rd_u16be(d+94);
    st=xx_image_check_dimensions(w,h,o);if(st!=XX_IMAGE_OK) return st;
    if((uint64_t)w*h>(1U<<28)) return XX_IMAGE_ERR_LIMIT;
    for(;;) {
        unsigned next,channels=0;
        if(num==4 || !xx_image_in_range(n,p,4)) return XX_IMAGE_ERR_CORRUPT;
        next=d[p];q[num].bits=d[p+1];q[num].type=d[p+2];q[num].mask=d[p+3];p+=4;
        if(next>1 || !q[num].mask || (q[num].mask&15) || (q[num].mask&seen)) return XX_IMAGE_ERR_CORRUPT;
        if((q[num].bits!=8 && q[num].bits!=16) || q[num].type>2) return XX_IMAGE_ERR_UNSUPPORTED;
        for(unsigned k=0;k<4;++k) if(q[num].mask&(128U>>k)) ++channels;
        q[num].size=channels*(q[num].bits/8);seen|=q[num].mask;bpp+=channels*q[num].bits;
        if(!num) bits=q[num].bits;else if(bits!=q[num].bits) bits=0;
        ++num;if(!next) break;
    }
    if(seen!=0xe0 && seen!=0xf0) return XX_IMAGE_ERR_UNSUPPORTED;
    start=p;
    /* First validate all runs without allocating, then decode the same runs. */
    for(unsigned pass=0;pass<2;++pass) {
    p=start;
    if(pass) {f=xx_image_add_frame(img,w,h);if(!f) return XX_IMAGE_ERR_MEMORY;for(size_t i=0;i<(size_t)w*h;++i) f->rgba[i*4+3]=255;}
    for(uint32_t y=0;y<h;++y) for(unsigned k=0;k<num;++k) {
        uint32_t x=0;
        while(x<w) {
            uint32_t count;int literal=0;
            if(q[k].type==0) {count=w-x;literal=1;}
            else {
                unsigned code;
                if(p>=n) return XX_IMAGE_ERR_CORRUPT;
                code=d[p++];
                if(q[k].type==1) count=code;
                else if(code<128) {count=code+1;literal=1;}
                else if(code==128) {if(!xx_image_in_range(n,p,2)) return XX_IMAGE_ERR_CORRUPT;count=xx_image_rd_u16be(d+p);p+=2;}
                else count=code-127;
            }
            if(!count || count>w-x || !xx_image_in_range(n,p,(size_t)(literal?count:1)*q[k].size)) return XX_IMAGE_ERR_CORRUPT;
            if(f) for(uint32_t j=0;j<count;++j) pic_pixel(f->rgba+((size_t)y*w+x+j)*4,d+p+(literal?(size_t)j*q[k].size:0),&q[k]);
            p+=(size_t)(literal?count:1)*q[k].size;x+=count;
        }
    }
    if(p!=n) return XX_IMAGE_ERR_CORRUPT;
    }
    img->info.channels=seen==0xf0?4:3;img->info.bits_per_sample=bits;img->info.bits_per_pixel=bpp;img->info.has_alpha=seen==0xf0;img->info.color_model=seen==0xf0?XX_IMAGE_COLOR_RGBA:XX_IMAGE_COLOR_RGB;
    for(unsigned k=0;k<num;++k) if(q[k].type) img->info.is_compressed=true;
    XX_IMAGE_SET_STR(img->info.compression,img->info.is_compressed?"RLE":"none");
    if(!o || !o->skip_metadata) xx_image_add_prop_textn(img,"PIC","comment",(const char *)d+8,80);
    return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_softimage_pic={"softimage_pic","Softimage PIC","pic;soft","image/x-softimage-pic",XX_IMAGE_CODEC_LOAD|XX_IMAGE_CODEC_ALPHA|XX_IMAGE_CODEC_INFO,978,pic_probe,pic_load,NULL};
