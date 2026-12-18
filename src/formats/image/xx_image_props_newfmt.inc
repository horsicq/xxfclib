/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Abstract image interface readers for the formats added by lane newfmt
 * (Atari ST screens, BLP, Pictor, MSP, DCX, WAL, PIL IM, MacPaint, Pixar,
 * Photo CD, GD/GD2, MPO, FTEX, IFF DEEP/RGBN/RGB8, JPEG-LS) and for FITS,
 * SPIDER and FLIC.  Header facts only; included from
 * xx_image_props_readers.inc.  Each reader checks the header itself, because
 * readers are also tried on fast-signature guesses.
 */

/* ---- shared helpers ------------------------------------------------------ */

static void ipn_st(xx_image_props *p, unsigned res, unsigned colors)
{
    p->width = res == 0 ? 320U : 640U;
    p->height = res == 2 ? 400U : 200U;
    p->bits_per_pixel = res == 0 ? 4U : (res == 1 ? 2U : 1U);
    p->bits_per_sample = p->bits_per_pixel;
    p->channels = 1;
    p->color_model = res == 2 ? XX_IMAGE_COLOR_BILEVEL : XX_IMAGE_COLOR_INDEXED;
    p->palette_entries = res == 2 ? 2U : colors;
    p->is_top_down = true;
    p->frame_count = 1;
    IP_SET(p->pixel_format, res == 0 ? "4 bitplanes" : (res == 1 ? "2 bitplanes" : "1 bitplane"));
    IP_SET(p->color_space, "Atari ST RGB");
}

static int64_t ipn_size(xx_io_device *dev, int64_t base)
{
    int64_t s = xx_io_size(dev);
    return s > base ? s - base : 0;
}

/* ---- Atari ST ------------------------------------------------------------ */

static bool ip_read_atari_neochrome(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[4];
    unsigned res;
    if (ipn_size(dev, base) < 32128 || !ip_read(dev, base, h, 4) || ip_u16be(h) != 0) return false;
    res = ip_u16be(h + 2);
    if (res > 2) return false;
    ipn_st(p, res, 16);
    p->pixel_data_offset = 128;
    p->pixel_data_size = 32000;
    IP_SET(p->compression, "none");
    return true;
}

static bool ip_read_atari_degas(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[2];
    unsigned w;
    if (ipn_size(dev, base) < 35 || !ip_read(dev, base, h, 2)) return false;
    w = ip_u16be(h);
    if ((w & 0x7FFFU) > 2) return false;
    ipn_st(p, w & 0x7FFFU, 16);
    p->is_compressed = (w & 0x8000U) != 0;
    p->pixel_data_offset = 34;
    p->pixel_data_size = p->is_compressed ? -1 : 32000;
    IP_SET(p->compression, p->is_compressed ? "PackBits" : "none");
    IP_SET(p->version, p->is_compressed ? "Degas Elite compressed" : "Degas");
    return true;
}

static bool ip_read_atari_crackart(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[4];
    if (!ip_read(dev, base, h, 4) || h[0] != 'C' || h[1] != 'A' || h[2] > 1 || h[3] > 2) return false;
    ipn_st(p, h[3], 16);
    p->is_compressed = h[2] == 1;
    p->pixel_data_offset = 4 + (h[3] == 0 ? 32 : (h[3] == 1 ? 8 : 0));
    IP_SET(p->compression, p->is_compressed ? "Crack Art RLE" : "none");
    return true;
}

static bool ip_read_atari_spectrum512(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[12];
    int64_t n = ipn_size(dev, base);
    bool spc;
    if (n < 12 || !ip_read(dev, base, h, 12)) return false;
    spc = h[0] == 'S' && h[1] == 'P' && h[2] == 0 && h[3] == 0;
    if (!spc && n != 51104) return false;
    ipn_st(p, 0, 48);
    p->palette_entries = 199U * 48U;
    p->height = 199; /* scan line 0 has no palette */
    p->color_model = XX_IMAGE_COLOR_INDEXED;
    p->is_compressed = spc;
    p->pixel_data_offset = spc ? 12 : 160;
    p->pixel_data_size = spc ? (int64_t)ip_u32be(h + 4) : 31840;
    IP_SET(p->compression, spc ? "Spectrum RLE" : "none");
    IP_SET(p->version, spc ? "SPC" : "SPU");
    IP_SET(p->pixel_format, "4 bitplanes, 48 colours per line");
    return true;
}

static bool ip_read_atari_doodle(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    if (ipn_size(dev, base) != 32000) return false;
    ipn_st(p, 2, 2);
    p->pixel_data_offset = 0;
    p->pixel_data_size = 32000;
    IP_SET(p->compression, "none");
    return true;
}

