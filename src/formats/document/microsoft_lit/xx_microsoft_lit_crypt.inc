/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Microsoft Reader sealing: the book's hash (SHA-1 with another start state and nine changed rounds) and its
 * block cipher (DES with a changed round function). Written from the format description only.
 * Included by xx_microsoft_lit.c. Everything that holds a key, or a value a key was made from, is cleared with
 * xx_mem_zero (a store the compiler cannot drop) before it goes out of use. */

/* ---- hash ---- */
typedef struct lit_hash {
    uint32_t h[5];
    uint8_t block[64];
    uint32_t fill;
    uint64_t bytes;
} lit_hash;

static uint32_t lit_rol(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32U - n));
}
static void lit_hash_init(lit_hash *c)
{
    c->h[0] = 0x32107654U;
    c->h[1] = 0x23016745U;
    c->h[2] = 0xC4E680A2U;
    c->h[3] = 0xDC679823U;
    c->h[4] = 0xD0857A34U;
    c->fill = 0;
    c->bytes = 0;
}
/* Round function kinds: 0 choose, 1 parity, 2 majority, 3 "odd". */
static uint32_t lit_hash_f(unsigned kind, uint32_t b, uint32_t c, uint32_t d)
{
    switch (kind) {
    case 0: return (b & c) | (~b & d);
    case 1: return b ^ c ^ d;
    case 2: return (b & c) | (b & d) | (c & d);
    default: return (b + c) ^ c;
    }
}
static void lit_hash_block(lit_hash *ctx, const uint8_t *p)
{
    static const uint32_t k[4] = {0x5A827999U, 0x6ED9EBA1U, 0x8F1BBCDCU, 0xCA62C1D6U};
    static const uint8_t group_kind[4] = {0, 1, 2, 1};
    uint32_t w[80], a = ctx->h[0], b = ctx->h[1], c = ctx->h[2], d = ctx->h[3], e = ctx->h[4];
    unsigned t;
    for (t = 0; t < 16; ++t) w[t] = ((uint32_t)p[t * 4] << 24U) | ((uint32_t)p[t * 4 + 1] << 16U) | ((uint32_t)p[t * 4 + 2] << 8U) | p[t * 4 + 3];
    for (; t < 80; ++t) w[t] = lit_rol(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1);
    for (t = 0; t < 80; ++t) {
        unsigned kind = group_kind[t / 20U];
        uint32_t x;
        switch (t) {
        case 3:
        case 10:
        case 15:
        case 51: kind = 1; break;
        case 6:
        case 42: kind = 3; break;
        case 26:
        case 68: kind = 0; break;
        case 31: kind = 2; break;
        default: break;
        }
        x = lit_rol(a, 5) + lit_hash_f(kind, b, c, d) + e + w[t] + k[t / 20U];
        e = d;
        d = c;
        c = lit_rol(b, 30);
        b = a;
        a = x;
    }
    ctx->h[0] += a;
    ctx->h[1] += b;
    ctx->h[2] += c;
    ctx->h[3] += d;
    ctx->h[4] += e;
    xx_mem_zero(w, sizeof(w));
    xx_mem_zero(&a, sizeof(a));
    xx_mem_zero(&b, sizeof(b));
    xx_mem_zero(&c, sizeof(c));
    xx_mem_zero(&d, sizeof(d));
    xx_mem_zero(&e, sizeof(e));
}
static void lit_hash_update(lit_hash *c, const uint8_t *p, size_t n)
{
    c->bytes += n;
    while (n) {
        size_t take = 64U - c->fill;
        if (take > n) take = n;
        xx_rt_memcpy(c->block + c->fill, p, take);
        c->fill += (uint32_t)take;
        p += take;
        n -= take;
        if (c->fill == 64U) {
            lit_hash_block(c, c->block);
            c->fill = 0;
        }
    }
}
static void lit_hash_final(lit_hash *c, uint8_t out[20])
{
    static const uint8_t pad[64] = {0x80};
    uint8_t length[8];
    uint64_t bits = c->bytes * 8U;
    unsigned i;
    for (i = 0; i < 8; ++i) length[i] = (uint8_t)(bits >> (56U - i * 8U));
    lit_hash_update(c, pad, c->fill < 56U ? 56U - c->fill : 120U - c->fill);
    lit_hash_update(c, length, 8);
    for (i = 0; i < 20; ++i) out[i] = (uint8_t)(c->h[i / 4U] >> (24U - (i & 3U) * 8U));
}
/* One stream of the sealing-key input: zero-filled to whole 64-byte blocks; the first stream of the message has two
   zero bytes in front. An empty stream adds nothing. */
