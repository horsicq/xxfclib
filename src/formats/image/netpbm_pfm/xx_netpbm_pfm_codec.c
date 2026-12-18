/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Portable Float Map: bottom-up IEEE binary32 gray/RGB, either endian.
 * Display policy: divide by absolute scale, clamp to [0,1], round to RGBA8.
 * NaN and negative infinity map to black; positive infinity maps to white.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int pfm_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
static int pfm_token(const uint8_t *d, size_t n, size_t *p, char *s, size_t cap)
{
    size_t z = 0;
    for (;;) {
        while (*p < n && pfm_space(d[*p])) ++*p;
        if (*p >= n || d[*p] != '#') break;
        while (*p < n && d[*p] != '\n') ++*p;
    }
    while (*p < n && !pfm_space(d[*p]) && d[*p] != '#') {
        if (z + 1 >= cap) return 0;
        s[z++] = (char)d[(*p)++];
    }
    s[z] = 0;
    return z != 0;
}
static int pfm_uint(const char *s, uint32_t *v)
{
    uint32_t x = 0;
    if (!*s) return 0;
    while (*s) {
        unsigned c = (unsigned char)*s++;
        if (c < '0' || c > '9' || x > (UINT32_MAX - (c - '0')) / 10) return 0;
        x = x * 10 + c - '0';
    }
    *v = x;
    return x != 0;
}
static int pfm_header(const uint8_t *d, size_t n, uint32_t *w, uint32_t *h, unsigned *channels, double *scale, size_t *p)
{
    char s[64], *end;
    if (n < 3 || d[0] != 'P' || (d[1] != 'F' && d[1] != 'f') || !pfm_space(d[2])) return 0;
    *channels = d[1] == 'F' ? 3 : 1;
    *p = 2;
    if (!pfm_token(d,n,p,s,sizeof(s)) || !pfm_uint(s,w) || !pfm_token(d,n,p,s,sizeof(s)) || !pfm_uint(s,h) || !pfm_token(d,n,p,s,sizeof(s))) return 0;
    /* Decimal scale only; reject strtod's hex, infinity and NaN extensions. */
    for (size_t i = 0; s[i]; ++i) if (!(s[i] >= '0' && s[i] <= '9') && s[i] != '.' && s[i] != '+' && s[i] != '-' && s[i] != 'e' && s[i] != 'E') return 0;
    *scale = strtod(s, &end);
    if (*end || !isfinite(*scale) || *scale == 0) return 0;
    while (*p < n && (d[*p] == ' ' || d[*p] == '\t')) ++*p;
    if (*p < n && d[*p] == '\r') ++*p;
    if (*p >= n || d[(*p)++] != '\n') return 0;
    return 1;
}
static int pfm_probe(const uint8_t *d, size_t n)
{
    uint32_t w,h; unsigned c; double s; size_t p;
    return pfm_header(d,n,&w,&h,&c,&s,&p) && (uint64_t)w*h <= (1U<<28) ? 95 : 0;
}
static xx_image_status pfm_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w,h; unsigned c; double scale; size_t p; xx_image_frame *f; xx_image_status st;
    int little;
    if (!pfm_header(d,n,&w,&h,&c,&scale,&p)) return XX_IMAGE_ERR_FORMAT;
    st = xx_image_check_dimensions(w,h,o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w*h > (1U<<28)) return XX_IMAGE_ERR_LIMIT;
    if ((uint64_t)w*h*c*4 > n-p) return XX_IMAGE_ERR_CORRUPT;
    little = scale < 0; scale = fabs(scale);
    f = xx_image_add_frame(img,w,h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t y=0;y<h;++y) for (uint32_t x=0;x<w;++x) {
        uint8_t *out = f->rgba + ((size_t)(h-1-y)*w+x)*4;
        for (unsigned k=0;k<c;++k) {
            uint32_t bits = little ? xx_image_rd_u32le(d+p) : xx_image_rd_u32be(d+p);
            float value; double v; uint8_t z;
            memcpy(&value,&bits,4); p += 4; v = (double)value/scale;
            z = !(v > 0) ? 0 : v >= 1 ? 255 : (uint8_t)(v*255+0.5);
            if (c==1) out[0]=out[1]=out[2]=z; else out[k]=z;
        }
        out[3]=255;
    }
    img->info.channels=c; img->info.bits_per_sample=32; img->info.bits_per_pixel=c*32;
    img->info.color_model=c==1 ? XX_IMAGE_COLOR_GRAY : XX_IMAGE_COLOR_RGB;
    XX_IMAGE_SET_STR(img->info.compression,"none");
    XX_IMAGE_SET_STR(img->info.color_space,"linear");
    if (!o || !o->skip_metadata) xx_image_add_prop_real(img,"PFM","scale",scale);
    return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_netpbm_pfm = {"netpbm_pfm","Portable Float Map","pfm","image/x-portable-floatmap",XX_IMAGE_CODEC_LOAD|XX_IMAGE_CODEC_INFO,932,pfm_probe,pfm_load,NULL};