static bool ip_read_atari_tiny(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[1];
    if (ipn_size(dev, base) < 42 || !ip_read(dev, base, h, 1) || h[0] > 5) return false;
    ipn_st(p, h[0] > 2 ? h[0] - 3U : h[0], 16);
    p->is_compressed = true;
    p->is_animated = h[0] > 2;
    IP_SET(p->compression, "Tiny RLE");
    return true;
}

/* ---- Blizzard BLP --------------------------------------------------------- */

static bool ip_read_blizzard_blp(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[148];
    unsigned ver, comp, enc = 0, abits, k;
    if (!ip_read(dev, base, h, sizeof(h)) || h[0] != 'B' || h[1] != 'L' || h[2] != 'P' || (h[3] != '1' && h[3] != '2'))
        return false;
    ver = (unsigned)(h[3] - '0');
    comp = ip_u32le(h + 4);
    if (comp > 1) return false;
    if (ver == 1) {
        abits = ip_u32le(h + 8);
    } else {
        enc = h[8];
        abits = h[9];
    }
    p->width = ip_u32le(h + 12);
    p->height = ip_u32le(h + 16);
    if (!p->width || !p->height || p->width > 65536 || p->height > 65536) return false;
    p->has_alpha = abits != 0;
    p->is_top_down = true;
    p->frame_count = 1;
    for (k = 0; k < 16; ++k)
        if (ip_u32le(h + (ver == 1 ? 28 : 20) + 64 + 4 * k)) p->mipmap_count = k + 1;
    p->pixel_data_offset = ip_u32le(h + (ver == 1 ? 28 : 20));
    p->pixel_data_size = ip_u32le(h + (ver == 1 ? 28 : 20) + 64);
    IP_SET(p->version, ver == 1 ? "BLP1" : "BLP2");
    if (comp == 0) {
        p->is_compressed = true;
        p->is_lossy = true;
        p->color_model = XX_IMAGE_COLOR_YCBCR;
        IP_SET(p->compression, "JPEG");
    } else if (ver == 2 && enc == 2) {
        unsigned ae = h[10];
        p->is_compressed = true;
        p->is_lossy = true;
        p->color_model = XX_IMAGE_COLOR_COMPRESSED;
        IP_SET(p->compression, "DXT");
        IP_SET(p->pixel_format, abits <= 1 ? "BC1" : (ae == 7 ? "BC3" : "BC2"));
    } else if (ver == 2 && enc == 3) {
        p->color_model = XX_IMAGE_COLOR_RGBA;
        p->bits_per_pixel = 32;
        IP_SET(p->compression, "none");
        IP_SET(p->pixel_format, "BGRA8888");
    } else {
        p->color_model = XX_IMAGE_COLOR_INDEXED;
        p->palette_entries = 256;
        p->bits_per_pixel = 8 + abits;
        IP_SET(p->compression, "none");
        IP_SET(p->pixel_format, "8-bit indexed");
    }
    return true;
}

/* ---- PC Paint / Pictor ---------------------------------------------------- */

static bool ip_read_pcpaint_pictor(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[17];
    unsigned bits, planes;
    if (!ip_read(dev, base, h, 17) || ip_u16le(h) != 0x1234U || h[11] != 0xFF) return false;
    bits = h[10] & 15U;
    planes = (h[10] >> 4) + 1U;
    if ((bits != 1 && bits != 2 && bits != 4 && bits != 8) || bits * planes > 8) return false;
    p->width = ip_u16le(h + 2);
    p->height = ip_u16le(h + 4);
    p->bits_per_pixel = bits * planes;
    p->bits_per_sample = bits;
    p->channels = 1;
    p->color_model = p->bits_per_pixel == 1 ? XX_IMAGE_COLOR_BILEVEL : XX_IMAGE_COLOR_INDEXED;
    p->palette_entries = 1U << p->bits_per_pixel;
    p->is_top_down = false;
    p->frame_count = 1;
    p->is_compressed = true; /* blocks; a block may be stored */
    p->pixel_data_offset = 17 + ip_u16le(h + 15) + 2;
    IP_SET(p->compression, "Pictor RLE");
    IP_SET(p->pixel_format, planes > 1 ? "bit planes" : "packed");
    return p->width && p->height;
}

/* ---- Microsoft Paint ------------------------------------------------------ */

static bool ip_read_ms_paint(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[32];
    unsigned x = 0, i;
    bool v2;
    if (!ip_read(dev, base, h, 32)) return false;
    v2 = h[0] == 'L' && h[1] == 'i' && h[2] == 'n' && h[3] == 'S';
    if (!v2 && !(h[0] == 'D' && h[1] == 'a' && h[2] == 'n' && h[3] == 'M')) return false;
    for (i = 0; i < 32; i += 2) x ^= ip_u16le(h + i);
    if (x) return false;
    p->width = ip_u16le(h + 4);
    p->height = ip_u16le(h + 6);
    p->bits_per_pixel = 1;
    p->bits_per_sample = 1;
    p->channels = 1;
    p->color_model = XX_IMAGE_COLOR_BILEVEL;
    p->is_top_down = true;
    p->frame_count = 1;
    p->is_compressed = v2;
    p->pixel_data_offset = v2 ? 32 + 2 * (int64_t)p->height : 32;
    IP_SET(p->compression, v2 ? "MSP RLE" : "none");
    IP_SET(p->version, v2 ? "2" : "1");
    return p->width && p->height;
}

