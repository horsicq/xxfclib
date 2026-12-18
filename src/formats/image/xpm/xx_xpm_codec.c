/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * X11 Pixmap (XPM3) codec.
 * Load: XPM3 C source format, "w h ncolors cpp [x y]" values string, color table
 * with c / g / m keys, color names (None, transparent, black, white, red, green,
 * blue, gray/grey, yellow, cyan, magenta) and #RGB, #RRGGBB, #RRRRGGGGBBBB hex colors.
 * Save: XPM3 with xx_image_quantize (<= 256 colours), 1 or 2 characters per pixel,
 * None for pixels with alpha < 128.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct xpm_color {
    char sym[64];
    uint32_t rgba;
} xpm_color;

typedef struct xpm_named_color {
    const char *name;
    uint32_t rgba;
} xpm_named_color;

static int xpm_probe(const uint8_t *d, size_t n)
{
    size_t limit = n < 256 ? n : 256;
    if (n < 16) return 0;
    for (size_t i = 0; i + 9 <= limit; ++i) {
        if (memcmp(d + i, "/* XPM */", 9) == 0) return 90;
    }
    for (size_t i = 0; i + 11 <= limit; ++i) {
        if (memcmp(d + i, "static char", 11) == 0) {
            for (size_t j = i + 11; j + 3 <= limit; ++j) {
                if (memcmp(d + j, "xpm", 3) == 0 || memcmp(d + j, "XPM", 3) == 0) return 60;
            }
        }
    }
    return 0;
}

static bool xpm_next_string(const uint8_t *d, size_t n, size_t *p, const char **str_out, size_t *len_out)
{
    while (*p < n) {
        uint8_t c = d[*p];
        if (c == '/' && *p + 1 < n && d[*p + 1] == '*') {
            *p += 2;
            while (*p + 1 < n && !(d[*p] == '*' && d[*p + 1] == '/')) (*p)++;
            if (*p + 1 < n) {
                *p += 2;
            } else {
                *p = n;
                return false;
            }
        } else if (c == '/' && *p + 1 < n && d[*p + 1] == '/') {
            *p += 2;
            while (*p < n && d[*p] != '\n' && d[*p] != '\r') (*p)++;
        } else if (c == '"') {
            size_t start;
            (*p)++;
            start = *p;
            while (*p < n && d[*p] != '"') {
                if (d[*p] == '\\' && *p + 1 < n) *p += 2;
                else (*p)++;
            }
            *str_out = (const char *)(d + start);
            *len_out = *p - start;
            if (*p < n && d[*p] == '"') (*p)++;
            return true;
        } else {
            (*p)++;
        }
    }
    return false;
}

static uint8_t xpm_hex_val(char c)
{
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    return 0;
}

static int xpm_color_qsort_cmp(const void *a, const void *b)
{
    return strcmp(((const xpm_color *)a)->sym, ((const xpm_color *)b)->sym);
}

