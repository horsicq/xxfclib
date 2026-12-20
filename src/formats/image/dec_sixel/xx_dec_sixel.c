/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Primary reference: https://vt100.net/docs/vt3xx-gp/chapter14.html
 * DEC SIXEL RGB subset: complete DCS/ST framing, declared bounded raster, checked RGB color registers/repeats/carriage returns/newlines and pixel extents. Original
 * descriptor/color program plus RGB raster exported using literal declared dimensions and black opaque background for unpainted pixels; no aspect-ratio resampling.
 * Transparent backgrounds, HLS, animation and other terminal controls declined. Bounded32MiB input,4096 components and bounded work.
 * Every other SIXEL file (8-bit DCS/ST, P2 transparency, HLS registers, no raster attributes, wrapped lines, several
 * images) is validated by sixel_general: complete DCS ... ST framing and the full sixel command grammar with bounded
 * numbers; those files export each DCS sequence as one member (no raster).
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/image/dec_sixel/xx_dec_sixel.h"
#include "../../common/xx_component_binary.h"

static bool scene_bitmap_parse(Abstractformat *, pm_stream *, const uint8_t *, uint64_t, xx_pd_struct *);
static bool scene_bitmap_quick(Abstractformat *, uint64_t);
XX_COMPONENT_CHUNKED_READ_DRIVER(scene_bitmap, 33554432, if (ok) s->size = available;)
static bool scene_bitmap_quick(Abstractformat *f, uint64_t n)
{
    uint8_t b[2];
    return n >= 8 && pm_read(f, 0, b, 2) && ((b[0] == 27 && b[1] == 'P') || (b[0] == 0x90 && ((b[1] >= '0' && b[1] <= '9') || b[1] == ';' || b[1] == 'q')));
}
static bool scene_bitmap_six_num(const uint8_t *b, uint64_t *p, uint64_t n, uint32_t *value)
{
    uint32_t v = 0;
    uint64_t start = *p;
    while (*p < n && b[*p] >= '0' && b[*p] <= '9') {
        unsigned d = b[(*p)++] - '0';
        if (v > (1000000U - d) / 10) return false;
        v = v * 10 + d;
    }
    if (*p == start) return false;
    *value = v;
    return true;
}
static bool scene_bitmap_parse_rgb(Abstractformat *f, pm_stream *s, const uint8_t *b, uint64_t n, xx_pd_struct *pd)
{
    uint64_t p = 2, header = 0, x = 0, y = 0, paint = 0, z;
    uint32_t width = 0, height = 0, values[4], color = 0;
    uint8_t palette[256][3], defined[256], *pixels = NULL;
    bool ok = false;
    unsigned i, params = 0;
    xx_mem_zero(defined, sizeof(defined));
    if (n < 12 || b[0] != 27 || b[1] != 'P' || b[n - 2] != 27 || b[n - 1] != '\\') return false;
    while (p < n - 2 && b[p] != 'q') {
        uint32_t v;
        if (params >= 3 || !scene_bitmap_six_num(b, &p, n - 2, &v) || v > 9 || (params == 1 && v == 1)) return false;
        ++params;
        if (p < n - 2 && b[p] == ';') ++p;
        else if (p < n - 2 && b[p] != 'q') return false;
    }
    if (p >= n - 2 || b[p++] != 'q' || p >= n - 2 || b[p++] != '"') return false;
    for (i = 0; i < 4; ++i) {
        if (!scene_bitmap_six_num(b, &p, n - 2, &values[i]) || (i < 3 && (p == n - 2 || b[p++] != ';'))) return false;
    }
    width = values[2];
    height = values[3];
    if (!values[0] || !values[1] || values[0] > 100 || values[1] > 100 || !width || !height || width > 8192 || height > 8192 || (uint64_t)width * height > 8388608)
        return false;
    header = p;
    z = (uint64_t)width * height * 3;
    pixels = (uint8_t *)xx_mem_alloc((size_t)z);
    if (!pixels) return false;
    xx_mem_zero(pixels, (size_t)z);
    while (p < n - 2) {
        uint8_t c = b[p++];
        if (xx_component_parser_stopped(pd)) goto done;
        if (c == '#') {
            if (!scene_bitmap_six_num(b, &p, n - 2, &color) || color > 255) goto done;
            if (p < n - 2 && b[p] == ';') {
                uint32_t mode;
                ++p;
                if (!scene_bitmap_six_num(b, &p, n - 2, &mode) || mode != 2) goto done;
                for (i = 0; i < 3; ++i) {
                    if (p == n - 2 || b[p++] != ';' || !scene_bitmap_six_num(b, &p, n - 2, &values[i]) || values[i] > 100) goto done;
                    palette[color][i] = (uint8_t)((values[i] * 255 + 50) / 100);
                }
                defined[color] = 1;
            }
        } else if (c == '$') x = 0;
        else if (c == '-') {
            if (y + 6 >= height) goto done;
            y += 6;
            x = 0;
        } else {
            uint32_t repeat = 1;
            unsigned mask, k;
            if (c == '!') {
                if (!scene_bitmap_six_num(b, &p, n - 2, &repeat) || !repeat || p == n - 2) goto done;
                c = b[p++];
            }
            if (c < '?' || c > '~' || !defined[color] || repeat > width - x || (paint += (uint64_t)repeat * 6) > 67108864) goto done;
            mask = c - '?';
            for (k = 0; k < 6; ++k)
                if (mask & (1U << k)) {
                    uint32_t j;
                    if (y + k >= height) goto done;
                    for (j = 0; j < repeat; ++j) {
                        uint64_t at = ((y + k) * width + x + j) * 3;
                        xx_mem_copy(pixels + at, palette[color], 3);
                    }
                }
            x += repeat;
        }
    }
    if (!paint || p != n - 2 || !component_emit(f, s, "descriptor.six", 0, header, n) || !component_emit(f, s, "raster-program.six", header, n - 2 - header, n) ||
        !component_emit(f, s, "terminator.six", n - 2, 2, n) || !component_publish_memory_keep_on_failure(f, s, "raster.rgb", pixels, z)) {
        goto done;
    }
    pixels = NULL;
    ok = true;
done:
    if (pixels) xx_mem_free(pixels);
    return ok;
}