/* ---- DCX: up to 1023 PCX pages; the first page's header -------------------- */

static bool ip_read_pcx_dcx(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[4 + 4 * 64], pcx[128];
    unsigned k, pages = 0;
    if (!ip_read(dev, base, h, 8) || ip_u32le(h) != 0x3ADE68B1U) return false;
    for (k = 0; k < 1023; ++k) {
        uint8_t o[4];
        if (!ip_read(dev, base + 4 + 4 * (int64_t)k, o, 4)) return false;
        if (!ip_u32le(o)) break;
        ++pages;
    }
    if (!pages || !ip_read(dev, base + ip_u32le(h + 4), pcx, sizeof(pcx)) || pcx[0] != 0x0A) return false;
    p->width = (uint32_t)ip_u16le(pcx + 8) - ip_u16le(pcx + 4) + 1U;
    p->height = (uint32_t)ip_u16le(pcx + 10) - ip_u16le(pcx + 6) + 1U;
    p->bits_per_sample = pcx[3];
    p->channels = pcx[65];
    p->bits_per_pixel = (uint32_t)pcx[3] * pcx[65];
    p->color_model = p->bits_per_pixel == 1 ? XX_IMAGE_COLOR_BILEVEL
                     : pcx[65] >= 3        ? XX_IMAGE_COLOR_RGB
                                           : XX_IMAGE_COLOR_INDEXED;
    if (p->color_model == XX_IMAGE_COLOR_INDEXED) p->palette_entries = p->bits_per_pixel >= 8 ? 256U : 1U << p->bits_per_pixel;
    p->dpi_x = ip_u16le(pcx + 12);
    p->dpi_y = ip_u16le(pcx + 14);
    p->is_compressed = pcx[2] == 1;
    p->is_top_down = true;
    p->frame_count = pages;
    IP_SET(p->compression, pcx[2] == 1 ? "RLE" : "none");
    return p->width && p->height && p->width < 65536 && p->height < 65536;
}

/* ---- Quake II WAL --------------------------------------------------------- */

static bool ip_read_quake_wal(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[100];
    if (!ip_read(dev, base, h, 100)) return false;
    p->width = ip_u32le(h + 32);
    p->height = ip_u32le(h + 36);
    if (!p->width || !p->height || p->width > 65536 || p->height > 65536 || ip_u32le(h + 40) != 100) return false;
    p->bits_per_pixel = 8;
    p->bits_per_sample = 8;
    p->channels = 1;
    p->color_model = XX_IMAGE_COLOR_INDEXED;
    p->palette_entries = 256;
    p->mipmap_count = 4;
    p->is_top_down = true;
    p->frame_count = 1;
    p->pixel_data_offset = 100;
    p->pixel_data_size = (int64_t)p->width * p->height;
    IP_SET(p->compression, "none");
    IP_SET(p->pixel_format, "8-bit indexed (Quake II palette)");
    return true;
}

/* ---- PIL IM ---------------------------------------------------------------- */

static bool ipn_im_key(const char *line, size_t len, const char *key, size_t *at)
{
    size_t k = 0;
    while (key[k]) ++k;
    if (len < k + 1 || xx_rt_memcmp(line, key, k) != 0 || line[k] != ':') return false;
    ++k;
    while (k < len && line[k] == ' ') ++k;
    *at = k;
    return true;
}

