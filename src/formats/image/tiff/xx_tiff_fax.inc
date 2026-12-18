/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * CCITT Group 3 (Modified Huffman / T.4 1D & 2D) and Group 4 (T.6 MMR) decoder
 * for 1-bit bilevel TIFF strips/tiles.
 */

typedef struct tf_fax_bitreader {
    const uint8_t *data;
    size_t size;
    size_t byte_pos;
    int bit_pos;
    bool lsb_first; /* TIFF FillOrder == 2 */
} tf_fax_bitreader;

static inline int tf_fax_next_bit(tf_fax_bitreader *r)
{
    if (r->byte_pos >= r->size) return -1;
    uint8_t b = r->data[r->byte_pos];
    int bit = r->lsb_first ? ((b >> r->bit_pos) & 1) : ((b >> (7 - r->bit_pos)) & 1);
    if (++r->bit_pos >= 8) {
        r->bit_pos = 0;
        r->byte_pos++;
    }
    return bit;
}

static inline void tf_fax_byte_align(tf_fax_bitreader *r)
{
    if (r->bit_pos > 0) {
        r->bit_pos = 0;
        r->byte_pos++;
    }
}

typedef struct tf_fax_code {
    uint16_t bits;
    uint8_t len;
    int16_t val; /* >=0 run length, -1 EOL */
} tf_fax_code;

typedef struct tf_fax_node {
    int16_t ch[2];
    int16_t val; /* -2 internal, -1 EOL, >=0 run */
} tf_fax_node;

static const tf_fax_code g_fax_white_codes[] = {
    { 0x0035,  8,    0 }, { 0x0007,  6,    1 }, { 0x0007,  4,    2 }, { 0x0008,  4,    3 },
    { 0x000B,  4,    4 }, { 0x000C,  4,    5 }, { 0x000E,  4,    6 }, { 0x000F,  4,    7 },
    { 0x0013,  5,    8 }, { 0x0014,  5,    9 }, { 0x0007,  5,   10 }, { 0x0008,  5,   11 },
    { 0x0008,  6,   12 }, { 0x0003,  6,   13 }, { 0x0034,  6,   14 }, { 0x0035,  6,   15 },
    { 0x002A,  6,   16 }, { 0x002B,  6,   17 }, { 0x0027,  7,   18 }, { 0x000C,  7,   19 },
    { 0x0008,  7,   20 }, { 0x0017,  7,   21 }, { 0x0003,  7,   22 }, { 0x0004,  7,   23 },
    { 0x0028,  7,   24 }, { 0x002B,  7,   25 }, { 0x0013,  7,   26 }, { 0x0024,  7,   27 },
    { 0x0018,  7,   28 }, { 0x0002,  8,   29 }, { 0x0003,  8,   30 }, { 0x001A,  8,   31 },
    { 0x001B,  8,   32 }, { 0x0012,  8,   33 }, { 0x0013,  8,   34 }, { 0x0014,  8,   35 },
    { 0x0015,  8,   36 }, { 0x0016,  8,   37 }, { 0x0017,  8,   38 }, { 0x0028,  8,   39 },
    { 0x0029,  8,   40 }, { 0x002A,  8,   41 }, { 0x002B,  8,   42 }, { 0x002C,  8,   43 },
    { 0x002D,  8,   44 }, { 0x0004,  8,   45 }, { 0x0005,  8,   46 }, { 0x000A,  8,   47 },
    { 0x000B,  8,   48 }, { 0x0052,  8,   49 }, { 0x0053,  8,   50 }, { 0x0054,  8,   51 },
    { 0x0055,  8,   52 }, { 0x0024,  8,   53 }, { 0x0025,  8,   54 }, { 0x0058,  8,   55 },
    { 0x0059,  8,   56 }, { 0x005A,  8,   57 }, { 0x005B,  8,   58 }, { 0x004A,  8,   59 },
    { 0x004B,  8,   60 }, { 0x0032,  8,   61 }, { 0x0033,  8,   62 }, { 0x0034,  8,   63 },
    { 0x001B,  5,   64 }, { 0x0012,  5,  128 }, { 0x0017,  6,  192 }, { 0x0037,  7,  256 },
    { 0x0036,  8,  320 }, { 0x0037,  8,  384 }, { 0x0064,  8,  448 }, { 0x0065,  8,  512 },
    { 0x0068,  8,  576 }, { 0x0067,  8,  640 }, { 0x00CC,  9,  704 }, { 0x00CD,  9,  768 },
    { 0x00D2,  9,  832 }, { 0x00D3,  9,  896 }, { 0x00D4,  9,  960 }, { 0x00D5,  9, 1024 },
    { 0x00D6,  9, 1088 }, { 0x00D7,  9, 1152 }, { 0x00D8,  9, 1216 }, { 0x00D9,  9, 1280 },
    { 0x00DA,  9, 1344 }, { 0x00DB,  9, 1408 }, { 0x0098,  9, 1472 }, { 0x0099,  9, 1536 },
    { 0x009A,  9, 1600 }, { 0x0018,  6, 1664 }, { 0x009B,  9, 1728 },
    { 0x0008, 11, 1792 }, { 0x000C, 11, 1856 }, { 0x000D, 11, 1920 }, { 0x0012, 12, 1984 },
    { 0x0013, 12, 2048 }, { 0x0014, 12, 2112 }, { 0x0015, 12, 2176 }, { 0x0016, 12, 2240 },
    { 0x0017, 12, 2304 }, { 0x001C, 12, 2368 }, { 0x001D, 12, 2432 }, { 0x001E, 12, 2496 },
    { 0x001F, 12, 2560 }, { 0x0001, 12,   -1 }
};

