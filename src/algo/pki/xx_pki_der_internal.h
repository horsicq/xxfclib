/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Small strict DER reader for keys, signatures and their parameters. The pki_oid
 * and pki_ber functions and pki_algorithm_oid() serve the certificate and message
 * readers.
 */
#ifndef XX_PKI_DER_INTERNAL_H
#define XX_PKI_DER_INTERNAL_H
#include "xxfclib/algo/bignum/xx_bignum.h"
#include "xxfclib/algo/x509/xx_x509.h"
#include <stdio.h>
#include <string.h>
typedef struct xx_pki_der {
    const uint8_t *p;
    size_t n;
} xx_pki_der;
static inline bool pki_tlv(xx_pki_der *in, uint8_t tag, xx_pki_der *out)
{
    size_t n, count, i, head = 2;
    if (!in || !out || !in->p || in->n < 2 || in->p[0] != tag) return false;
    n = in->p[1];
    if (n & 128U) {
        count = n & 127U;
        if (!count || count > sizeof(size_t) || count > in->n - 2 || in->p[2] == 0) return false;
        n = 0;
        for (i = 0; i < count; ++i) {
            if (n > (SIZE_MAX >> 8)) return false;
            n = (n << 8) | in->p[2 + i];
        }
        if (n < 128) return false;
        head += count;
    }
    if (n > in->n - head) return false;
    out->p = in->p + head;
    out->n = n;
    in->p += head + n;
    in->n -= head + n;
    return true;
}
static inline bool pki_integer(xx_pki_der *in, xx_bignum *out)
{
    xx_pki_der v;
    if (!pki_tlv(in, 2, &v) || !v.n || (v.p[0] & 128U)) return false;
    if (v.n > 1 && v.p[0] == 0) {
        if (!(v.p[1] & 128U)) return false;
        ++v.p;
        --v.n;
    }
    return xx_bignum_from_be(out, v.p, v.n);
}
static inline bool pki_small_integer(xx_pki_der *in, size_t *out)
{
    xx_pki_der v;
    size_t n = 0, i;
    if (!pki_tlv(in, 2, &v) || !v.n || (v.p[0] & 128U) || v.n > sizeof(size_t) + 1) return false;
    if (v.n > 1 && !v.p[0] && !(v.p[1] & 128U)) return false;
    for (i = 0; i < v.n; ++i) {
        if (n > (SIZE_MAX >> 8)) return false;
        n = (n << 8) | v.p[i];
    }
    *out = n;
    return true;
}
static inline bool pki_rs(const uint8_t *sig, size_t size, bool der, size_t raw_size, xx_bignum *r, xx_bignum *s)
{
    xx_pki_der in = {sig, size}, seq;
    if (!sig) return false;
    if (der) return pki_tlv(&in, 0x30, &seq) && !in.n && pki_integer(&seq, r) && pki_integer(&seq, s) && !seq.n;
    return size == 2 * raw_size && xx_bignum_from_be(r, sig, raw_size) && xx_bignum_from_be(s, sig + raw_size, raw_size);
}
/* In xx_dsa.c. Reads the key of a SubjectPublicKeyInfo, checks it once and
 * verifies the DER signature. params is what follows the algorithm OID, pub the
 * content of the BIT STRING. The key rules are those of YARA-X or of xx_dsa.h. */
bool xx_dsa_internal_verify_spki(xx_pki_der params, xx_pki_der pub, bool yara_rules, const uint8_t *digest, size_t ds, const uint8_t *sig, size_t ss);
/* What becomes a const_oid::ObjectIdentifier in YARA-X 1.23.0: at most 39 bytes,
 * a root below 120, and arcs of up to five bytes, or six if the last is below 16. */
static inline bool pki_oid_valid(const uint8_t *der, size_t size)
{
    size_t i, arc = 0;
    if (!der || !size || size > 39 || der[0] > 119U) return false;
    for (i = 1; i < size; ++i) {
        if (++arc > 5 && der[i] > 15U) return false;
        if (!(der[i] & 128U)) arc = 0;
    }
    return !arc;
}
/* Match const_oid's observed YARA-X 1.23.0 rendering of what it accepts: the
 * arcs wrap at u32. Nonminimal base-128 arcs are canonicalized. Official
 * Windows PE probes pin this. */
static inline bool pki_oid_text(const uint8_t *der, size_t size, char *out, size_t capacity)
{
    size_t i, written;
    int n;
    if (!pki_oid_valid(der, size) || !out || !capacity) return false;
    n = snprintf(out, capacity, "%u.%u", (unsigned)(der[0] / 40U), (unsigned)(der[0] % 40U));
    if (n < 0 || (size_t)n >= capacity) return false;
    written = (size_t)n;
    i = 1U;
    while (i < size) {
        uint32_t arc = 0U;
        uint8_t byte;
        do {
            byte = der[i++];
            arc = (arc << 7U) | (uint32_t)(byte & 0x7fU);
        } while (byte & 0x80U);
        n = snprintf(out + written, capacity - written, ".%u", (unsigned)arc);
        if (n < 0 || (size_t)n >= capacity - written) return false;
        written += (size_t)n;
    }
    return true;
}
/* The dotted OID to select an algorithm by, or "" if there is no exact one.
 * oid_text is a display form: arcs wrap at 32 bits and padding vanishes, so
 * another encoding can read like a known OID. An identifier without DER was
 * filled in by the caller and is taken as it is. */
