/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xxfclib/algo/bignum/xx_bignum.h"
#include <string.h>

/* Montgomery products run on the widest words the compiler can multiply. */
#if defined(__SIZEOF_INT128__)
typedef uint64_t bn_word;
__extension__ typedef unsigned __int128 bn_wide;
#else
typedef uint32_t bn_word;
typedef uint64_t bn_wide;
#endif
#define BN_WORD_LIMBS (sizeof(bn_word) / sizeof(uint32_t))
#define BN_WORD_BITS (sizeof(bn_word) * 8U)
#define BN_MAX_WORDS (XX_BIGNUM_MAX_LIMBS / BN_WORD_LIMBS)

/* The word that starts at limbs[i]; there are zeros behind the used limbs. */
static bn_word bn_word_at(const uint32_t *limbs, size_t used, size_t i)
{
    bn_word w = i < used ? limbs[i] : 0U;
    ++i;
    if (BN_WORD_LIMBS > 1U && i < used) w |= (bn_word)((bn_wide)limbs[i] << 32U);
    return w;
}

static bool bn_valid(const xx_bignum *a)
{
    return a != NULL && a->used <= XX_BIGNUM_MAX_LIMBS && (a->used == 0U || a->limbs[a->used - 1U] != 0U);
}

static void bn_normalize(xx_bignum *a)
{
    while (a->used != 0U && a->limbs[a->used - 1U] == 0U) --a->used;
}

/* Limbs above `used` have no meaning, so results are moved without them. Only
 * limbs[0] is always written, which lets the parity of a zero be read. */
static void bn_set_words(xx_bignum *out, const uint32_t *words, size_t used)
{
    out->limbs[0] = 0U;
    memcpy(out->limbs, words, used * sizeof(uint32_t));
    out->used = used;
}

static void bn_copy(xx_bignum *out, const xx_bignum *in)
{
    if (out != in) bn_set_words(out, in->limbs, in->used);
}

static int bn_words_cmp(const uint32_t *a, const uint32_t *b, size_t n)
{
    while (n != 0U && a[n - 1U] == b[n - 1U]) --n;
    return n == 0U ? 0 : a[n - 1U] > b[n - 1U] ? 1 : -1;
}

/* r -= m, for r >= m or for an r below 2m whose top bit was carried out of the
 * n limbs: the subtraction wraps around to the same result. */
static void bn_words_sub(uint32_t *r, const uint32_t *m, size_t n)
{
    uint64_t borrow = 0U;
    size_t i;
    for (i = 0U; i < n; ++i) {
        uint64_t v = (uint64_t)m[i] + borrow;
        uint32_t old = r[i];
        r[i] = (uint32_t)((uint64_t)old - v);
        borrow = (uint64_t)old < v ? 1U : 0U;
    }
}

static int bn_compare(const xx_bignum *a, const xx_bignum *b)
{
    if (a->used != b->used) return a->used > b->used ? 1 : -1;
    return bn_words_cmp(a->limbs, b->limbs, a->used);
}

bool xx_bignum_init(xx_bignum *out)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));
    return true;
}

bool xx_bignum_from_u32(xx_bignum *out, uint32_t value)
{
    xx_bignum t = {0};
    if (out == NULL) return false;
    t.limbs[0] = value;
    t.used = value != 0U ? 1U : 0U;
    *out = t;
    return true;
}

bool xx_bignum_from_be(xx_bignum *out, const uint8_t *data, size_t size)
{
    xx_bignum t = {0};
    size_t i;
    if (out == NULL || size > XX_BIGNUM_MAX_BYTES || (size != 0U && data == NULL)) return false;
    for (i = 0U; i < size; ++i) t.limbs[i / 4U] |= (uint32_t)data[size - i - 1U] << ((i % 4U) * 8U);
    t.used = (size + 3U) / 4U;
    bn_normalize(&t);
    *out = t;
    return true;
}

size_t xx_bignum_bit_length(const xx_bignum *value)
{
    uint32_t v;
    size_t n;
    if (!bn_valid(value) || value->used == 0U) return 0U;
    n = (value->used - 1U) * 32U;
    v = value->limbs[value->used - 1U];
    while (v != 0U) {
        ++n;
        v >>= 1U;
    }
    return n;
}