static bool ip_read_pil_im(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    char h[512];
    size_t n, at = 0;
    int64_t sz = ipn_size(dev, base);
    bool type = false;
    n = sz < (int64_t)sizeof(h) ? (size_t)sz : sizeof(h);
    if (n < 100 || !ip_read(dev, base, h, n)) return false;
    p->frame_count = 1;
    while (at < n && h[at] != 0 && h[at] != 0x1A) {
        size_t e = at, v;
        while (e < n && h[e] != '\n' && h[e] != '\r') ++e;
        if (ipn_im_key(h + at, e - at, "Image type", &v)) {
            const char *t = h + at + v;
            size_t tl = e - at - v;
            type = true;
            if (tl >= 3 && !xx_rt_memcmp(t, "RGB", 3)) {
                p->color_model = (tl >= 4 && t[3] == 'A') ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
                p->channels = (tl >= 4 && (t[3] == 'A' || t[3] == 'X')) ? 4 : 3;
            } else if (tl >= 4 && !xx_rt_memcmp(t, "CMYK", 4)) {
                p->color_model = XX_IMAGE_COLOR_CMYK;
                p->channels = 4;
            } else if (tl >= 3 && (!xx_rt_memcmp(t, "0 1", 3) || !xx_rt_memcmp(t, "L 1", 3))) {
                p->color_model = XX_IMAGE_COLOR_BILEVEL;
                p->channels = 1;
            } else if (tl >= 2 && !xx_rt_memcmp(t, "LA", 2)) {
                p->color_model = XX_IMAGE_COLOR_GRAY_ALPHA;
                p->channels = 2;
            } else {
                p->color_model = XX_IMAGE_COLOR_GRAY;
                p->channels = 1;
            }
        } else if (ipn_im_key(h + at, e - at, "Image size (x*y)", &v)) {
            size_t i = at + v;
            uint32_t w = 0, hh = 0;
            if (!ip_parse_u32(h, e, &i, &w) || i >= e || (h[i] != '*' && h[i] != ',')) return false;
            ++i;
            if (!ip_parse_u32(h, e, &i, &hh)) return false;
            p->width = w;
            p->height = hh;
        } else if (ipn_im_key(h + at, e - at, "File size (no of images)", &v)) {
            size_t i = at + v;
            uint32_t f = 0;
            if (ip_parse_u32(h, e, &i, &f) && f) p->frame_count = f;
        } else if (ipn_im_key(h + at, e - at, "Lut", &v)) {
            p->palette_entries = 256;
        }
        while (e < n && (h[e] == '\n' || h[e] == '\r')) ++e;
        if (e == at) break;
        at = e;
    }
    if (!type || !p->width || !p->height) return false;
    if (p->palette_entries && p->color_model == XX_IMAGE_COLOR_GRAY) p->color_model = XX_IMAGE_COLOR_INDEXED;
    p->bits_per_sample = p->color_model == XX_IMAGE_COLOR_BILEVEL ? 1 : 8;
    p->bits_per_pixel = p->bits_per_sample * p->channels;
    p->is_top_down = false;
    IP_SET(p->compression, "none");
    return true;
}

/* ---- MacPaint --------------------------------------------------------------- */

static bool ip_read_apple_macpaint(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[128];
    int64_t n = ipn_size(dev, base);
    bool mb;
    if (n < 512 + 720 || !ip_read(dev, base, h, sizeof(h))) return false;
    mb = h[0] == 0 && h[1] >= 1 && h[1] <= 63 && h[65] == 'P' && h[66] == 'N' && h[67] == 'T' && h[68] == 'G';
    if (!mb && (h[0] || h[1] || h[2] || h[3] > 3)) return false;
    p->width = 576;
    p->height = 720;
    p->bits_per_pixel = 1;
    p->bits_per_sample = 1;
    p->channels = 1;
    p->color_model = XX_IMAGE_COLOR_BILEVEL;
    p->is_compressed = true;
    p->is_top_down = true;
    p->frame_count = 1;
    p->pixel_data_offset = mb ? 640 : 512;
    IP_SET(p->compression, "PackBits");
    IP_SET(p->version, mb ? "MacBinary" : "");
    return true;
}

/* ---- Pixar PXR ---------------------------------------------------------------- */

static bool ip_read_pixar_pxr(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[512];
    unsigned c0, c1;
    if (!ip_read(dev, base, h, sizeof(h)) || h[0] != 0x80 || h[1] != 0xE8 || h[2] || h[3]) return false;
    p->height = ip_u16le(h + 416);
    p->width = ip_u16le(h + 418);
    c0 = ip_u16le(h + 424);
    c1 = ip_u16le(h + 426);
    if (c0 == 14 && c1 == 2) { /* the one layout PIL and the codec know: dumped 8-bit RGB */
        p->channels = 3;
        p->bits_per_sample = 8;
        p->bits_per_pixel = 24;
        p->color_model = XX_IMAGE_COLOR_RGB;
        p->pixel_data_size = (int64_t)p->width * p->height * 3;
    }
    p->is_top_down = true;
    p->frame_count = 1;
    p->pixel_data_offset = 1024;
    IP_SET(p->compression, "none");
    return p->width && p->height;
}

/* ---- Kodak Photo CD ------------------------------------------------------------ */