static const tf_fax_code g_fax_black_codes[] = {
    { 0x0037, 10,    0 }, { 0x0002,  3,    1 }, { 0x0003,  2,    2 }, { 0x0002,  2,    3 },
    { 0x0003,  3,    4 }, { 0x0003,  4,    5 }, { 0x0002,  4,    6 }, { 0x0003,  5,    7 },
    { 0x0005,  6,    8 }, { 0x0004,  6,    9 }, { 0x0004,  7,   10 }, { 0x0005,  7,   11 },
    { 0x0007,  7,   12 }, { 0x0004,  8,   13 }, { 0x0007,  8,   14 }, { 0x0018,  9,   15 },
    { 0x0017, 10,   16 }, { 0x0018, 10,   17 }, { 0x0008, 10,   18 }, { 0x0067, 11,   19 },
    { 0x0068, 11,   20 }, { 0x006C, 11,   21 }, { 0x0037, 11,   22 }, { 0x0028, 11,   23 },
    { 0x0017, 11,   24 }, { 0x0018, 11,   25 }, { 0x00CA, 12,   26 }, { 0x00CB, 12,   27 },
    { 0x00CC, 12,   28 }, { 0x00CD, 12,   29 }, { 0x0068, 12,   30 }, { 0x0069, 12,   31 },
    { 0x006A, 12,   32 }, { 0x006B, 12,   33 }, { 0x00D2, 12,   34 }, { 0x00D3, 12,   35 },
    { 0x00D4, 12,   36 }, { 0x00D5, 12,   37 }, { 0x00D6, 12,   38 }, { 0x00D7, 12,   39 },
    { 0x006C, 12,   40 }, { 0x006D, 12,   41 }, { 0x00DA, 12,   42 }, { 0x00DB, 12,   43 },
    { 0x0054, 12,   44 }, { 0x0055, 12,   45 }, { 0x0056, 12,   46 }, { 0x0057, 12,   47 },
    { 0x0064, 12,   48 }, { 0x0065, 12,   49 }, { 0x0052, 12,   50 }, { 0x0053, 12,   51 },
    { 0x0024, 12,   52 }, { 0x0037, 12,   53 }, { 0x0038, 12,   54 }, { 0x0027, 12,   55 },
    { 0x0028, 12,   56 }, { 0x0058, 12,   57 }, { 0x0059, 12,   58 }, { 0x002B, 12,   59 },
    { 0x002C, 12,   60 }, { 0x005A, 12,   61 }, { 0x0066, 12,   62 }, { 0x0067, 12,   63 },
    { 0x000F, 10,   64 }, { 0x00C8, 12,  128 }, { 0x00C9, 12,  192 }, { 0x005B, 12,  256 },
    { 0x0033, 12,  320 }, { 0x0034, 12,  384 }, { 0x0035, 12,  448 }, { 0x006C, 13,  512 },
    { 0x006D, 13,  576 }, { 0x004A, 13,  640 }, { 0x004B, 13,  704 }, { 0x004C, 13,  768 },
    { 0x004D, 13,  832 }, { 0x0072, 13,  896 }, { 0x0073, 13,  960 }, { 0x0074, 13, 1024 },
    { 0x0075, 13, 1088 }, { 0x0076, 13, 1152 }, { 0x0077, 13, 1216 }, { 0x0052, 13, 1280 },
    { 0x0053, 13, 1344 }, { 0x0054, 13, 1408 }, { 0x0055, 13, 1472 }, { 0x005A, 13, 1536 },
    { 0x005B, 13, 1600 }, { 0x0064, 13, 1664 }, { 0x0065, 13, 1728 },
    { 0x0008, 11, 1792 }, { 0x000C, 11, 1856 }, { 0x000D, 11, 1920 }, { 0x0012, 12, 1984 },
    { 0x0013, 12, 2048 }, { 0x0014, 12, 2112 }, { 0x0015, 12, 2176 }, { 0x0016, 12, 2240 },
    { 0x0017, 12, 2304 }, { 0x001C, 12, 2368 }, { 0x001D, 12, 2432 }, { 0x001E, 12, 2496 },
    { 0x001F, 12, 2560 }, { 0x0001, 12,   -1 }
};