bool xx_bignum_to_be(const xx_bignum *value, uint8_t *data, size_t size)
{
    size_t needed, i;
    if (!bn_valid(value) || (size != 0U && data == NULL)) return false;
    needed = (xx_bignum_bit_length(value) + 7U) / 8U;
    if (needed > size) return false;
    /* Read before writing so a caller may export into the value's storage. */
    if (size != 0U) {
        xx_bignum t = *value;
        memset(data, 0, size);
        for (i = 0U; i < needed; ++i) data[size - i - 1U] = (uint8_t)(t.limbs[i / 4U] >> ((i % 4U) * 8U));
    }
    return true;
}

int xx_bignum_cmp(const xx_bignum *a, const xx_bignum *b)
{
    return bn_valid(a) && bn_valid(b) ? bn_compare(a, b) : 0;
}

bool xx_bignum_add(xx_bignum *out, const xx_bignum *a, const xx_bignum *b)
{
    xx_bignum t;
    uint64_t carry = 0U;
    size_t i, n;
    if (out == NULL || !bn_valid(a) || !bn_valid(b)) return false;
    n = a->used > b->used ? a->used : b->used;
    for (i = 0U; i < n; ++i) {
        uint64_t s = carry + (i < a->used ? a->limbs[i] : 0U) + (uint64_t)(i < b->used ? b->limbs[i] : 0U);
        t.limbs[i] = (uint32_t)s;
        carry = s >> 32U;
    }
    t.used = n;
    if (carry != 0U) {
        if (n == XX_BIGNUM_MAX_LIMBS) return false;
        t.limbs[t.used++] = (uint32_t)carry;
    }
    bn_copy(out, &t);
    return true;
}

bool xx_bignum_sub(xx_bignum *out, const xx_bignum *a, const xx_bignum *b)
{
    xx_bignum t;
    uint64_t borrow = 0U;
    size_t i;
    if (out == NULL || !bn_valid(a) || !bn_valid(b) || bn_compare(a, b) < 0) return false;
    for (i = 0U; i < a->used; ++i) {
        uint64_t v = (uint64_t)(i < b->used ? b->limbs[i] : 0U) + borrow;
        t.limbs[i] = (uint32_t)((uint64_t)a->limbs[i] - v);
        borrow = (uint64_t)a->limbs[i] < v ? 1U : 0U;
    }
    t.used = a->used;
    bn_normalize(&t);
    bn_copy(out, &t);
    return true;
}

bool xx_bignum_mul(xx_bignum *out, const xx_bignum *a, const xx_bignum *b)
{
    uint32_t words[XX_BIGNUM_MAX_LIMBS * 2U + 1U];
    size_t i, j, n;
    if (out == NULL || !bn_valid(a) || !bn_valid(b)) return false;
    n = a->used + b->used;
    memset(words, 0, (n + 1U) * sizeof(uint32_t));
    for (i = 0U; i < a->used; ++i) {
        uint64_t carry = 0U;
        for (j = 0U; j < b->used; ++j) {
            uint64_t v = (uint64_t)a->limbs[i] * b->limbs[j] + words[i + j] + carry;
            words[i + j] = (uint32_t)v;
            carry = v >> 32U;
        }
        words[i + b->used] = (uint32_t)carry;
    }
    while (n != 0U && words[n - 1U] == 0U) --n;
    if (n > XX_BIGNUM_MAX_LIMBS) return false;
    bn_set_words(out, words, n);
    return true;
}