/* General SIXEL grammar (see the file comment). */
#define SIXEL_GEN_IMAGES 4000U
static bool sixel_gen_space(uint8_t c)
{
    return c == 32 || c == 9 || c == 10 || c == 13;
}
/* Optional ";"-separated numbers after a command; at most max of them. */
static bool sixel_gen_numbers(const uint8_t *b, uint64_t *p, uint64_t n, uint32_t *v, unsigned max, unsigned *count)
{
    unsigned k = 0;
    for (;;) {
        if (*p < n && b[*p] >= '0' && b[*p] <= '9') {
            if (k >= max || !scene_bitmap_six_num(b, p, n, &v[k])) return false;
        } else if (k < max) v[k] = 0;
        ++k;
        if (*p < n && b[*p] == ';') {
            ++*p;
            continue;
        }
        break;
    }
    *count = k;
    return k <= max;
}
static bool sixel_gen_image(const uint8_t *b, uint64_t n, uint64_t *pp, xx_pd_struct *pd)
{
    uint64_t p = *pp, data = 0, x = 0, bands = 0;
    uint32_t v[5];
    unsigned count, params = 0;
    if (p + 1 < n && b[p] == 27 && b[p + 1] == 'P') p += 2;
    else if (p < n && b[p] == 0x90) ++p;
    else return false;
    while (p < n && b[p] != 'q') {
        if (!((b[p] >= '0' && b[p] <= '9') || b[p] == ';') || ++params > 32) return false;
        ++p;
    }
    if (p >= n) return false;
    ++p;
    while (p < n) {
        uint8_t c = b[p++];
        if (xx_component_parser_stopped(pd)) return false;
        if (c == 27) {
            if (p >= n || b[p] != '\\') return false;
            ++p;
            break;
        }
        if (c == 0x9C) break;
        if (sixel_gen_space(c)) continue;
        if (c == '"') {
            if (!sixel_gen_numbers(b, &p, n, v, 4, &count)) return false;
        } else if (c == '#') {
            if (!sixel_gen_numbers(b, &p, n, v, 5, &count) || v[0] > 65535 || (count != 1 && count != 5)) return false;
            if (count == 5 && !((v[1] == 1 && v[2] <= 360 && v[3] <= 100 && v[4] <= 100) || (v[1] == 2 && v[2] <= 100 && v[3] <= 100 && v[4] <= 100)))
                return false;
        } else if (c == '$') x = 0;
        else if (c == '-') {
            x = 0;
            if (++bands > 65536) return false;
        } else {
            uint32_t repeat = 1;
            if (c == '!') {
                if (!scene_bitmap_six_num(b, &p, n, &repeat) || p >= n) return false;
                if (!repeat) repeat = 1;
                c = b[p++];
            }
            if (c < '?' || c > '~') return false;
            x += repeat;
            if (x > 65536) return false;
            ++data;
        }
    }
    if (!data || p > n || (b[p - 1] != '\\' && b[p - 1] != 0x9C)) return false;
    *pp = p;
    return true;
}
static bool sixel_general(Abstractformat *f, pm_stream *s, const uint8_t *b, uint64_t n, xx_pd_struct *pd)
{
    uint64_t p = 0;
    unsigned images = 0;
    char label[40];
    while (p < n) {
        uint64_t start = p;
        if (images >= SIXEL_GEN_IMAGES || !sixel_gen_image(b, n, &p, pd)) return false;
        xx_rt_snprintf(label, sizeof(label), "image-%u.six", images);
        if (!component_emit(f, s, label, start, p - start, n)) return false;
        ++images;
        while (p < n && sixel_gen_space(b[p])) ++p;
    }
    return images > 0;
}
static bool scene_bitmap_parse(Abstractformat *f, pm_stream *s, const uint8_t *b, uint64_t n, xx_pd_struct *pd)
{
    if (n >= 12 && b[0] == 27 && scene_bitmap_parse_rgb(f, s, b, n, pd)) return true;
    return !s->count && !xx_component_parser_stopped(pd) && sixel_general(f, s, b, n, pd);
}

void xx_dec_sixel_init(xx_dec_sixel *r, xx_io_device *d, int64_t at)
XX_PAYLOAD_INIT_BODY(r, d, at, XX_FILE_TYPE_DEC_SIXEL, "six")
xx_dec_sixel *xx_dec_sixel_create(xx_io_device *d, int64_t at)
XX_ARCHIVE_CREATE_BODY(xx_dec_sixel, r, xx_dec_sixel_init, d, at)
void xx_dec_sixel_destroy(xx_dec_sixel *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_dec_sixel_free(xx_dec_sixel *r)
{
    if (r) {
        xx_dec_sixel_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_dec_sixel_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_dec_sixel_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