static bool xpm_parse_color(const char *val, size_t len, uint32_t *rgba_out)
{
    /* Canonical X11 rgb.txt color names (lowercase, whitespace stripped), sorted lexicographically */
    static const xpm_named_color x11_colors[] = {
        { "aliceblue",            0xF0F8FFFF },
        { "antiquewhite",         0xFAEBD7FF },
        { "aqua",                 0x00FFFFFF },
        { "aquamarine",           0x7FFFD4FF },
        { "azure",                0xF0FFFFFF },
        { "beige",                0xF5F5DCFF },
        { "bisque",               0xFFE4C4FF },
        { "black",                0x000000FF },
        { "blanchedalmond",       0xFFEBCDFF },
        { "blue",                 0x0000FFFF },
        { "blueviolet",           0x8A2BE2FF },
        { "brown",                0xA52A2AFF },
        { "burlywood",            0xDEB887FF },
        { "cadetblue",            0x5F9EA0FF },
        { "chartreuse",           0x7FFF00FF },
        { "chocolate",            0xD2691EFF },
        { "coral",                0xFF7F50FF },
        { "cornflowerblue",       0x6495EDFF },
        { "cornsilk",             0xFFF8DCFF },
        { "crimson",              0xDC143CFF },
        { "cyan",                 0x00FFFFFF },
        { "darkblue",             0x00008BFF },
        { "darkcyan",             0x008B8BFF },
        { "darkgoldenrod",        0xB8860BFF },
        { "darkgray",             0xA9A9A9FF },
        { "darkgreen",            0x006400FF },
        { "darkgrey",             0xA9A9A9FF },
        { "darkkhaki",            0xBDB76BFF },
        { "darkmagenta",          0x8B008BFF },
        { "darkolivegreen",       0x556B2FFF },
        { "darkorange",           0xFF8C00FF },
        { "darkorchid",           0x9932CCFF },
        { "darkred",              0x8B0000FF },
        { "darksalmon",           0xE9967AFF },
        { "darkseagreen",         0x8FBC8FFF },
        { "darkslateblue",        0x483D8BFF },
        { "darkslategray",        0x2F4F4FFF },
        { "darkslategrey",        0x2F4F4FFF },
        { "darkturquoise",        0x00CED1FF },
        { "darkviolet",           0x9400D3FF },
        { "deeppink",             0xFF1493FF },
        { "deepskyblue",          0x00BFFFFF },
        { "dimgray",              0x696969FF },
        { "dimgrey",              0x696969FF },
        { "dodgerblue",           0x1E90FFFF },
        { "firebrick",            0xB22222FF },
        { "floralwhite",          0xFFFAF0FF },
        { "forestgreen",          0x228B22FF },
        { "fuchsia",              0xFF00FFFF },
        { "gainsboro",            0xDCDCDCFF },
        { "ghostwhite",           0xF8F8FFFF },
        { "gold",                 0xFFD700FF },
        { "goldenrod",            0xDAA520FF },
        { "gray",                 0xBEBEBEFF },
        { "green",                0x00FF00FF },
        { "greenyellow",          0xADFF2FFF },
        { "grey",                 0xBEBEBEFF },
        { "honeydew",             0xF0FFF0FF },
        { "hotpink",              0xFF69B4FF },
        { "indianred",            0xCD5C5CFF },
        { "indigo",               0x4B0082FF },
        { "ivory",                0xFFFFF0FF },
        { "khaki",                0xF0E68CFF },
        { "lavender",             0xE6E6FAFF },
        { "lavenderblush",        0xFFF0F5FF },
        { "lawngreen",            0x7CFC00FF },
        { "lemonchiffon",         0xFFFACDFF },
        { "lightblue",            0xADD8E6FF },
        { "lightcoral",           0xF08080FF },
        { "lightcyan",            0xE0FFFFFF },
        { "lightgoldenrod",       0xEEDD82FF },
        { "lightgoldenrodyellow", 0xFAFAD2FF },
        { "lightgray",            0xD3D3D3FF },
        { "lightgreen",           0x90EE90FF },
        { "lightgrey",            0xD3D3D3FF },
        { "lightpink",            0xFFB6C1FF },
        { "lightsalmon",          0xFFA07AFF },
        { "lightseagreen",        0x20B2AAFF },
        { "lightskyblue",         0x87CEFAFF },
        { "lightslateblue",       0x8470FFFF },
        { "lightslategray",       0x778899FF },
        { "lightslategrey",       0x778899FF },
        { "lightsteelblue",       0xB0C4DEFF },
        { "lightyellow",          0xFFFFE0FF },
        { "lime",                 0x00FF00FF },
        { "limegreen",            0x32CD32FF },
        { "linen",                0xFAF0E6FF },
        { "magenta",              0xFF00FFFF },
        { "maroon",               0xB03060FF },
        { "mediumaquamarine",     0x66CDAAFF },
        { "mediumblue",           0x0000CDFF },
        { "mediumorchid",         0xBA55D3FF },
        { "mediumpurple",         0x9370DBFF },
        { "mediumseagreen",       0x3CB371FF },
        { "mediumslateblue",      0x7B68EEFF },
        { "mediumspringgreen",    0x00FA9AFF },
        { "mediumturquoise",      0x48D1CCFF },
        { "mediumvioletred",      0xC71585FF },
        { "midnightblue",         0x191970FF },
        { "mintcream",            0xF5FFFAFF },
        { "mistyrose",            0xFFE4E1FF },
        { "moccasin",             0xFFE4B5FF },
        { "navajowhite",          0xFFDEADFF },
        { "navy",                 0x000080FF },
        { "navyblue",             0x000080FF },
        { "none",                 0x00000000 },
        { "oldlace",              0xFDF5E6FF },
        { "olive",                0x808000FF },
        { "olivedrab",            0x6B8E23FF },
        { "orange",               0xFFA500FF },
        { "orangered",            0xFF4500FF },
        { "orchid",               0xDA70D6FF },
        { "palegoldenrod",        0xEEE8AAFF },
        { "palegreen",            0x98FB98FF },
        { "paleturquoise",        0xAFEEEEFF },
        { "palevioletred",        0xDB7093FF },
        { "papayawhip",           0xFFEFD5FF },
        { "peachpuff",            0xFFDAB9FF },
        { "peru",                 0xCD853FFF },
        { "pink",                 0xFFC0CBFF },
        { "plum",                 0xDDA0DDFF },
        { "powderblue",           0xB0E0E6FF },
        { "purple",               0xA020F0FF },
        { "rebeccapurple",        0x663399FF },
        { "red",                  0xFF0000FF },
        { "rosybrown",            0xBC8F8FFF },
        { "royalblue",            0x4169E1FF },
        { "saddlebrown",          0x8B4513FF },
        { "salmon",               0xFA8072FF },
        { "sandybrown",           0xF4A460FF },
        { "seagreen",             0x2E8B57FF },
        { "seashell",             0xFFF5EEFF },
        { "sienna",               0xA0522DFF },
        { "silver",               0xC0C0C0FF },
        { "skyblue",              0x87CEEBFF },
        { "slateblue",            0x6A5ACDFF },
        { "slategray",            0x708090FF },
        { "slategrey",            0x708090FF },
        { "snow",                 0xFFFAFAFF },
        { "springgreen",          0x00FF7FFF },
        { "steelblue",            0x4682B4FF },
        { "tan",                  0xD2B48CFF },
        { "teal",                 0x008080FF },
        { "thistle",              0xD8BFD8FF },
        { "tomato",               0xFF6347FF },
        { "transparent",          0x00000000 },
        { "turquoise",            0x40E0D0FF },
        { "violet",               0xEE82EEFF },
        { "violetred",            0xD02090FF },
        { "wheat",                0xF5DEB3FF },
        { "white",                0xFFFFFFFF },
        { "whitesmoke",           0xF5F5F5FF },
        { "yellow",               0xFFFF00FF },
        { "yellowgreen",          0x9ACD32FF },
    };
    char buf[64];
    size_t k = 0;
    for (size_t i = 0; i < len && k + 1 < sizeof(buf); ++i) {
        if (!isspace((unsigned char)val[i])) {
            buf[k++] = (char)tolower((unsigned char)val[i]);
        }
    }
    buf[k] = '\0';

    if (k == 0) return false;

    /* Dynamic gray0..gray100 / grey0..grey100 */
    if ((strncmp(buf, "gray", 4) == 0 || strncmp(buf, "grey", 4) == 0) &&
        isdigit((unsigned char)buf[4])) {
        const char *num = buf + 4;
        uint32_t pct = 0;
        bool ok = true;
        while (*num) {
            if (!isdigit((unsigned char)*num)) {
                ok = false;
                break;
            }
            pct = pct * 10U + (uint32_t)(*num - '0');
            if (pct > 100U) {
                ok = false;
                break;
            }
            num++;
        }
        if (ok) {
            uint8_t v = (uint8_t)((pct * 255U + 50U) / 100U);
            *rgba_out = ((uint32_t)v << 24) | ((uint32_t)v << 16) | ((uint32_t)v << 8) | 0xFFU;
            return true;
        }
    }

    if (buf[0] == '#') {
        size_t hex_len = strlen(buf + 1);
        const char *h = buf + 1;
        if (hex_len == 3) {
            uint8_t r = (uint8_t)(xpm_hex_val(h[0]) * 17);
            uint8_t g = (uint8_t)(xpm_hex_val(h[1]) * 17);
            uint8_t b = (uint8_t)(xpm_hex_val(h[2]) * 17);
            *rgba_out = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | 0xFF;
            return true;
        } else if (hex_len == 6) {
            uint8_t r = (uint8_t)((xpm_hex_val(h[0]) << 4) | xpm_hex_val(h[1]));
            uint8_t g = (uint8_t)((xpm_hex_val(h[2]) << 4) | xpm_hex_val(h[3]));
            uint8_t b = (uint8_t)((xpm_hex_val(h[4]) << 4) | xpm_hex_val(h[5]));
            *rgba_out = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | 0xFF;
            return true;
        } else if (hex_len == 9) {
            uint8_t r = (uint8_t)((xpm_hex_val(h[0]) << 4) | xpm_hex_val(h[1]));
            uint8_t g = (uint8_t)((xpm_hex_val(h[3]) << 4) | xpm_hex_val(h[4]));
            uint8_t b = (uint8_t)((xpm_hex_val(h[6]) << 4) | xpm_hex_val(h[7]));
            *rgba_out = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | 0xFF;
            return true;
        } else if (hex_len == 12) {
            uint8_t r = (uint8_t)((xpm_hex_val(h[0]) << 4) | xpm_hex_val(h[1]));
            uint8_t g = (uint8_t)((xpm_hex_val(h[4]) << 4) | xpm_hex_val(h[5]));
            uint8_t b = (uint8_t)((xpm_hex_val(h[8]) << 4) | xpm_hex_val(h[9]));
            *rgba_out = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | 0xFF;
            return true;
        }
        return false;
    }

    {
        size_t lo = 0, hi = sizeof(x11_colors) / sizeof(x11_colors[0]);
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            int cmp = strcmp(x11_colors[mid].name, buf);
            if (cmp == 0) {
                *rgba_out = x11_colors[mid].rgba;
                return true;
            }
            if (cmp < 0) lo = mid + 1;
            else hi = mid;
        }
    }
    return false;
}