bool xx_bignum_divmod(xx_bignum *quotient, xx_bignum *remainder, const xx_bignum *a, const xx_bignum *b)
{
    xx_bignum q;
    uint32_t words[XX_BIGNUM_MAX_LIMBS + 1U];
    size_t bits, below, n = 0U, i;
    if ((quotient == NULL && remainder == NULL) || (quotient != NULL && quotient == remainder) || !bn_valid(a) || !bn_valid(b) || b->used == 0U) return false;
    memset(q.limbs, 0, a->used * sizeof(uint32_t));
    /* As long as the leading bits of a are fewer than those of b the quotient
     * stays zero: start with them in the remainder. */
    bits = xx_bignum_bit_length(a);
    below = xx_bignum_bit_length(b) - 1U;
    bits = bits > below ? bits - below : 0U;
    words[0] = 0U;
    for (i = bits / 32U; i < a->used; ++i) {
        uint64_t pair = a->limbs[i];
        if (i + 1U < a->used) pair |= (uint64_t)a->limbs[i + 1U] << 32U;
        words[n++] = (uint32_t)(pair >> (bits % 32U));
    }
    while (n != 0U && words[n - 1U] == 0U) --n;
    while (bits != 0U) {
        uint32_t carry;
        bool ge;
        --bits;
        carry = (a->limbs[bits / 32U] >> (bits % 32U)) & 1U;
        for (i = 0U; i < n; ++i) {
            uint32_t next = words[i] >> 31U;
            words[i] = (words[i] << 1U) | carry;
            carry = next;
        }
        if (carry != 0U) words[n++] = carry;
        ge = n > b->used;
        if (n == b->used) {
            i = n;
            while (i != 0U && words[i - 1U] == b->limbs[i - 1U]) --i;
            ge = i == 0U || words[i - 1U] > b->limbs[i - 1U];
        }
        if (ge) {
            uint64_t borrow = 0U;
            for (i = 0U; i < n; ++i) {
                uint64_t v = (uint64_t)(i < b->used ? b->limbs[i] : 0U) + borrow;
                uint32_t old = words[i];
                words[i] = (uint32_t)((uint64_t)old - v);
                borrow = (uint64_t)old < v ? 1U : 0U;
            }
            while (n != 0U && words[n - 1U] == 0U) --n;
            q.limbs[bits / 32U] |= (uint32_t)1U << (bits % 32U);
        }
    }
    q.used = a->used;
    bn_normalize(&q);
    if (quotient != NULL) bn_copy(quotient, &q);
    if (remainder != NULL) bn_set_words(remainder, words, n);
    return true;
}

bool xx_bignum_mod(xx_bignum *out, const xx_bignum *a, const xx_bignum *modulus)
{
    if (out == NULL || !bn_valid(a) || !bn_valid(modulus) || modulus->used == 0U) return false;
    if (bn_compare(a, modulus) < 0) {
        bn_copy(out, a);
        return true;
    }
    return xx_bignum_divmod(NULL, out, a, modulus);
}

/* a itself when it is below the modulus, else its remainder in *space. NULL
 * when a value is invalid. */
static const xx_bignum *bn_reduce(xx_bignum *space, const xx_bignum *a, const xx_bignum *modulus)
{
    if (!bn_valid(a) || !bn_valid(modulus) || modulus->used == 0U) return NULL;
    if (bn_compare(a, modulus) < 0) return a;
    return xx_bignum_divmod(NULL, space, a, modulus) ? space : NULL;
}

/* out = a + b mod m, or a - b mod m, for a, b < m. */
static void bn_add_reduced(xx_bignum *out, const xx_bignum *a, const xx_bignum *b, const xx_bignum *m, bool subtract)
{
    uint32_t r[XX_BIGNUM_MAX_LIMBS];
    uint64_t carry = 0U;
    size_t i, n = m->used;
    r[0] = 0U;
    if (subtract) {
        for (i = 0U; i < n; ++i) {
            uint64_t v = (uint64_t)(i < b->used ? b->limbs[i] : 0U) + carry;
            uint32_t x = i < a->used ? a->limbs[i] : 0U;
            r[i] = (uint32_t)((uint64_t)x - v);
            carry = (uint64_t)x < v ? 1U : 0U;
        }
        if (carry != 0U) {
            carry = 0U;
            for (i = 0U; i < n; ++i) {
                carry += (uint64_t)r[i] + m->limbs[i];
                r[i] = (uint32_t)carry;
                carry >>= 32U;
            }
        }
    } else {
        for (i = 0U; i < n; ++i) {
            carry += (uint64_t)(i < a->used ? a->limbs[i] : 0U) + (i < b->used ? b->limbs[i] : 0U);
            r[i] = (uint32_t)carry;
            carry >>= 32U;
        }
        if (carry != 0U || bn_words_cmp(r, m->limbs, n) >= 0) bn_words_sub(r, m->limbs, n);
    }
    bn_set_words(out, r, n);
    bn_normalize(out);
}

