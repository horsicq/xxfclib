/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Alias/Wavefront PIX: big-endian geometry and 8-bit gray or BGR24 RLE.
 * No dependable signature; select by extension or explicit codec.
 */
#include "xxfclib/formats/image/xx_image_codec.h"

static xx_image_status pix_load(const uint8_t *d,size_t n,const xx_image_load_options *o,xx_image *img)
{
    uint32_t w,h,bits; size_t p=10; xx_image_status st; xx_image_frame *f=NULL;
    if (n<10) return XX_IMAGE_ERR_FORMAT;
    w=xx_image_rd_u16be(d); h=xx_image_rd_u16be(d+2); bits=xx_image_rd_u16be(d+8);
    if (bits!=8 && bits!=24) return XX_IMAGE_ERR_UNSUPPORTED;
    st=xx_image_check_dimensions(w,h,o); if(st!=XX_IMAGE_OK) return st;
    if ((uint64_t)w*h>(1U<<28)) return XX_IMAGE_ERR_LIMIT;
    /* Validate every packet before allocating a possibly large raster. */
    for(unsigned pass=0;pass<2;++pass) {
    p=10;
    if(pass) {f=xx_image_add_frame(img,w,h); if(!f) return XX_IMAGE_ERR_MEMORY;}
    for(uint32_t y=0;y<h;++y) {
        uint32_t x=0;
        while(x<w) {
            uint32_t run; uint8_t r,g,b;
            if(!xx_image_in_range(n,p,1+bits/8)) return XX_IMAGE_ERR_CORRUPT;
            run=d[p++]; if(!run || run>w-x) return XX_IMAGE_ERR_CORRUPT;
            b=d[p++]; g=r=b;
            if(bits==24) {g=d[p++]; r=d[p++];}
            for(uint32_t j=0;j<run;++j) {
                if(f) {uint8_t *q=f->rgba+((size_t)y*w+x)*4;q[0]=r;q[1]=g;q[2]=b;q[3]=255;}
                ++x;
            }
        }
    }
    if(p!=n) return XX_IMAGE_ERR_CORRUPT;
    }
    img->info.channels=bits/8; img->info.bits_per_sample=8; img->info.bits_per_pixel=bits;
    img->info.color_model=bits==8?XX_IMAGE_COLOR_GRAY:XX_IMAGE_COLOR_RGB;
    img->info.is_compressed=true; XX_IMAGE_SET_STR(img->info.compression,"RLE");
    if(!o || !o->skip_metadata) {xx_image_add_prop_uint(img,"PIX","x-offset",xx_image_rd_u16be(d+4));xx_image_add_prop_uint(img,"PIX","y-offset",xx_image_rd_u16be(d+6));}
    return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_alias_pix={"alias_pix","Alias/Wavefront PIX","pix;als","image/x-alias-pix",XX_IMAGE_CODEC_LOAD|XX_IMAGE_CODEC_INFO,979,NULL,pix_load,NULL};