static void lit_hash_stream(lit_hash *c, const uint8_t *p, size_t n, bool first)
{
    static const uint8_t zero[64] = {0};
    if (!n) return;
    if (first) lit_hash_update(c, zero, 2);
    lit_hash_update(c, p, n);
    if (c->fill) lit_hash_update(c, zero, 64U - c->fill);
}

/* ---- cipher ---- */
/* Combined substitution/permutation tables of the changed round function, index = six bits of E(R) xor K with the
   first bit as the most significant one. */
static const uint32_t lit_des_t[8][64] = {
    {0x01040400, 0x00040000, 0x01000001, 0x01040401, 0x01000000, 0x00040401, 0x00040001, 0x01000001, 0x00040401, 0x01040400, 0x01040000,
     0x00000401, 0x01000401, 0x01000000, 0x00000000, 0x00040001, 0x00040000, 0x00000001, 0x01000400, 0x00040400, 0x01040401, 0x01040000,
     0x00000401, 0x01000400, 0x00000001, 0x00000400, 0x00040400, 0x01040001, 0x00000400, 0x01000401, 0x01040001, 0x00000000, 0x00000000,
     0x01040401, 0x01000400, 0x00040001, 0x01040400, 0x00040000, 0x00000401, 0x01000400, 0x01040001, 0x00000400, 0x00040400, 0x01000001,
     0x00040401, 0x00000001, 0x01000001, 0x01040000, 0x01040401, 0x00040400, 0x01040000, 0x01000401, 0x01000000, 0x00000401, 0x00040001,
     0x00000000, 0x00040000, 0x01000000, 0x01000401, 0x01040400, 0x00000001, 0x01040001, 0x00000400, 0x00040401},
    {0x20084008, 0x00000000, 0x00084000, 0x20080000, 0x20000008, 0x00004008, 0x20004000, 0x00084000, 0x00004000, 0x20080008, 0x00000008,
     0x20004000, 0x00080008, 0x20084000, 0x20080000, 0x00000008, 0x00080000, 0x20004008, 0x20080008, 0x00004000, 0x00084008, 0x20000000,
     0x00000000, 0x00080008, 0x20004008, 0x00084008, 0x20084000, 0x20000008, 0x20000000, 0x00080000, 0x00004008, 0x20084008, 0x00080008,
     0x20084000, 0x20004000, 0x00084008, 0x20084008, 0x00080008, 0x20000008, 0x00000000, 0x20000000, 0x00004008, 0x00080000, 0x20080008,
     0x00004000, 0x20000000, 0x00084008, 0x20004008, 0x20084000, 0x00004000, 0x00000000, 0x20000008, 0x00000008, 0x20084008, 0x00084000,
     0x20080000, 0x20080008, 0x00080000, 0x00004008, 0x20004000, 0x20004008, 0x00000008, 0x20080000, 0x00084000},
    {0x82000000, 0x02020080, 0x00000080, 0x82000080, 0x80020000, 0x02000000, 0x82000080, 0x00020080, 0x02000080, 0x00020000, 0x02020000,
     0x80000000, 0x82020080, 0x80000080, 0x80000000, 0x82020000, 0x00000000, 0x80020000, 0x02020080, 0x00000080, 0x80000080, 0x82020080,
     0x00020000, 0x82000000, 0x82020000, 0x02000080, 0x80020080, 0x02020000, 0x00020080, 0x00000000, 0x02000000, 0x80020080, 0x02020080,
     0x00000080, 0x80000000, 0x00020000, 0x80000080, 0x80020000, 0x02020000, 0x82000080, 0x00000000, 0x02020080, 0x00020080, 0x82020000,
     0x80020000, 0x02000000, 0x82020080, 0x80000000, 0x80020080, 0x82000000, 0x02000000, 0x82020080, 0x00020000, 0x02000080, 0x82000080,
     0x00020080, 0x02000080, 0x00000000, 0x82020000, 0x80000080, 0x82000000, 0x80020080, 0x00000080, 0x02020000},
    {0x00200804, 0x08000800, 0x00000004, 0x08200804, 0x00000000, 0x08200000, 0x08000804, 0x00200004, 0x08200800, 0x08000004, 0x08000000,
     0x00000804, 0x08000004, 0x00200804, 0x00200000, 0x08000000, 0x08200004, 0x00200800, 0x00000800, 0x00000004, 0x00200800, 0x08000804,
     0x08200000, 0x00000800, 0x00000804, 0x00000000, 0x00200004, 0x08200800, 0x08000800, 0x08200004, 0x08200804, 0x00200000, 0x08200004,
     0x00000804, 0x00200000, 0x08000004, 0x00200800, 0x08000800, 0x00000004, 0x08200000, 0x08000804, 0x00000000, 0x00000800, 0x00200004,
     0x00000000, 0x08200004, 0x08200800, 0x00000800, 0x08000000, 0x08200804, 0x00200804, 0x00200000, 0x08200804, 0x00000004, 0x08000800,
     0x00200804, 0x00200004, 0x00200800, 0x08200000, 0x08000804, 0x00000804, 0x08000000, 0x08000004, 0x08200800},
    {0x04000000, 0x00008000, 0x00000200, 0x04008210, 0x04008010, 0x04000200, 0x00008210, 0x04008000, 0x00008000, 0x00000010, 0x04000010,
     0x00008200, 0x04000210, 0x04008010, 0x04008200, 0x00000000, 0x00008200, 0x04000000, 0x00008010, 0x00000210, 0x04000200, 0x00008210,
     0x00000000, 0x04000010, 0x00000010, 0x04000210, 0x04008210, 0x00008010, 0x04008000, 0x00000200, 0x00000210, 0x04008200, 0x04008200,
     0x04000210, 0x00008010, 0x04008000, 0x00008000, 0x00000010, 0x04000010, 0x04000200, 0x04000000, 0x00008200, 0x04008210, 0x00000000,
     0x00008210, 0x04000000, 0x00000200, 0x00008010, 0x04000210, 0x00000200, 0x00000000, 0x04008210, 0x04008010, 0x04008200, 0x00000210,
     0x00008000, 0x00008200, 0x04008010, 0x04000200, 0x00000210, 0x00000010, 0x00008210, 0x04008000, 0x04000010},
    {0x40000020, 0x00100020, 0x00000000, 0x40101000, 0x00100020, 0x00001000, 0x40001020, 0x00100000, 0x00001020, 0x40101020, 0x00101000,
     0x40000000, 0x40001000, 0x40000020, 0x40100000, 0x00101020, 0x00100000, 0x40001020, 0x40100020, 0x00000000, 0x00001000, 0x00000020,
     0x40101000, 0x40100020, 0x40101020, 0x40100000, 0x40000000, 0x00001020, 0x00000020, 0x00101000, 0x00101020, 0x40001000, 0x00001020,
     0x40000000, 0x40001000, 0x00101020, 0x40101000, 0x00100020, 0x00000000, 0x40001000, 0x40000000, 0x00001000, 0x40100020, 0x00100000,
     0x00100020, 0x40101020, 0x00101000, 0x00000020, 0x40101020, 0x00101000, 0x00100000, 0x40001020, 0x40000020, 0x40100000, 0x00101020,
     0x00000000, 0x00001000, 0x40000020, 0x40001020, 0x40101000, 0x40100000, 0x00001020, 0x00000020, 0x40100020},
    {0x00002000, 0x00000100, 0x00800100, 0x00800002, 0x00802102, 0x00002002, 0x00002100, 0x00000000, 0x00800000, 0x00800102, 0x00000102,
     0x00802000, 0x00000002, 0x00802100, 0x00802000, 0x00000102, 0x00800102, 0x00002000, 0x00002002, 0x00802102, 0x00000000, 0x00800100,
     0x00800002, 0x00002100, 0x00802002, 0x00002102, 0x00802100, 0x00000002, 0x00002102, 0x00802002, 0x00000100, 0x00800000, 0x00002102,
     0x00802000, 0x00802002, 0x00000102, 0x00002000, 0x00000100, 0x00800000, 0x00802002, 0x00800102, 0x00002102, 0x00002100, 0x00000000,
     0x00000100, 0x00800002, 0x00000002, 0x00800100, 0x00000000, 0x00800102, 0x00800100, 0x00002100, 0x00000102, 0x00002000, 0x00802102,
     0x00800000, 0x00802100, 0x00000002, 0x00002002, 0x00802102, 0x00800002, 0x00802100, 0x00802000, 0x00002002},
    {0x10400040, 0x10410000, 0x00010040, 0x00000000, 0x10010000, 0x00400040, 0x10400000, 0x10410040, 0x00000040, 0x10000000, 0x00410000,
     0x00010040, 0x00410040, 0x10010040, 0x10000040, 0x10400000, 0x00010000, 0x00410040, 0x00400040, 0x10010000, 0x10410040, 0x10000040,
     0x00000000, 0x00410000, 0x10000000, 0x00400000, 0x10010040, 0x10400040, 0x00400000, 0x00010000, 0x10410000, 0x00000040, 0x00400000,
     0x00010000, 0x10000040, 0x10410040, 0x00010040, 0x10000000, 0x00000000, 0x00410000, 0x10400040, 0x10010040, 0x10010000, 0x00400040,
     0x10410000, 0x00000040, 0x00400040, 0x10010000, 0x10410040, 0x00400000, 0x10400000, 0x10000040, 0x00410000, 0x00010040, 0x10010040,
     0x10400000, 0x00000040, 0x10410000, 0x00410040, 0x00000000, 0x10000000, 0x10400040, 0x00010000, 0x00410040}};