static bool ip_read_kodak_photocd(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[8], o[1];
    if (!ip_read(dev, base + 0x800, h, 8) || xx_rt_memcmp(h, "PCD_IPI", 7) != 0) return false;
    if (!ip_read(dev, base + 0x0E02, o, 1)) return false;
    p->width = 768;
    p->height = 512;
    if ((o[0] & 3) == 1 || (o[0] & 3) == 3) {
        p->width = 512;
        p->height = 768;
    }
    p->bits_per_sample = 8;
    p->bits_per_pixel = 12; /* 4:2:0 */
    p->channels = 3;
    p->color_model = XX_IMAGE_COLOR_YCBCR;
    p->is_top_down = true;
    p->frame_count = 1;
    p->mipmap_count = 3; /* Base/16, Base/4, Base stored plainly; 4Base and 16Base are Huffman deltas */
    p->pixel_data_offset = 0x30000;
    p->pixel_data_size = 768 * 512 * 3 / 2;
    IP_SET(p->compression, "none");
    IP_SET(p->color_space, "PhotoYCC");
    return true;
}

/* ---- libgd GD / GD2 ------------------------------------------------------------ */

static bool ip_read_libgd_gd(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[13];
    if (!ip_read(dev, base, h, 11) || h[0] != 0xFF || (h[1] != 0xFF && h[1] != 0xFE)) return false;
    if ((h[1] == 0xFE) != (h[6] == 1) || h[6] > 1) return false;
    p->width = ip_u16be(h + 2);
    p->height = ip_u16be(h + 4);
    p->is_top_down = true;
    p->frame_count = 1;
    IP_SET(p->compression, "none");
    if (h[6]) {
        p->color_model = XX_IMAGE_COLOR_RGBA;
        p->channels = 4;
        p->bits_per_pixel = 32;
        p->bits_per_sample = 8;
        p->has_alpha = true;
        p->pixel_data_offset = 11;
        IP_SET(p->pixel_format, "ARGB, 7-bit alpha");
    } else {
        if (!ip_read(dev, base, h, 13)) return false;
        p->color_model = XX_IMAGE_COLOR_INDEXED;
        p->channels = 1;
        p->bits_per_pixel = 8;
        p->bits_per_sample = 8;
        p->palette_entries = ip_u16be(h + 7);
        p->has_alpha = ip_u32be(h + 9) != 0xFFFFFFFFU;
        p->pixel_data_offset = 13 + 1024;
        IP_SET(p->pixel_format, "8-bit indexed");
    }
    p->pixel_data_size = (int64_t)p->width * p->height * (h[6] ? 4 : 1);
    IP_SET(p->version, "2.0");
    return p->width && p->height;
}

static bool ip_read_libgd_gd2(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[18];
    unsigned ver, fmt;
    if (!ip_read(dev, base, h, 18) || xx_rt_memcmp(h, "gd2\0", 4) != 0) return false;
    ver = ip_u16be(h + 4);
    fmt = ip_u16be(h + 12);
    if ((ver != 1 && ver != 2) || fmt < 1 || fmt > 4) return false;
    p->width = ip_u16be(h + 6);
    p->height = ip_u16be(h + 8);
    p->is_compressed = fmt == 2 || fmt == 4;
    p->is_top_down = true;
    p->frame_count = 1;
    p->bits_per_sample = 8;
    if (fmt >= 3) {
        p->color_model = XX_IMAGE_COLOR_RGBA;
        p->channels = 4;
        p->bits_per_pixel = 32;
        p->has_alpha = true;
    } else {
        p->color_model = XX_IMAGE_COLOR_INDEXED;
        p->channels = 1;
        p->bits_per_pixel = 8;
        p->palette_entries = 256;
    }
    IP_SET(p->compression, p->is_compressed ? "zlib chunks" : "none");
    IP_SET(p->version, ver == 1 ? "1" : "2");
    return p->width && p->height;
}

/* ---- MPO: the first JPEG's header plus the MP index count ------------------------ */

static bool ip_read_cipa_mpo(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    int64_t at = base + 2, end = base + ipn_size(dev, base);
    uint32_t images = 0;
    uint8_t m[4];
    if (!ip_read_jpeg(dev, base, p)) return false;
    /* walk the first JPEG's markers up to SOS for APP2 "MPF\0" */
    while (at + 4 <= end && ip_read(dev, at, m, 4) && m[0] == 0xFF && m[1] != 0xDA) {
        unsigned len = ip_u16be(m + 2);
        if (len < 2) break;
        if (m[1] == 0xE2 && len >= 16) {
            uint8_t t[24];
            if (ip_read(dev, at + 4, t, sizeof(t)) && xx_rt_memcmp(t, "MPF\0", 4) == 0) {
                bool be = t[4] == 'M';
                uint32_t ifd = be ? ip_u32be(t + 8) : ip_u32le(t + 8);
                uint8_t e[14];
                uint8_t c[2];
                if (ifd < 0x10000 && ip_read(dev, at + 8 + ifd, c, 2)) {
                    unsigned cnt = be ? ip_u16be(c) : ip_u16le(c), i;
                    for (i = 0; i < cnt && i < 64; ++i) {
                        unsigned tag;
                        if (!ip_read(dev, at + 8 + ifd + 2 + 12 * (int64_t)i, e, 12)) break;
                        tag = be ? ip_u16be(e) : ip_u16le(e);
                        if (tag == 0xB001) images = be ? ip_u32be(e + 8) : ip_u32le(e + 8);
                    }
                }
            }
            break;
        }
        at += 2 + len;
    }
    p->frame_count = images ? (images > 64 ? 64 : images) : 1;
    IP_SET(p->version, "MPO");
    return true;
}