static size_t tf_fax_build_trie(const tf_fax_code *codes, size_t count, tf_fax_node *nodes, size_t max_nodes)
{
    size_t used = 1;
    nodes[0].ch[0] = -1;
    nodes[0].ch[1] = -1;
    nodes[0].val = -2;
    for (size_t i = 0; i < count; ++i) {
        size_t cur = 0;
        for (int b = codes[i].len - 1; b >= 0; --b) {
            int bit = (codes[i].bits >> b) & 1;
            if (nodes[cur].ch[bit] < 0) {
                if (used >= max_nodes) return 0;
                nodes[cur].ch[bit] = (int16_t)used;
                nodes[used].ch[0] = -1;
                nodes[used].ch[1] = -1;
                nodes[used].val = -2;
                used++;
            }
            cur = (size_t)nodes[cur].ch[bit];
        }
        nodes[cur].val = codes[i].val;
    }
    return used;
}

static int tf_fax_read_symbol(tf_fax_bitreader *r, const tf_fax_node *trie)
{
    size_t cur = 0;
    for (;;) {
        int bit = tf_fax_next_bit(r);
        if (bit < 0) return -3;
        int16_t nxt = trie[cur].ch[bit];
        if (nxt < 0) return -2; /* invalid code */
        cur = (size_t)nxt;
        if (trie[cur].val != -2) return trie[cur].val;
    }
}

static int tf_fax_read_run(tf_fax_bitreader *r, const tf_fax_node *trie, int32_t *run_out)
{
    int32_t total = 0;
    for (;;) {
        int sym = tf_fax_read_symbol(r, trie);
        if (sym == -1) return -1; /* EOL */
        if (sym < -1) return -2;  /* error/EOF */
        total += sym;
        if (sym < 64) {
            *run_out = total;
            return 0;
        }
        if (total > 65536) return -2;
    }
}

/* Returns 0=Pass, 1=Horiz, 2..8=V(d) where 2=V0, 3..5=VR1..3, 6..8=VL1..3, -1=EOL, -2=err */
static int tf_fax_read_2d_mode(tf_fax_bitreader *r)
{
    int b = tf_fax_next_bit(r);
    if (b < 0) return -2;
    if (b == 1) return 2; /* V(0) */
    b = tf_fax_next_bit(r);
    if (b < 0) return -2;
    if (b == 1) {
        b = tf_fax_next_bit(r);
        if (b < 0) return -2;
        return b ? 3 : 6; /* VR1=3, VL1=6 */
    }
    b = tf_fax_next_bit(r);
    if (b < 0) return -2;
    if (b == 1) return 1; /* H */
    b = tf_fax_next_bit(r);
    if (b < 0) return -2;
    if (b == 1) return 0; /* P */
    b = tf_fax_next_bit(r);
    if (b < 0) return -2;
    if (b == 1) {
        b = tf_fax_next_bit(r);
        if (b < 0) return -2;
        return b ? 4 : 7; /* VR2=4, VL2=7 */
    }
    b = tf_fax_next_bit(r);
    if (b < 0) return -2;
    if (b == 1) {
        b = tf_fax_next_bit(r);
        if (b < 0) return -2;
        return b ? 5 : 8; /* VR3=5, VL3=8 */
    }
    /* At least 7 zeros: scan up to EOL (000000000001) */
    int zeros = 7;
    while (zeros < 64) {
        b = tf_fax_next_bit(r);
        if (b < 0) return -2;
        if (b == 1) {
            return (zeros >= 11) ? -1 : -2;
        }
        zeros++;
    }
    return -2;
}