typedef struct lit_des {
    uint8_t round_key[16][8]; /* six bits each, in decryption order */
    uint64_t initial[8][256]; /* initial permutation of input byte i with value v */
    uint64_t final[8][256];
} lit_des;

/* Standard permutation: output bit i (1 = most significant) is input bit table[i]. */
static uint64_t lit_des_permute(uint64_t in, unsigned in_bits, const uint8_t *table, unsigned out_bits)
{
    uint64_t out = 0;
    unsigned i;
    for (i = 0; i < out_bits; ++i) out = (out << 1U) | ((in >> (in_bits - table[i])) & 1U);
    return out;
}
static void lit_des_set_key(lit_des *d, const uint8_t key[8])
{
    static const uint8_t ip[64] = {58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4, 62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
                                   57, 49, 41, 33, 25, 17, 9,  1, 59, 51, 43, 35, 27, 19, 11, 3, 61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7};
    static const uint8_t pc1[56] = {57, 49, 41, 33, 25, 17, 9,  1,  58, 50, 42, 34, 26, 18, 10, 2,  59, 51, 43, 35, 27, 19, 11, 3,  60, 52, 44, 36,
                                    63, 55, 47, 39, 31, 23, 15, 7,  62, 54, 46, 38, 30, 22, 14, 6,  61, 53, 45, 37, 29, 21, 13, 5,  28, 20, 12, 4};
    static const uint8_t pc2[48] = {14, 17, 11, 24, 1,  5,  3,  28, 15, 6,  21, 10, 23, 19, 12, 4,  26, 8,  16, 7,  27, 20, 13, 2,
                                    41, 52, 31, 37, 47, 55, 30, 40, 51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32};
    static const uint8_t shifts[16] = {1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1};
    uint8_t inverse[64];
    uint64_t k = 0, cd, sub = 0;
    uint32_t c, e;
    unsigned i, j, v;
    for (i = 0; i < 8; ++i) k = (k << 8U) | key[i];
    cd = lit_des_permute(k, 64, pc1, 56);
    c = (uint32_t)(cd >> 28U);
    e = (uint32_t)(cd & 0x0FFFFFFFU);
    for (i = 0; i < 16; ++i) {
        c = ((c << shifts[i]) | (c >> (28U - shifts[i]))) & 0x0FFFFFFFU;
        e = ((e << shifts[i]) | (e >> (28U - shifts[i]))) & 0x0FFFFFFFU;
        sub = lit_des_permute(((uint64_t)c << 28U) | e, 56, pc2, 48);
        for (j = 0; j < 8; ++j) d->round_key[15U - i][j] = (uint8_t)((sub >> (42U - j * 6U)) & 63U);
    }
    xx_mem_zero(&k, sizeof(k));
    xx_mem_zero(&cd, sizeof(cd));
    xx_mem_zero(&sub, sizeof(sub));
    xx_mem_zero(&c, sizeof(c));
    xx_mem_zero(&e, sizeof(e));
    for (i = 0; i < 64; ++i) inverse[ip[i] - 1U] = (uint8_t)(i + 1U);
    for (i = 0; i < 8; ++i)
        for (v = 0; v < 256; ++v) {
            uint64_t in = (uint64_t)v << (56U - i * 8U);
            d->initial[i][v] = lit_des_permute(in, 64, ip, 64);
            d->final[i][v] = lit_des_permute(in, 64, inverse, 64);
        }
}
static void lit_des_decrypt_block(const lit_des *d, uint8_t *p)
{
    uint64_t x = 0;
    uint32_t l, r;
    unsigned i, j;
    for (i = 0; i < 8; ++i) x ^= d->initial[i][p[i]];
    l = (uint32_t)(x >> 32U);
    r = (uint32_t)x;
    for (i = 0; i < 16; ++i) {
        /* E(R): eight overlapping six-bit groups of R rotated right by one */
        const uint32_t t = (r >> 1U) | (r << 31U);
        const uint8_t *k = d->round_key[i];
        uint32_t f = 0, next;
        for (j = 0; j < 8; ++j) {
            const unsigned turn = (6U + 4U * j) & 31U;
            f |= lit_des_t[j][(((t << turn) | (t >> ((32U - turn) & 31U))) & 63U) ^ k[j]];
        }
        next = l ^ f;
        l = r;
        r = next;
    }
    x = 0;
    for (i = 0; i < 4; ++i) x ^= d->final[i][(r >> (24U - i * 8U)) & 255U] ^ d->final[i + 4U][(l >> (24U - i * 8U)) & 255U];
    for (i = 0; i < 8; ++i) p[i] = (uint8_t)(x >> (56U - i * 8U));
}
/* ECB over the whole blocks of p; a trailing partial block stays as it is. */
static void lit_des_decrypt(const lit_des *d, uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i + 8U <= n; i += 8U) lit_des_decrypt_block(d, p + i);
}
/* Ends the use of a key schedule: the round keys are cleared. */
static void lit_des_clear(lit_des *d)
{
    xx_mem_zero(d->round_key, sizeof(d->round_key));
}