/* ---- Pillow FTEX ---------------------------------------------------------------- */

static bool ip_read_pillow_ftex(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[32];
    unsigned fmt;
    if (!ip_read(dev, base, h, 32) || xx_rt_memcmp(h, "FTEX", 4) != 0) return false;
    p->width = ip_u32le(h + 8);
    p->height = ip_u32le(h + 12);
    p->mipmap_count = ip_u32le(h + 16);
    fmt = ip_u32le(h + 24);
    if (fmt > 1 || !p->width || !p->height) return false;
    p->is_top_down = true;
    p->frame_count = 1;
    p->pixel_data_offset = (int64_t)ip_u32le(h + 28) + 4;
    if (fmt == 1) {
        p->color_model = XX_IMAGE_COLOR_COMPRESSED;
        p->is_compressed = true;
        p->is_lossy = true;
        IP_SET(p->compression, "DXT1");
        IP_SET(p->pixel_format, "BC1");
    } else {
        p->color_model = XX_IMAGE_COLOR_RGB;
        p->channels = 3;
        p->bits_per_pixel = 24;
        p->bits_per_sample = 8;
        IP_SET(p->compression, "none");
        IP_SET(p->pixel_format, "RGB888");
    }
    return true;
}

/* ---- IFF DEEP / RGBN / RGB8 ------------------------------------------------------- */

static bool ipn_iff_chunk(xx_io_device *dev, int64_t base, const char *form, const char *id, uint8_t *buf, size_t want,
                          uint32_t *len)
{
    uint8_t h[12];
    int64_t at = base + 12, end;
    if (!ip_read(dev, base, h, 12) || xx_rt_memcmp(h, "FORM", 4) != 0 || xx_rt_memcmp(h + 8, form, 4) != 0) return false;
    end = base + 8 + (int64_t)ip_u32be(h + 4);
    while (at + 8 <= end) {
        uint8_t c[8];
        uint32_t l;
        if (!ip_read(dev, at, c, 8)) return false;
        l = ip_u32be(c + 4);
        if (!xx_rt_memcmp(c, id, 4)) {
            *len = l;
            return l >= want && ip_read(dev, at + 8, buf, want);
        }
        at += 8 + (int64_t)l + (l & 1U);
    }
    return false;
}

static bool ip_read_iff_deep(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t g[8], e[4 + 4 * 8];
    uint32_t len, n, i;
    if (!ipn_iff_chunk(dev, base, "DEEP", "DGBL", g, 8, &len)) return false;
    p->width = ip_u16be(g);
    p->height = ip_u16be(g + 2);
    if (!ipn_iff_chunk(dev, base, "DEEP", "DPEL", e, 4, &len)) return false;
    n = ip_u32be(e);
    if (n < 1 || n > 8 || len < 4 + 4 * n || !ipn_iff_chunk(dev, base, "DEEP", "DPEL", e, 4 + 4 * n, &len)) return false;
    p->channels = n;
    for (i = 0; i < n; ++i) {
        p->bits_per_pixel += ip_u16be(e + 4 + 4 * i + 2);
        if (ip_u16be(e + 4 + 4 * i) == 4) p->has_alpha = true;
    }
    p->bits_per_sample = ip_u16be(e + 6);
    p->color_model = p->has_alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
    p->is_compressed = ip_u16be(g + 4) != 0;
    p->is_top_down = true;
    p->frame_count = 1;
    switch (ip_u16be(g + 4)) {
    case 0: IP_SET(p->compression, "none"); break;
    case 1: IP_SET(p->compression, "RLE"); break;
    case 5: IP_SET(p->compression, "TVDC"); break;
    default: IP_SET(p->compression, "other"); break;
    }
    return p->width && p->height;
}

static bool ipn_rgbn(xx_io_device *dev, int64_t base, xx_image_props *p, bool rgb8)
{
    uint8_t b[20];
    uint32_t len;
    if (!ipn_iff_chunk(dev, base, rgb8 ? "RGB8" : "RGBN", "BMHD", b, 20, &len)) return false;
    p->width = ip_u16be(b);
    p->height = ip_u16be(b + 2);
    p->channels = 3;
    p->bits_per_sample = rgb8 ? 8 : 4;
    p->bits_per_pixel = rgb8 ? 25 : 13; /* colour plus the genlock bit */
    p->color_model = XX_IMAGE_COLOR_RGB;
    p->is_compressed = true;
    p->is_top_down = true;
    p->frame_count = 1;
    IP_SET(p->compression, b[10] == 4 ? "Impulse RLE" : "other");
    return p->width && p->height;
}