bool xx_bignum_modadd(xx_bignum *out, const xx_bignum *a, const xx_bignum *b, const xx_bignum *modulus)
{
    xx_bignum ar, br;
    if (out == NULL || (a = bn_reduce(&ar, a, modulus)) == NULL || (b = bn_reduce(&br, b, modulus)) == NULL) return false;
    bn_add_reduced(out, a, b, modulus, false);
    return true;
}

bool xx_bignum_modsub(xx_bignum *out, const xx_bignum *a, const xx_bignum *b, const xx_bignum *modulus)
{
    xx_bignum ar, br;
    if (out == NULL || (a = bn_reduce(&ar, a, modulus)) == NULL || (b = bn_reduce(&br, b, modulus)) == NULL) return false;
    bn_add_reduced(out, a, b, modulus, true);
    return true;
}

bool xx_bignum_modmul(xx_bignum *out, const xx_bignum *a, const xx_bignum *b, const xx_bignum *modulus)
{
    xx_bignum ar, br, product, r;
    size_t i, bits;
    if (out == NULL || !xx_bignum_mod(&ar, a, modulus) || !xx_bignum_mod(&br, b, modulus)) return false;
    if (xx_bignum_mul(&product, &ar, &br)) return xx_bignum_mod(out, &product, modulus);
    /* Full-width multiplication still works when its unreduced product cannot
     * fit in the public capacity. No temporary allocation is needed. */
    if (xx_bignum_bit_length(&ar) < xx_bignum_bit_length(&br)) {
        product = ar;
        ar = br;
        br = product;
    }
    xx_bignum_init(&r);
    bits = xx_bignum_bit_length(&br);
    for (i = 0U; i < bits; ++i) {
        if (((br.limbs[i / 32U] >> (i % 32U)) & 1U) != 0U) bn_add_reduced(&r, &r, &ar, modulus, false);
        if (i + 1U < bits) bn_add_reduced(&ar, &ar, &ar, modulus, false);
    }
    *out = r;
    return true;
}

static bool bn_mont_valid(const xx_bignum_mont_context *c)
{
    return c != NULL && c->initialized && bn_valid(&c->modulus) && c->modulus.used != 0U && c->limbs == c->modulus.used && (c->modulus.limbs[0] & 1U) != 0U &&
           !(c->modulus.used == 1U && c->modulus.limbs[0] == 1U) && (uint32_t)((uint64_t)c->modulus.limbs[0] * c->n0) == UINT32_MAX && bn_valid(&c->rr) &&
           bn_compare(&c->rr, &c->modulus) < 0 && bn_valid(&c->one) && bn_compare(&c->one, &c->modulus) < 0;
}

/* The Montgomery product r = a * b / 2^(32 * n) mod m for a, b < m, which are
 * given with their used limbs; n0 is -1 / m mod 2^32. r may be a or b. */
