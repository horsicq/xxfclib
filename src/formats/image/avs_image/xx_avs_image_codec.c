/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * AVS X image: big-endian width/height and straight ARGB8, concatenated frames.
 */
#include "xxfclib/formats/image/xx_image_codec.h"

static xx_image_status avs_load(const uint8_t *d,size_t n,const xx_image_load_options *o,xx_image *img)
{
    size_t p=0; uint64_t total=0; uint32_t count=0;
    while(p<n) {
        uint32_t w,h; xx_image_frame *f; xx_image_status st;
        if(!xx_image_in_range(n,p,8)) return XX_IMAGE_ERR_CORRUPT;
        w=xx_image_rd_u32be(d+p);h=xx_image_rd_u32be(d+p+4);p+=8;
        st=xx_image_check_dimensions(w,h,o);if(st!=XX_IMAGE_OK) return st;
        total+=(uint64_t)w*h;
        if(total>xx_image_codec_max_pixels(o) || total>(1U<<28) || ++count>4096) return XX_IMAGE_ERR_LIMIT;
        if((uint64_t)w*h*4>n-p) return XX_IMAGE_ERR_CORRUPT;
        if(!o || !o->first_frame_only || count==1) {
            f=xx_image_add_frame(img,w,h);if(!f) return XX_IMAGE_ERR_MEMORY;
            for(size_t i=0;i<(size_t)w*h;++i) {const uint8_t *q=d+p+i*4;uint8_t *t=f->rgba+i*4;t[0]=q[1];t[1]=q[2];t[2]=q[3];t[3]=q[0];}
        }
        p+=(size_t)w*h*4;
    }
    if(!count) return XX_IMAGE_ERR_FORMAT;
    img->info.frame_count=count;img->info.channels=4;img->info.bits_per_sample=8;img->info.bits_per_pixel=32;img->info.color_model=XX_IMAGE_COLOR_RGBA;img->info.has_alpha=true;
    XX_IMAGE_SET_STR(img->info.compression,"none");return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_avs_image={"avs_image","AVS X image","avs;x","image/x-avs",XX_IMAGE_CODEC_LOAD|XX_IMAGE_CODEC_ALPHA|XX_IMAGE_CODEC_MULTIFRAME,1222,NULL,avs_load,NULL};