static bool ip_read_iff_rgbn(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    return ipn_rgbn(dev, base, p, false);
}

static bool ip_read_iff_rgb8(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    return ipn_rgbn(dev, base, p, true);
}

/* ---- JPEG-LS (SOF55) ----------------------------------------------------------- */

static bool ip_read_jpeg_ls(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    int64_t at = base + 2, end = base + ipn_size(dev, base);
    uint8_t m[4];
    if (!ip_read(dev, base, m, 2) || m[0] != 0xFF || m[1] != 0xD8) return false;
    while (at + 4 <= end && ip_read(dev, at, m, 4) && m[0] == 0xFF) {
        unsigned len = ip_u16be(m + 2);
        if (m[1] == 0xF7) {
            uint8_t s[6];
            if (!ip_read(dev, at + 4, s, 6)) return false;
            p->bits_per_sample = s[0];
            p->height = ip_u16be(s + 1);
            p->width = ip_u16be(s + 3);
            p->channels = s[5];
            p->bits_per_pixel = (uint32_t)s[0] * s[5];
            p->color_model = s[5] == 1 ? XX_IMAGE_COLOR_GRAY : (s[5] == 3 ? XX_IMAGE_COLOR_RGB : XX_IMAGE_COLOR_MULTI);
            p->is_compressed = true;
            p->is_top_down = true;
            p->frame_count = 1;
            IP_SET(p->compression, "JPEG-LS");
            return p->width && p->height && s[0] >= 2 && s[0] <= 16 && s[5] >= 1;
        }
        if (m[1] == 0xDA || len < 2) return false;
        at += 2 + len;
    }
    return false;
}

/* ---- FITS ------------------------------------------------------------------------- */

static bool ipn_fits_int(const char *c, const char *key, long *v)
{
    size_t k = 0, i = 10;
    long s = 1, r = 0;
    bool any = false;
    while (key[k]) ++k;
    if (xx_rt_memcmp(c, key, k) != 0) return false;
    for (; k < 8; ++k)
        if (c[k] != ' ') return false;
    if (c[8] != '=') return false;
    while (i < 80 && c[i] == ' ') ++i;
    if (i < 80 && (c[i] == '-' || c[i] == '+')) s = c[i++] == '-' ? -1 : 1;
    while (i < 80 && c[i] >= '0' && c[i] <= '9' && r < 100000000L) r = r * 10 + (c[i++] - '0'), any = true;
    *v = s * r;
    return any;
}

static bool ip_read_fits(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    char c[80];
    long bitpix = 0, naxis = -1, ax[4] = {0, 0, 0, 0}, v;
    unsigned i;
    if (!ip_read(dev, base, c, 80) || xx_rt_memcmp(c, "SIMPLE  =", 9) != 0) return false;
    for (i = 1; i < 36 * 10; ++i) {
        if (!ip_read(dev, base + 80 * (int64_t)i, c, 80)) return false;
        if (!xx_rt_memcmp(c, "END     ", 8)) break;
        if (ipn_fits_int(c, "BITPIX", &v)) bitpix = v;
        else if (ipn_fits_int(c, "NAXIS", &v)) naxis = v;
        else if (ipn_fits_int(c, "NAXIS1", &v)) ax[0] = v;
        else if (ipn_fits_int(c, "NAXIS2", &v)) ax[1] = v;
        else if (ipn_fits_int(c, "NAXIS3", &v)) ax[2] = v;
    }
    if (bitpix != 8 && bitpix != 16 && bitpix != 32 && bitpix != 64 && bitpix != -32 && bitpix != -64) return false;
    if (naxis < 0 || naxis > 999) return false;
    if (naxis == 0) {
        /* tile-compressed image in the first extension: ZBITPIX / ZNAXISn */
        int64_t ext = (80 * (int64_t)(i + 1) + 2879) / 2880 * 2880;
        unsigned j;
        if (!ip_read(dev, base + ext, c, 80) || xx_rt_memcmp(c, "XTENSION=", 9) != 0) return false;
        for (j = 1; j < 36 * 10; ++j) {
            if (!ip_read(dev, base + ext + 80 * (int64_t)j, c, 80)) return false;
            if (!xx_rt_memcmp(c, "END     ", 8)) break;
            if (ipn_fits_int(c, "ZBITPIX", &v)) bitpix = v;
            else if (ipn_fits_int(c, "ZNAXIS", &v)) naxis = v;
            else if (ipn_fits_int(c, "ZNAXIS1", &v)) ax[0] = v;
            else if (ipn_fits_int(c, "ZNAXIS2", &v)) ax[1] = v;
        }
        if (naxis <= 0 || naxis > 999 || !ax[0]) return false;
        p->is_compressed = true;
        IP_SET(p->compression, "tiled");
    }
    p->width = naxis >= 1 && ax[0] > 0 ? (uint32_t)ax[0] : 0;
    p->height = naxis >= 2 && ax[1] > 0 ? (uint32_t)ax[1] : (naxis == 1 ? 1U : 0U);
    p->bits_per_sample = (uint32_t)(bitpix < 0 ? -bitpix : bitpix);
    p->bits_per_pixel = p->bits_per_sample;
    p->channels = 1;
    p->color_model = bitpix < 0 ? XX_IMAGE_COLOR_HDR : XX_IMAGE_COLOR_GRAY;
    if (naxis >= 3 && ax[2] == 3) {
        p->channels = 3;
        p->color_model = XX_IMAGE_COLOR_RGB;
    } else if (naxis >= 3 && ax[2] > 1) {
        p->frame_count = (uint32_t)ax[2];
    }
    if (!p->frame_count) p->frame_count = 1;
    p->is_top_down = false;
    p->pixel_data_offset = (80 * (int64_t)(i + 1) + 2879) / 2880 * 2880;
    if (!p->is_compressed) IP_SET(p->compression, "none");
    IP_SET(p->pixel_format, bitpix == -32 ? "float32 BE" : bitpix == -64 ? "float64 BE" : "integer BE");
    return true;
}

