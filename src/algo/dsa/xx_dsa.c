/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/algo/dsa/xx_dsa.h"
#include "../pki/xx_pki_der_internal.h"
static bool dsa_range(const xx_dsa_public_key *k, bool yara_rules)
{
    xx_bignum one;
    size_t pb = xx_bignum_bit_length(&k->p), qb = xx_bignum_bit_length(&k->q);
    if (yara_rules) {
        /* YARA-X takes 1024/160, 2048/224, 2048/256 and 3072/256 and counts words of 64 bits.
         * It has no result for a y with more words than p, it panics. */
        size_t pw = (pb + 63U) / 64U, qw = (qb + 63U) / 64U, yw = (xx_bignum_bit_length(&k->y) + 63U) / 64U;
        if ((pw == 16U ? qw != 3U : (pw != 32U && pw != 48U) || qw != 4U) || yw > pw) return false;
    } else if (pb < 1024 || pb > 3072 || (qb != 160 && qb != 224 && qb != 256)) return false;
    if (!(k->p.limbs[0] & 1U) || !(k->q.limbs[0] & 1U)) return false;
    xx_bignum_from_u32(&one, 1);
    return xx_bignum_cmp(&k->g, &one) > 0 && xx_bignum_cmp(&k->g, &k->p) < 0 && xx_bignum_cmp(&k->y, &one) > 0 && (yara_rules || xx_bignum_cmp(&k->y, &k->p) < 0);
}
/* a^q = 1 mod p */
static bool dsa_order_q(const xx_dsa_public_key *k, const xx_bignum *a)
{
    xx_bignum r;
    return xx_bignum_modexp(&r, a, &k->q, &k->p) && r.used == 1U && r.limbs[0] == 1U;
}
static bool dsa_valid(const xx_dsa_public_key *k)
{
    xx_bignum one, t;
    if (!k || !dsa_range(k, false)) return false;
    xx_bignum_from_u32(&one, 1);
    return xx_bignum_sub(&t, &k->p, &one) && xx_bignum_mod(&t, &t, &k->q) && !t.used && dsa_order_q(k, &k->g) && dsa_order_q(k, &k->y);
}
bool xx_dsa_public_key_init(xx_dsa_public_key *key, const uint8_t *p, size_t ps, const uint8_t *q, size_t qs, const uint8_t *g, size_t gs, const uint8_t *y, size_t ys)
{
    xx_dsa_public_key t;
    if (!key || !p || !q || !g || !y || ps > 384 || qs > 32 || gs > 384 || ys > 384 || !xx_bignum_from_be(&t.p, p, ps) || !xx_bignum_from_be(&t.q, q, qs) ||
        !xx_bignum_from_be(&t.g, g, gs) || !xx_bignum_from_be(&t.y, y, ys) || !dsa_valid(&t))
        return false;
    *key = t;
    return true;
}
bool xx_dsa_public_key_from_der(xx_dsa_public_key *key, const uint8_t *params, size_t ps, const uint8_t *pub, size_t ys)
{
    xx_pki_der in = {params, ps}, seq, y = {pub, ys};
    xx_dsa_public_key t;
    if (!key || !pki_tlv(&in, 0x30, &seq) || in.n || !pki_integer(&seq, &t.p) || !pki_integer(&seq, &t.q) || !pki_integer(&seq, &t.g) || seq.n ||
        !pki_integer(&y, &t.y) || y.n || !dsa_valid(&t))
        return false;
    *key = t;
    return true;
}
/* g^a * y^b mod p for odd p, in one run over the bits of both exponents. */
static bool dsa_exp2(xx_bignum *out, const xx_dsa_public_key *k, const xx_bignum *a, const xx_bignum *b)
{
    xx_bignum_mont_context c;
    xx_bignum factor[3], r; /* g, y, g * y */
    size_t i = xx_bignum_bit_length(a), bits = xx_bignum_bit_length(b);
    if (bits < i) bits = i;
    if (!xx_bignum_mont_init(&c, &k->p) || !xx_bignum_mont_import(&factor[0], &k->g, &c) || !xx_bignum_mont_import(&factor[1], &k->y, &c) ||
        !xx_bignum_mont_mul(&factor[2], &factor[0], &factor[1], &c))
        return false;
    r = c.one;
    for (i = bits; i-- != 0U;) {
        unsigned digit = 0U;
        if (i / 32U < a->used) digit |= (a->limbs[i / 32U] >> (i % 32U)) & 1U;
        if (i / 32U < b->used) digit |= ((b->limbs[i / 32U] >> (i % 32U)) & 1U) << 1U;
        if (!xx_bignum_mont_mul(&r, &r, &r, &c) || (digit && !xx_bignum_mont_mul(&r, &r, &factor[digit - 1U], &c))) return false;
    }
    return xx_bignum_mont_export(out, &r, &c);
}
/* The signature equation alone, for a key that has been checked. */
static bool dsa_verify(const xx_dsa_public_key *key, const uint8_t *digest, size_t ds, const uint8_t *sig, size_t ss, bool der)
{
    xx_bignum r, s, z, w, u1, u2, v;
    size_t qb = xx_bignum_bit_length(&key->q);
    if (!pki_rs(sig, ss, der, (qb + 7) / 8, &r, &s) || !r.used || !s.used || xx_bignum_cmp(&r, &key->q) >= 0 || xx_bignum_cmp(&s, &key->q) >= 0) return false;
    if (ds > qb / 8) ds = qb / 8;
    return xx_bignum_from_be(&z, digest, ds) && xx_bignum_modinv(&w, &s, &key->q) && xx_bignum_modmul(&u1, &z, &w, &key->q) && xx_bignum_modmul(&u2, &r, &w, &key->q) &&
           dsa_exp2(&v, key, &u1, &u2) && xx_bignum_mod(&v, &v, &key->q) && !xx_bignum_cmp(&v, &r);
}
bool xx_dsa_verify_digest(const xx_dsa_public_key *key, const uint8_t *digest, size_t ds, const uint8_t *sig, size_t ss, bool der)
{
    return digest && ds && dsa_valid(key) && dsa_verify(key, digest, ds, sig, ss, der);
}
static bool dsa_ber_integer(xx_asn1_cursor *in, xx_bignum *out)
{
    xx_asn1_tlv v;
    const uint8_t *bytes;
    size_t size;
    return xx_asn1_cursor_next(in, &v) && xx_asn1_read_integer(&v, &bytes, &size) && xx_bignum_from_be(out, bytes, size);
}
/* YARA-X takes the integers as unsigned and y modulo p, ignores what follows
 * them and does not check that g has the order q. */