static void bn_mont_product(uint32_t *r, const uint32_t *a, size_t a_used, const uint32_t *b, size_t b_used, const uint32_t *m, size_t n, uint32_t n0)
{
    bn_word bw[BN_MAX_WORDS], mw[BN_MAX_WORDS], t[BN_MAX_WORDS + 1U], inverse = n0;
    size_t words = (n + BN_WORD_LIMBS - 1U) / BN_WORD_LIMBS, spare = words * BN_WORD_LIMBS - n, i, j;
    for (i = 0U; i < words; ++i) {
        bw[i] = bn_word_at(b, b_used, i * BN_WORD_LIMBS);
        mw[i] = bn_word_at(m, n, i * BN_WORD_LIMBS);
        t[i] = 0U;
    }
    t[words] = 0U;
    inverse *= 2U + mw[0] * inverse; /* a Newton step, from 32 bits to 64 */
    for (i = 0U; i < words; ++i) {
        /* The loop divides by whole words. With an odd n that is 2^32 too much,
         * so a is read moved up by the spare limb (index -1 reads as zero). */
        bn_word x = bn_word_at(a, a_used, i * BN_WORD_LIMBS - spare), factor;
        bn_wide product = (bn_wide)x * bw[0] + t[0], reduction;
        factor = (bn_word)product * inverse;
        reduction = ((bn_wide)factor * mw[0] + (bn_word)product) >> BN_WORD_BITS;
        product >>= BN_WORD_BITS;
        for (j = 1U; j < words; ++j) {
            product += (bn_wide)x * bw[j] + t[j];
            reduction += (bn_wide)factor * mw[j] + (bn_word)product;
            t[j - 1U] = (bn_word)reduction;
            product >>= BN_WORD_BITS;
            reduction >>= BN_WORD_BITS;
        }
        product += reduction + t[words];
        t[words - 1U] = (bn_word)product;
        t[words] = (bn_word)(product >> BN_WORD_BITS);
    }
    /* t is below 2m */
    for (i = 0U; i < n; ++i) r[i] = (uint32_t)(t[i / BN_WORD_LIMBS] >> (i % BN_WORD_LIMBS * 32U));
    if ((uint32_t)(t[n / BN_WORD_LIMBS] >> (n % BN_WORD_LIMBS * 32U)) != 0U || bn_words_cmp(r, m, n) >= 0) bn_words_sub(r, m, n);
}

bool xx_bignum_mont_mul(xx_bignum *out, const xx_bignum *a, const xx_bignum *b, const xx_bignum_mont_context *c)
{
    if (out == NULL || !bn_mont_valid(c) || !bn_valid(a) || !bn_valid(b) || bn_compare(a, &c->modulus) >= 0 || bn_compare(b, &c->modulus) >= 0) return false;
    bn_mont_product(out->limbs, a->limbs, a->used, b->limbs, b->used, c->modulus.limbs, c->limbs, c->n0);
    out->used = c->limbs;
    bn_normalize(out);
    return true;
}

/* r = 2r mod m in place, for r < m; both are n words (r zero-padded). */
static void bn_words_double_mod(uint32_t *r, const uint32_t *m, size_t n)
{
    uint32_t carry = 0U;
    size_t i;
    for (i = 0U; i < n; ++i) {
        uint32_t next = r[i] >> 31U;
        r[i] = (r[i] << 1U) | carry;
        carry = next;
    }
    if (carry != 0U || bn_words_cmp(r, m, n) >= 0) bn_words_sub(r, m, n);
}

bool xx_bignum_mont_init(xx_bignum_mont_context *context, const xx_bignum *modulus)
{
    xx_bignum_mont_context c;
    uint32_t r[XX_BIGNUM_MAX_LIMBS];
    uint32_t inverse = 1U;
    size_t i, n, odd, squarings = 0U;
    if (context == NULL || !bn_valid(modulus) || modulus->used == 0U || (modulus->limbs[0] & 1U) == 0U || (modulus->used == 1U && modulus->limbs[0] == 1U)) return false;
    memset(&c, 0, sizeof(c));
    c.modulus = *modulus;
    c.limbs = n = modulus->used;
    for (i = 0U; i < 5U; ++i) inverse *= 2U - modulus->limbs[0] * inverse;
    c.n0 = 0U - inverse;
    /* one = R mod m, R = 2^(32n). With the top bit of m set, R / 2 < m < R
     * and R mod m = R - m, the n-word negation of m; otherwise double 1. */
    if ((modulus->limbs[n - 1U] & 0x80000000U) != 0U) {
        uint64_t borrow = 0U;
        for (i = 0U; i < n; ++i) {
            uint64_t v = (uint64_t)modulus->limbs[i] + borrow;
            r[i] = (uint32_t)(0U - v);
            borrow = v != 0U ? 1U : 0U;
        }
    } else {
        memset(r, 0, n * sizeof(uint32_t));
        r[0] = 1U;
        for (i = 0U; i < n * 32U; ++i) bn_words_double_mod(r, modulus->limbs, n);
    }
    memcpy(c.one.limbs, r, n * sizeof(uint32_t));
    c.one.used = n;
    bn_normalize(&c.one);
    /* rr = R^2 mod m is the Montgomery form of 2^(32n). Doubling the form of
     * 2^k gives that of 2^(k+1); squaring it gives that of 2^(2k). Split 32n
     * into its odd part (doublings of one) and power of two (squarings). */
    odd = n * 32U;
    while ((odd & 1U) == 0U) {
        odd >>= 1U;
        ++squarings;
    }
    for (i = 0U; i < odd; ++i) bn_words_double_mod(r, modulus->limbs, n);
    for (i = 0U; i < squarings; ++i) bn_mont_product(r, r, n, r, n, modulus->limbs, n, c.n0);
    memcpy(c.rr.limbs, r, n * sizeof(uint32_t));
    c.rr.used = n;
    bn_normalize(&c.rr);
    c.initialized = true;
    *context = c;
    return true;
}