static inline const char *pki_algorithm_oid(const xx_x509_algorithm_id *alg)
{
    char exact[sizeof(alg->oid_text)];
    bool nonminimal = false;
    if (alg->oid_der_size && (!xx_asn1_oid_to_text(alg->oid_der, alg->oid_der_size, exact, sizeof(exact), &nonminimal) || nonminimal || strcmp(exact, alg->oid_text)))
        return "";
    return alg->oid_text;
}
/* The next element of a message as der-parser, the BER reader of YARA-X, takes it.
 * depth is XX_ASN1_MAX_DEPTH. 1: *out is the element, *data and *size are behind
 * it; 0: the data ends in front of the element or of a part of its length, -1:
 * malformed, or the data ends within a tag of several bytes, cut_content: the data
 * ends within the content. out->header stays NULL if the header is not whole. */
static inline int pki_ber_take(const uint8_t **data, size_t *size, unsigned depth, int cut_content, xx_asn1_tlv *out)
{
    const uint8_t *p = *data;
    size_t left = *size, at = 1U, count;
    uint64_t length = 0U;
    memset(out, 0, sizeof(*out));
    if (left == 0U) return 0;
    out->tag_class = (xx_asn1_class)(p[0] >> 6);
    out->constructed = (p[0] & 0x20U) != 0U;
    out->tag = p[0] & 0x1fU;
    if (out->tag == 0x1fU) {
        out->tag = 0U;
        do {
            if (at == left || at > 5U) return -1;
            out->tag = (out->tag << 7) | (p[at] & 0x7fU);
        } while ((p[at++] & 0x80U) != 0U);
    }
    if (at == left) return 0;
    out->indefinite = p[at] == 0x80U;
    if (p[at] == 0xffU || (out->indefinite && !out->constructed)) return -1;
    count = (p[at] & 0x80U) != 0U ? p[at] & 0x7fU : 0U;
    if (count == 0U && !out->indefinite) length = p[at];
    ++at;
    if (count > left - at) return 0;
    while (count-- != 0U) {
        if ((length >> 56) != 0U) return -1;
        length = (length << 8) | p[at++];
    }
    out->header = p;
    out->header_size = at;
    out->content = p + at;
    left -= at;
    if (depth == 0U) return -1;
    if (out->indefinite) {
        /* up to the first element that has the tag number 0 and no content */
        const uint8_t *next = out->content;
        xx_asn1_tlv child;
        do {
            int status = pki_ber_take(&next, &left, depth - 1U, 0, &child);
            if (status <= 0) return status;
        } while (child.tag != 0U || child.indefinite || child.content_size != 0U);
        out->total_size = (size_t)(next - p);
        out->content_size = out->total_size - at - 2U;
    } else {
        /* more than 4 GiB are malformed, but not in an indefinite form */
        if (length > left) return depth == XX_ASN1_MAX_DEPTH && length > UINT32_MAX ? -1 : cut_content;
        out->content_size = (size_t)length;
        out->total_size = at + out->content_size;
    }
    *data += out->total_size;
    *size -= out->total_size;
    return 1;
}
static inline bool pki_ber_next(xx_asn1_cursor *cursor, xx_asn1_tlv *out)
{
    size_t left;
    if (xx_asn1_cursor_at_end(cursor)) return false;
    left = (size_t)(cursor->limit - cursor->pos);
    return pki_ber_take(&cursor->pos, &left, XX_ASN1_MAX_DEPTH, -1, out) > 0;
}
/* UTF-16, big endian: a high surrogate needs a low one behind it, and a low one
 * never stands alone. */
static inline bool pki_utf16be_valid(const uint8_t *s, size_t size)
{
    size_t i;
    if ((size & 1U) != 0U) return false;
    for (i = 0U; i < size; i += 2U) {
        if ((s[i] & 0xf8U) != 0xd8U) continue;
        if ((s[i] & 0x04U) != 0U || size - i < 4U || (s[i + 2U] & 0xfcU) != 0xdcU) return false;
        i += 2U;
    }
    return true;
}
/* An AlgorithmIdentifier of a message. The first element is the OID, whatever
 * its tag. */
static inline bool pki_ber_algorithm(const xx_asn1_tlv *seq, xx_x509_algorithm_id *out)
{
    xx_asn1_cursor fields;
    xx_asn1_tlv field;
    if (seq->tag != (uint32_t)XX_ASN1_TAG_SEQUENCE || !xx_asn1_cursor_init_span(&fields, seq->content, seq->content_size, 0U) || !pki_ber_next(&fields, &field))
        return false;
    out->oid_der = field.content;
    out->oid_der_size = field.content_size;
    if (!pki_oid_text(out->oid_der, out->oid_der_size, out->oid_text, sizeof(out->oid_text))) memcpy(out->oid_text, "invalid", 8U);
    out->params_der = NULL;
    out->params_der_size = 0U;
    if (!xx_asn1_cursor_at_end(&fields)) {
        if (!pki_ber_next(&fields, &field)) return false;
        out->params_der = field.header;
        out->params_der_size = field.total_size;
    }
    return true;
}
#endif