/* ---- SPIDER ------------------------------------------------------------------------ */

static float ipn_f32(const uint8_t *b, bool be)
{
    uint32_t u = be ? ip_u32be(b) : ip_u32le(b);
    float f;
    xx_rt_memcpy(&f, &u, 4);
    return f;
}

static bool ip_read_microscopy_spider(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[108];
    int e;
    if (!ip_read(dev, base, h, sizeof(h))) return false;
    for (e = 0; e < 2; ++e) {
        bool be = e == 0;
        float nslice = ipn_f32(h, be), nrow = ipn_f32(h + 4, be), iform = ipn_f32(h + 16, be);
        float nsam = ipn_f32(h + 44, be), labrec = ipn_f32(h + 48, be), labbyt = ipn_f32(h + 84, be);
        float lenbyt = ipn_f32(h + 88, be), istack = ipn_f32(h + 92, be), maxim = ipn_f32(h + 100, be);
        if (!(nrow >= 1 && nrow < 100000 && nsam >= 1 && nsam < 100000 && labrec >= 1 && labrec < 100000)) continue;
        if (!(iform == 1 || iform == 3 || iform == -11 || iform == -12 || iform == -21 || iform == -22)) continue;
        if (labbyt != labrec * lenbyt) continue;
        p->width = (uint32_t)nsam;
        p->height = (uint32_t)nrow;
        p->depth = nslice > 1 && nslice < 100000 ? (uint32_t)nslice : 0;
        p->frame_count = istack > 0 && maxim >= 1 && maxim < 100000 ? (uint32_t)maxim : 1;
        p->bits_per_sample = 32;
        p->bits_per_pixel = 32;
        p->channels = 1;
        p->color_model = XX_IMAGE_COLOR_HDR;
        p->is_top_down = true;
        p->pixel_data_offset = (int64_t)labbyt;
        IP_SET(p->compression, "none");
        IP_SET(p->pixel_format, be ? "float32 BE" : "float32 LE");
        return true;
    }
    return false;
}

/* ---- Autodesk FLI / FLC ------------------------------------------------------------- */

static bool ip_read_autodesk_flic(xx_io_device *dev, int64_t base, xx_image_props *p)
{
    uint8_t h[16];
    unsigned magic;
    if (!ip_read(dev, base, h, 16)) return false;
    magic = ip_u16le(h + 4);
    if (magic != 0xAF11U && magic != 0xAF12U && magic != 0xAF44U && magic != 0xAF30U && magic != 0xAF31U) return false;
    p->frame_count = ip_u16le(h + 6);
    p->width = ip_u16le(h + 8);
    p->height = ip_u16le(h + 10);
    if (!p->width || !p->height) {
        p->width = 320;
        p->height = 200;
    }
    p->bits_per_pixel = ip_u16le(h + 12) ? ip_u16le(h + 12) : 8;
    p->bits_per_sample = p->bits_per_pixel == 8 ? 8 : 5;
    p->channels = p->bits_per_pixel == 8 ? 1 : 3;
    p->color_model = p->bits_per_pixel == 8 ? XX_IMAGE_COLOR_INDEXED : XX_IMAGE_COLOR_RGB;
    if (p->bits_per_pixel == 8) p->palette_entries = 256;
    p->is_animated = true;
    p->is_compressed = true;
    p->is_top_down = true;
    IP_SET(p->compression, "FLI delta");
    IP_SET(p->version, magic == 0xAF11U ? "FLI" : "FLC");
    return true;
}