static xx_image_status xpm_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t p = 0;
    const char *str;
    size_t len;
    uint32_t w = 0, h = 0, ncolors = 0, cpp = 0;
    int32_t x_hot = -1, y_hot = -1;
    xpm_color *colors = NULL;
    xx_image_frame *f;
    xx_image_status st;
    bool has_alpha = false;
    const char *g = "XPM";

    if (!xpm_next_string(d, n, &p, &str, &len)) return XX_IMAGE_ERR_FORMAT;

    /* Parse values header from NUL-terminated copy: "w h ncolors cpp [x y]" */
    {
        char hdr_buf[128];
        size_t copy_len = len < sizeof(hdr_buf) - 1 ? len : sizeof(hdr_buf) - 1;
        memcpy(hdr_buf, str, copy_len);
        hdr_buf[copy_len] = '\0';
        if (sscanf(hdr_buf, "%u %u %u %u %d %d", &w, &h, &ncolors, &cpp, &x_hot, &y_hot) < 4) {
            return XX_IMAGE_ERR_FORMAT;
        }
    }

    if (cpp == 0 || cpp >= sizeof(colors[0].sym) || ncolors == 0 || ncolors > 65536) return XX_IMAGE_ERR_CORRUPT;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;

    colors = (xpm_color *)calloc(ncolors, sizeof(xpm_color));
    if (!colors) return XX_IMAGE_ERR_MEMORY;

    /* Parse color table entries */
    for (uint32_t i = 0; i < ncolors; ++i) {
        const char *cs;
        size_t clen;
        size_t cp;
        const char *c_val = NULL, *g_val = NULL, *g4_val = NULL, *m_val = NULL;
        size_t c_len = 0, g_len = 0, g4_len = 0, m_len = 0;
        int cur_key = 0; /* 1=c, 2=g, 3=g4, 4=m, 5=s */
        size_t val_start = 0, val_end = 0;

        if (!xpm_next_string(d, n, &p, &cs, &clen) || clen < cpp) {
            free(colors);
            return XX_IMAGE_ERR_CORRUPT;
        }

        memcpy(colors[i].sym, cs, cpp);
        colors[i].sym[cpp] = '\0';
        colors[i].rgba = 0x000000FF;

        cp = cpp;
        while (cp <= clen) {
            size_t tok_start, tok_end, tok_len;
            int next_key = 0;
            while (cp < clen && isspace((unsigned char)cs[cp])) cp++;
            tok_start = cp;
            while (cp < clen && !isspace((unsigned char)cs[cp])) cp++;
            tok_end = cp;
            tok_len = tok_end - tok_start;

            if (tok_len == 1 && cs[tok_start] == 'c') next_key = 1;
            else if (tok_len == 1 && cs[tok_start] == 'g') next_key = 2;
            else if (tok_len == 2 && cs[tok_start] == 'g' && cs[tok_start + 1] == '4') next_key = 3;
            else if (tok_len == 1 && cs[tok_start] == 'm') next_key = 4;
            else if (tok_len == 1 && cs[tok_start] == 's') next_key = 5;

            if (tok_len == 0 || next_key != 0) {
                if (cur_key == 1 && val_end > val_start) { c_val = cs + val_start; c_len = val_end - val_start; }
                else if (cur_key == 2 && val_end > val_start) { g_val = cs + val_start; g_len = val_end - val_start; }
                else if (cur_key == 3 && val_end > val_start) { g4_val = cs + val_start; g4_len = val_end - val_start; }
                else if (cur_key == 4 && val_end > val_start) { m_val = cs + val_start; m_len = val_end - val_start; }
                if (tok_len == 0) break;
                cur_key = next_key;
                val_start = tok_end;
                val_end = tok_end;
            } else if (cur_key != 0) {
                if (val_end == val_start) val_start = tok_start;
                val_end = tok_end;
            }
        }

        if (c_val) {
            xpm_parse_color(c_val, c_len, &colors[i].rgba);
        } else if (g_val) {
            xpm_parse_color(g_val, g_len, &colors[i].rgba);
        } else if (g4_val) {
            xpm_parse_color(g4_val, g4_len, &colors[i].rgba);
        } else if (m_val) {
            xpm_parse_color(m_val, m_len, &colors[i].rgba);
        }

        if ((colors[i].rgba & 0xFF) < 255) has_alpha = true;
    }

    qsort(colors, ncolors, sizeof(xpm_color), xpm_color_qsort_cmp);

    f = xx_image_add_frame(img, w, h);
    if (!f) {
        free(colors);
        return XX_IMAGE_ERR_MEMORY;
    }

    /* Parse pixel rows */
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *dst = f->rgba + (size_t)y * w * 4;
        if (!xpm_next_string(d, n, &p, &str, &len) || len < (size_t)w * cpp) {
            free(colors);
            return XX_IMAGE_ERR_CORRUPT;
        }

        for (uint32_t x = 0; x < w; ++x) {
            const char *sym = str + (size_t)x * cpp;
            uint32_t rgba = 0x000000FF;

            size_t lo = 0, hi = ncolors;
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                int cmp = memcmp(colors[mid].sym, sym, cpp);
                if (cmp == 0) {
                    rgba = colors[mid].rgba;
                    break;
                }
                if (cmp < 0) lo = mid + 1;
                else hi = mid;
            }
            xx_image_put_rgba(dst + (size_t)x * 4, rgba);
        }
    }

    free(colors);

    img->info.color_model = has_alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
    img->info.channels = has_alpha ? 4 : 3;
    img->info.bits_per_pixel = 32;
    img->info.bits_per_sample = 8;
    img->info.has_alpha = has_alpha;
    img->info.frame_count = 1;
    XX_IMAGE_SET_STR(img->info.compression, "none");

    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, g, "colors", ncolors);
        xx_image_add_prop_uint(img, g, "characters per pixel", cpp);
        if (x_hot >= 0) xx_image_add_prop_int(img, g, "hotspot x", x_hot);
        if (y_hot >= 0) xx_image_add_prop_int(img, g, "hotspot y", y_hot);
    }

    return XX_IMAGE_OK;
}