static uint32_t tf_fax_find_b1(const uint8_t *ref, uint32_t w, int32_t a0, int color)
{
    uint32_t x = (a0 < 0) ? 0U : (uint32_t)a0 + 1U;
    if (a0 < 0 && w > 0 && ref[0] != (uint8_t)color) return 0U;
    if (x == 0U) x = 1U;
    while (x < w) {
        if (ref[x] != ref[x - 1U] && ref[x] != (uint8_t)color) return x;
        x++;
    }
    return w;
}

static uint32_t tf_fax_find_b2(const uint8_t *ref, uint32_t w, uint32_t b1)
{
    if (b1 >= w) return w;
    for (uint32_t x = b1 + 1U; x < w; ++x) {
        if (ref[x] != ref[x - 1U]) return x;
    }
    return w;
}

static bool tf_fax_decode_1d_row(tf_fax_bitreader *r, const tf_fax_node *wt, const tf_fax_node *bt,
                                 uint32_t w, uint8_t *cur, bool allow_eol)
{
    uint32_t x = 0;
    int color = 0;
    while (x < w) {
        int32_t run = 0;
        int rc = tf_fax_read_run(r, color ? bt : wt, &run);
        if (rc == -1) {
            if (allow_eol && x == 0) continue; /* skip leading EOL */
            return false;
        }
        if (rc < 0) return false;
        if (run > 0) {
            uint32_t cnt = ((uint32_t)run <= w - x) ? (uint32_t)run : (w - x);
            memset(cur + x, (uint8_t)color, cnt);
            x += cnt;
        }
        color ^= 1;
    }
    return true;
}

static bool tf_fax_decode_2d_row(tf_fax_bitreader *r, const tf_fax_node *wt, const tf_fax_node *bt,
                                 uint32_t w, const uint8_t *ref, uint8_t *cur)
{
    int32_t a0 = -1;
    int color = 0;
    static const int vdelta[9] = { 0, 0, 0, 1, 2, 3, -1, -2, -3 };

    while (a0 < (int32_t)w) {
        int mode = tf_fax_read_2d_mode(r);
        if (mode < 0) return (mode == -1 && a0 < 0); /* trailing EOFB at start of row */
        if (mode == 0) {
            uint32_t b1 = tf_fax_find_b1(ref, w, a0, color);
            uint32_t b2 = tf_fax_find_b2(ref, w, b1);
            uint32_t start = (a0 < 0) ? 0U : (uint32_t)a0;
            if (b2 > start) memset(cur + start, (uint8_t)color, b2 - start);
            a0 = (int32_t)b2;
        } else if (mode == 1) {
            int32_t r1 = 0, r2 = 0;
            uint32_t start = (a0 < 0) ? 0U : (uint32_t)a0;
            if (tf_fax_read_run(r, color ? bt : wt, &r1) != 0) return false;
            if (r1 > 0 && start < w) {
                uint32_t c1 = ((uint32_t)r1 <= w - start) ? (uint32_t)r1 : (w - start);
                memset(cur + start, (uint8_t)color, c1);
                start += c1;
            }
            if (tf_fax_read_run(r, (color ^ 1) ? bt : wt, &r2) != 0) return false;
            if (r2 > 0 && start < w) {
                uint32_t c2 = ((uint32_t)r2 <= w - start) ? (uint32_t)r2 : (w - start);
                memset(cur + start, (uint8_t)(color ^ 1), c2);
                start += c2;
            }
            if (a0 >= 0 && (int32_t)start <= a0) return false;
            a0 = (int32_t)start;
        } else {
            uint32_t b1 = tf_fax_find_b1(ref, w, a0, color);
            int32_t a1 = (int32_t)b1 + vdelta[mode];
            uint32_t start = (a0 < 0) ? 0U : (uint32_t)a0;
            if (a1 < (int32_t)start) a1 = (int32_t)start;
            if (a1 > (int32_t)w) a1 = (int32_t)w;
            if ((uint32_t)a1 > start) memset(cur + start, (uint8_t)color, (uint32_t)a1 - start);
            if (a1 <= a0 && a0 >= 0) return false;
            a0 = a1;
            color ^= 1;
        }
    }
    return true;
}