static bool dsa_yara_key(xx_dsa_public_key *k, xx_pki_der params, xx_pki_der pub)
{
    xx_asn1_tlv domain;
    xx_asn1_cursor in, y;
    size_t used;
    return xx_asn1_parse_any_tlv(params.p, params.n, &domain, &used) && xx_asn1_cursor_init_span(&in, domain.content, domain.content_size, 0U) &&
           xx_asn1_cursor_init_span(&y, pub.p, pub.n, 0U) && dsa_ber_integer(&in, &k->p) && dsa_ber_integer(&in, &k->q) && dsa_ber_integer(&in, &k->g) &&
           dsa_ber_integer(&y, &k->y) && dsa_range(k, true) && xx_bignum_mod(&k->y, &k->y, &k->p) && dsa_order_q(k, &k->y);
}
bool xx_dsa_internal_verify_spki(xx_pki_der params, xx_pki_der pub, bool yara_rules, const uint8_t *digest, size_t ds, const uint8_t *sig, size_t ss)
{
    xx_dsa_public_key key;
    return (yara_rules ? dsa_yara_key(&key, params, pub) : xx_dsa_public_key_from_der(&key, params.p, params.n, pub.p, pub.n)) &&
           dsa_verify(&key, digest, ds, sig, ss, true);
}