bool xx_bignum_mont_import(xx_bignum *out, const xx_bignum *value, const xx_bignum_mont_context *context)
{
    xx_bignum reduced;
    if (out == NULL || !bn_mont_valid(context) || !xx_bignum_mod(&reduced, value, &context->modulus)) return false;
    return xx_bignum_mont_mul(out, &reduced, &context->rr, context);
}

bool xx_bignum_mont_export(xx_bignum *out, const xx_bignum *value, const xx_bignum_mont_context *context)
{
    xx_bignum one;
    xx_bignum_from_u32(&one, 1U);
    return xx_bignum_mont_mul(out, value, &one, context);
}

bool xx_bignum_modexp(xx_bignum *out, const xx_bignum *base, const xx_bignum *exponent, const xx_bignum *modulus)
{
    xx_bignum r, b;
    size_t bits;
    if (out == NULL || !bn_valid(base) || !bn_valid(exponent) || !bn_valid(modulus) || modulus->used == 0U) return false;
    if (modulus->used == 1U && modulus->limbs[0] == 1U) return xx_bignum_init(out);
    bits = xx_bignum_bit_length(exponent);
    if ((modulus->limbs[0] & 1U) != 0U) {
        xx_bignum_mont_context c;
        if (!xx_bignum_mont_init(&c, modulus) || !xx_bignum_mont_import(&b, base, &c)) return false;
        r = c.one;
        if (bits != 0U) {
            r = b;
            --bits;
        }
        while (bits != 0U) {
            --bits;
            if (!xx_bignum_mont_mul(&r, &r, &r, &c)) return false;
            if (((exponent->limbs[bits / 32U] >> (bits % 32U)) & 1U) != 0U && !xx_bignum_mont_mul(&r, &r, &b, &c)) return false;
        }
        return xx_bignum_mont_export(out, &r, &c);
    }
    xx_bignum_from_u32(&r, 1U);
    if (!xx_bignum_mod(&b, base, modulus)) return false;
    while (bits != 0U) {
        --bits;
        if (!xx_bignum_modmul(&r, &r, &r, modulus)) return false;
        if (((exponent->limbs[bits / 32U] >> (bits % 32U)) & 1U) != 0U && !xx_bignum_modmul(&r, &r, &b, modulus)) return false;
    }
    *out = r;
    return true;
}

bool xx_bignum_modinv(xx_bignum *out, const xx_bignum *a, const xx_bignum *modulus)
{
    xx_bignum r, next_r, t = {0}, next_t, q, remainder, product, coefficient;
    if (out == NULL || !bn_valid(modulus) || modulus->used == 0U || (modulus->used == 1U && modulus->limbs[0] == 1U) || !xx_bignum_mod(&next_r, a, modulus)) return false;
    r = *modulus;
    xx_bignum_from_u32(&next_t, 1U);
    while (next_r.used != 0U) {
        if (!xx_bignum_divmod(&q, &remainder, &r, &next_r) || !xx_bignum_modmul(&product, &q, &next_t, modulus) || !xx_bignum_modsub(&coefficient, &t, &product, modulus))
            return false;
        bn_copy(&r, &next_r);
        bn_copy(&next_r, &remainder);
        bn_copy(&t, &next_t);
        bn_copy(&next_t, &coefficient);
    }
    if (r.used != 1U || r.limbs[0] != 1U) return false;
    *out = t;
    return true;
}