static bool tf_ccitt_decode(const uint8_t *src, size_t src_len, uint32_t comp, uint32_t w, uint32_t rows,
                            uint32_t t4_opts, uint32_t fill_order, uint8_t *dst)
{
    tf_fax_node wt[512], bt[512];
    if (!tf_fax_build_trie(g_fax_white_codes, sizeof(g_fax_white_codes) / sizeof(g_fax_white_codes[0]), wt, 512)) return false;
    if (!tf_fax_build_trie(g_fax_black_codes, sizeof(g_fax_black_codes) / sizeof(g_fax_black_codes[0]), bt, 512)) return false;

    if (comp == 3 && (t4_opts & 0x02U)) return false; /* uncompressed G3 unsupported */

    uint8_t *ref = (uint8_t *)calloc(w, 1);
    uint8_t *cur = (uint8_t *)calloc(w, 1);
    if (!ref || !cur) {
        free(ref);
        free(cur);
        return false;
    }

    size_t row_bytes = ((size_t)w + 7U) / 8U;
    tf_fax_bitreader br = { src, src_len, 0, 0, fill_order == 2U };
    bool is_g3_2d = (comp == 3U && (t4_opts & 0x01U) != 0U);
    bool ok = true;

    for (uint32_t y = 0; y < rows; ++y) {
        memset(cur, 0, w);
        if (comp == 2U) {
            if (!tf_fax_decode_1d_row(&br, wt, bt, w, cur, false)) { ok = false; break; }
            tf_fax_byte_align(&br);
        } else if (comp == 3U) {
            /* G3 scanlines optionally start with EOL (0*11+ 1). Skip any fill/EOL first. */
            int zeros = 0;
            for (;;) {
                int bit = tf_fax_next_bit(&br);
                if (bit < 0) { ok = false; break; }
                if (bit == 0) {
                    zeros++;
                    if (zeros > 64) { ok = false; break; }
                } else {
                    if (zeros >= 11) break; /* consumed EOL */
                    /* No EOL at start (rare): rewind 1+zeros? TIFF G3 always starts with EOL; fallback break if byte 0. */
                    if (y == 0) {
                        br.byte_pos = 0;
                        br.bit_pos = 0;
                        break;
                    }
                    ok = false;
                    break;
                }
            }
            if (!ok) break;
            bool row_1d = true;
            if (is_g3_2d) {
                int tag = tf_fax_next_bit(&br);
                if (tag < 0) { ok = false; break; }
                row_1d = (tag == 1);
            }
            if (row_1d) {
                if (!tf_fax_decode_1d_row(&br, wt, bt, w, cur, false)) { ok = false; break; }
            } else {
                if (!tf_fax_decode_2d_row(&br, wt, bt, w, ref, cur)) { ok = false; break; }
            }
            memcpy(ref, cur, w);
        } else { /* comp == 4: G4 MMR */
            if (!tf_fax_decode_2d_row(&br, wt, bt, w, ref, cur)) { ok = false; break; }
            memcpy(ref, cur, w);
        }

        uint8_t *dst_row = dst + (size_t)y * row_bytes;
        memset(dst_row, 0, row_bytes);
        for (uint32_t x = 0; x < w; ++x) {
            if (cur[x]) dst_row[x >> 3] |= (uint8_t)(0x80U >> (x & 7U));
        }
    }

    free(ref);
    free(cur);
    return ok;
}