static xx_image_status xpm_save(const xx_image *img, const xx_image_save_options *o, xx_image_buffer *out)
{
    const xx_image_frame *f = xx_image_save_frame(img, o);
    uint32_t w, h;
    uint8_t *idx;
    uint32_t pal[256];
    uint32_t num_colors;
    uint32_t cpp;
    static const char sym_chars[] =
        " .+#@$%&*=-;:>,<1234567890qwertyuiopasdfghjklzxcvbnmQWERTYUIOPASDFGHJKLZXCVBNM"
        "`~!^()_[]{}|/?";
    size_t num_sym_chars = sizeof(sym_chars) - 1;
    char sym_map[256][4];

    if (!f) return XX_IMAGE_ERR_ARGUMENT;
    w = f->width;
    h = f->height;
    if (w == 0 || h == 0 || (uint64_t)w * h > 0x7FFFFFFF) return XX_IMAGE_ERR_LIMIT;

    idx = (uint8_t *)malloc((size_t)w * h);
    if (!idx) return XX_IMAGE_ERR_MEMORY;

    num_colors = xx_image_quantize(f, 256, idx, pal);
    if (num_colors == 0) {
        free(idx);
        return XX_IMAGE_ERR_MEMORY;
    }

    cpp = (num_colors <= (uint32_t)num_sym_chars) ? 1 : 2;

    /* Build symbol mapping */
    for (uint32_t i = 0; i < num_colors; ++i) {
        if (cpp == 1) {
            sym_map[i][0] = sym_chars[i];
            sym_map[i][1] = '\0';
        } else {
            sym_map[i][0] = sym_chars[i / num_sym_chars];
            sym_map[i][1] = sym_chars[i % num_sym_chars];
            sym_map[i][2] = '\0';
        }
    }

    xx_image_buf_append(out, "/* XPM */\nstatic char *image[] = {\n", 35);
    xx_image_buf_printf(out, "\"%u %u %u %u\",\n", w, h, num_colors, cpp);

    /* Write color definitions */
    for (uint32_t i = 0; i < num_colors; ++i) {
        uint8_t a = (uint8_t)(pal[i] & 0xFF);
        if (a < 128) {
            xx_image_buf_printf(out, "\"%s c None\",\n", sym_map[i]);
        } else {
            uint8_t r = (uint8_t)(pal[i] >> 24);
            uint8_t gval = (uint8_t)(pal[i] >> 16);
            uint8_t b = (uint8_t)(pal[i] >> 8);
            xx_image_buf_printf(out, "\"%s c #%02X%02X%02X\",\n", sym_map[i], r, gval, b);
        }
    }

    /* Write pixel rows */
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = idx + (size_t)y * w;
        xx_image_buf_u8(out, '"');
        for (uint32_t x = 0; x < w; ++x) {
            xx_image_buf_append(out, sym_map[row[x]], cpp);
        }
        if (y + 1 < h) {
            xx_image_buf_append(out, "\",\n", 3);
        } else {
            xx_image_buf_append(out, "\"\n", 2);
        }
    }

    xx_image_buf_append(out, "};\n", 3);
    free(idx);

    return out->failed ? XX_IMAGE_ERR_MEMORY : XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_xpm = {
    "xpm",
    "X11 Pixmap",
    "xpm",
    "image/x-xpixmap",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_SAVE | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INDEXED | XX_IMAGE_CODEC_INFO,
    0,
    xpm_probe,
    xpm_load,
    xpm_save
};
