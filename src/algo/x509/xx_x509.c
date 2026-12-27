/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xxfclib/algo/x509/xx_x509.h"
#include "xxfclib/memory/xx_memory.h"
#include "../pki/xx_pki_der_internal.h"

#include <string.h>

#define XX_X509_OID_RSASSA_PSS "1.2.840.113549.1.1.10"

/* Check only headers actually decoded by the X.509 schema. AttributeValue
 * and AlgorithmIdentifier parameters are ANY: their content stays opaque,
 * even when their constructed bit is set (x509-parser behaves the same). */
static bool x509_cursor_next_ex(xx_asn1_cursor *cursor, xx_asn1_tlv *out, bool *nonminimal)
{
    size_t used, size, i = 1U;
    if (!cursor || !out || xx_asn1_cursor_at_end(cursor)) return false;
    size = (size_t)(cursor->limit - cursor->pos);
    /* An indefinite length is refused before its end is looked for: that takes
     * as long as reading the rest of the data. */
    if ((cursor->pos[0] & 0x1FU) == 0x1FU) {
        while (i < size && i < 6U && (cursor->pos[i++] & 0x80U) != 0U) {
        }
    }
    if (i < size && cursor->pos[i] == 0x80U) return false;
    if (!xx_asn1_parse_any_tlv_ex(cursor->pos, size, cursor->depth, out, &used, nonminimal) || out->indefinite) return false;
    cursor->pos += used;
    return true;
}

/* x509-parser takes padded tags and lengths. */
static bool x509_cursor_next(xx_asn1_cursor *cursor, xx_asn1_tlv *out)
{
    return x509_cursor_next_ex(cursor, out, NULL);
}

/* x509-parser's explicit Extensions parser uses the wrapper header but
 * consumes the inner SEQUENCE from the parent span, ignoring wrapper length. */
static bool x509_extensions_wrapper(xx_asn1_cursor *cursor, xx_asn1_tlv *out)
{
    const uint8_t *p = cursor->pos;
    size_t available = (size_t)(cursor->limit - p), head = 1U, used;
    uint32_t tag = p[0] & 0x1fU;
    xx_asn1_tlv sequence;
    if (tag == 0x1fU) { /* as in xx_asn1.c: up to five bytes, of which 32 bits count */
        tag = 0U;
        do {
            if (head == available || head == 6U) return false;
            tag = (tag << 7) | (uint32_t)(p[head] & 0x7fU);
        } while ((p[head++] & 0x80U) != 0U);
    }
    if (tag != 3U || head == available) return false;
    if (p[head] & 0x80U) {
        size_t count = p[head] & 0x7fU;
        uint64_t length = 0U;
        if (count == 0U || count == 0x7fU || count >= available - head) return false;
        while (count-- != 0U) {
            if ((length >> 56) != 0U) return false; /* more than 64 bits */
            length = (length << 8) | p[++head];
        }
    }
    ++head;
    if (!xx_asn1_parse_any_tlv_ex(p + head, available - head, cursor->depth + 1U, &sequence, &used, NULL) || sequence.indefinite) return false;
    memset(out, 0, sizeof(*out));
    out->header = p;
    out->header_size = head;
    out->content = p + head;
    out->content_size = used;
    out->total_size = head + used;
    out->tag_class = XX_ASN1_CLASS_CONTEXT;
    out->constructed = true;
    out->tag = 3U;
    cursor->pos += head + used;
    return true;
}

/* AlgorithmIdentifier ::= SEQUENCE { algorithm OBJECT IDENTIFIER, parameters ANY DEFINED BY algorithm OPTIONAL } */
bool xx_x509_parse_algorithm_identifier(const xx_asn1_tlv *seq, xx_x509_algorithm_id *out)
{
    xx_asn1_cursor cursor;
    xx_asn1_tlv oid_tlv, params_tlv;

    if (!seq || !out || !xx_asn1_is_universal(seq, (uint32_t)XX_ASN1_TAG_SEQUENCE) || !seq->constructed) return false;
    if (!xx_asn1_cursor_init(&cursor, seq, 1U)) return false;
    if (!xx_asn1_cursor_next(&cursor, &oid_tlv)) return false;
    if (!xx_asn1_read_oid_raw(&oid_tlv, &out->oid_der, &out->oid_der_size)) return false;
    if (!pki_oid_text(out->oid_der, out->oid_der_size, out->oid_text, sizeof(out->oid_text))) memcpy(out->oid_text, "invalid", 8U);

    if (xx_asn1_cursor_at_end(&cursor)) {
        out->params_der = NULL;
        out->params_der_size = 0U;
        return true;
    }
    if (!xx_asn1_cursor_next(&cursor, &params_tlv)) return false;
    out->params_der = params_tlv.header;
    out->params_der_size = params_tlv.total_size;
    return true;
}

static bool x509_parse_algorithm_identifier(const xx_asn1_tlv *seq, xx_x509_algorithm_id *out)
{
    xx_asn1_cursor fields;
    xx_asn1_tlv oid, parameters;
    if (!seq || !out || seq->tag != XX_ASN1_TAG_SEQUENCE || !xx_asn1_cursor_init_span(&fields, seq->content, seq->content_size, 1U) || !x509_cursor_next(&fields, &oid) ||
        oid.constructed)
        return false;
    /* x509-parser takes any primitive element as the OID. */
    out->oid_der = oid.content;
    out->oid_der_size = oid.content_size;
    if (!pki_oid_text(out->oid_der, out->oid_der_size, out->oid_text, sizeof(out->oid_text))) memcpy(out->oid_text, "invalid", 8U);
    out->params_der = NULL;
    out->params_der_size = 0U;
    if (!xx_asn1_cursor_at_end(&fields)) {
        if (!x509_cursor_next(&fields, &parameters)) return false;
        out->params_der = parameters.header;
        out->params_der_size = parameters.total_size;
    }
    return true;
}

static bool require_sequence(const xx_asn1_tlv *tlv)
{
    return tlv != NULL && xx_asn1_is_universal(tlv, (uint32_t)XX_ASN1_TAG_SEQUENCE) && tlv->constructed;
}

/* x509-parser compares only the number of a tag: a value that has the expected
 * one gets the class and the form of the type here. */
static bool x509_expect(xx_asn1_tlv *tlv, uint32_t number)
{
    if (tlv->tag != number) return false;
    tlv->tag_class = XX_ASN1_CLASS_UNIVERSAL;
    tlv->constructed = number == (uint32_t)XX_ASN1_TAG_SEQUENCE;
    return true;
}

/* x509-parser wants the unused bits to be zero and does not limit their number,
 * so a last byte that is zero may have all eight of them. */
static bool x509_read_bit_string(const xx_asn1_tlv *tlv, unsigned *unused_bits, const uint8_t **bytes, size_t *size)
{
    if (tlv->tag != XX_ASN1_TAG_BIT_STRING || tlv->constructed || tlv->content_size == 0U) return false;
    *unused_bits = tlv->content[0];
    *bytes = tlv->content + 1;
    *size = tlv->content_size - 1U;
    return *unused_bits == 0U || (*unused_bits <= 8U && *size != 0U && ((*bytes)[*size - 1U] & ((1U << *unused_bits) - 1U)) == 0U);
}

bool xx_x509_parse_certificate(const uint8_t *der, size_t size, xx_x509_certificate *out)
{
    xx_asn1_tlv cert_seq, tbs_seq, sig_alg_seq, sig_tlv;
    xx_asn1_cursor outer_cursor, tbs_cursor;
    size_t used;

    if (!der || !out) return false;
    memset(out, 0, sizeof(*out));

    if (!xx_asn1_parse_tlv_ex(der, size, 0U, &cert_seq, &used, NULL) || used != size || cert_seq.indefinite) return false;
    if (!x509_expect(&cert_seq, XX_ASN1_TAG_SEQUENCE)) return false;
    out->der = cert_seq.header;
    out->der_size = cert_seq.total_size;

    if (!xx_asn1_cursor_init(&outer_cursor, &cert_seq, 1U)) return false;

    if (!x509_cursor_next(&outer_cursor, &tbs_seq) || !x509_expect(&tbs_seq, XX_ASN1_TAG_SEQUENCE)) return false;
    out->tbs_der = tbs_seq.header;
    out->tbs_der_size = tbs_seq.total_size;

    if (!x509_cursor_next(&outer_cursor, &sig_alg_seq)) return false;
    if (!x509_parse_algorithm_identifier(&sig_alg_seq, &out->signature_alg)) return false;

    if (!x509_cursor_next(&outer_cursor, &sig_tlv)) return false;
    if (!x509_read_bit_string(&sig_tlv, &out->signature_unused_bits, &out->signature, &out->signature_size)) return false;
    /* x509-parser ignores remaining bytes inside the Certificate wrapper. */

    /* --- TBSCertificate --- */
    if (!xx_asn1_cursor_init(&tbs_cursor, &tbs_seq, 1U)) return false;
    {
        xx_asn1_tlv field;
        if (!x509_cursor_next(&tbs_cursor, &field)) return false;
        if (field.tag_class == XX_ASN1_CLASS_CONTEXT && field.tag == 0U) {
            /* [0] EXPLICIT Version DEFAULT v1 */
            xx_asn1_cursor vcur;
            xx_asn1_tlv vint;
            int64_t v;
            if (!xx_asn1_cursor_init_span(&vcur, field.content, field.content_size, 2U)) return false;
            if (!x509_cursor_next(&vcur, &vint) || vint.constructed || !x509_expect(&vint, XX_ASN1_TAG_INTEGER) || !xx_asn1_read_int64(&vint, &v) || v < 0 ||
                v > (int64_t)UINT32_MAX)
                return false;
            if (vint.content_size > 1U && vint.content[0] == 0U && !(vint.content[1] & 0x80U)) return false; /* not minimal */
            out->version = v;
            if (!pki_ber_next(&tbs_cursor, &field)) return false; /* now serialNumber, which x509-parser reads as BER */
        } else {
            out->version = 0; /* DEFAULT */
        }
        if (field.tag != XX_ASN1_TAG_INTEGER) return false;
        out->serial = field.content;
        out->serial_size = field.content_size;
    }
    {
        xx_asn1_tlv sig_alg_in_tbs;
        if (!x509_cursor_next(&tbs_cursor, &sig_alg_in_tbs)) return false;
        if (!x509_parse_algorithm_identifier(&sig_alg_in_tbs, &out->tbs_signature_alg)) return false;
        out->signature_algorithms_match =
            sig_alg_in_tbs.total_size == sig_alg_seq.total_size && memcmp(sig_alg_in_tbs.header, sig_alg_seq.header, sig_alg_seq.total_size) == 0;
    }
    {
        xx_asn1_tlv issuer_tlv;
        if (!x509_cursor_next(&tbs_cursor, &issuer_tlv) || issuer_tlv.tag != XX_ASN1_TAG_SEQUENCE) return false;
        out->issuer.der = issuer_tlv.header;
        out->issuer.der_size = issuer_tlv.total_size;
    }
    {
        xx_asn1_tlv validity_seq, nb, na;
        xx_asn1_cursor vcur;
        if (!x509_cursor_next(&tbs_cursor, &validity_seq) || !x509_expect(&validity_seq, XX_ASN1_TAG_SEQUENCE)) return false;
        if (!xx_asn1_cursor_init(&vcur, &validity_seq, 2U)) return false;
        if (!x509_cursor_next(&vcur, &nb) || !x509_expect(&nb, nb.tag) || !xx_asn1_read_time(&nb, &out->validity.not_before)) return false;
        if (!x509_cursor_next(&vcur, &na) || !x509_expect(&na, na.tag) || !xx_asn1_read_time(&na, &out->validity.not_after)) return false;
    }
    {
        xx_asn1_tlv subject_tlv;
        if (!x509_cursor_next(&tbs_cursor, &subject_tlv) || subject_tlv.tag != XX_ASN1_TAG_SEQUENCE) return false;
        out->subject.der = subject_tlv.header;
        out->subject.der_size = subject_tlv.total_size;
    }
    {
        xx_asn1_tlv spki_tlv, key_alg, bits;
        xx_asn1_cursor spki_cursor;
        xx_x509_algorithm_id key_alg_id;
        const uint8_t *key_bytes;
        size_t key_size;
        unsigned unused_bits;
        if (!x509_cursor_next(&tbs_cursor, &spki_tlv) || !x509_expect(&spki_tlv, XX_ASN1_TAG_SEQUENCE)) return false;
        if (!xx_asn1_cursor_init(&spki_cursor, &spki_tlv, 2U) || !x509_cursor_next(&spki_cursor, &key_alg) || !x509_parse_algorithm_identifier(&key_alg, &key_alg_id) ||
            !x509_cursor_next(&spki_cursor, &bits) || !x509_read_bit_string(&bits, &unused_bits, &key_bytes, &key_size))
            return false; /* x509-parser retains short keys and ignores SPKI remainder. */
        out->spki_der = spki_tlv.header;
        out->spki_der_size = spki_tlv.total_size;
    }

    /* Optional: issuerUniqueID [1], subjectUniqueID [2], extensions [3] EXPLICIT.
     * x509-parser takes them whatever the version says. */
    {
        uint32_t previous_tag = 0U;
        while (!xx_asn1_cursor_at_end(&tbs_cursor)) {
            xx_asn1_tlv opt;
            if (!x509_extensions_wrapper(&tbs_cursor, &opt) && !x509_cursor_next(&tbs_cursor, &opt)) return false;
            if (opt.tag_class != XX_ASN1_CLASS_CONTEXT || opt.tag < 1U || opt.tag > 3U || opt.tag <= previous_tag) return false;
            previous_tag = opt.tag;
            if (opt.tag == 3U) {
                xx_asn1_cursor ecur;
                xx_asn1_tlv ext_seq;
                if (!xx_asn1_cursor_init(&ecur, &opt, 2U)) return false;
                if (!x509_cursor_next(&ecur, &ext_seq) || !xx_asn1_cursor_at_end(&ecur)) return false;
                if (!x509_expect(&ext_seq, XX_ASN1_TAG_SEQUENCE)) return false;
                out->extensions_der = ext_seq.content;
                out->extensions_der_size = ext_seq.content_size;
                out->has_extensions = true;
                {
                    xx_asn1_cursor extensions;
                    if (!xx_x509_extensions_begin(out, &extensions)) return false;
                    while (!xx_asn1_cursor_at_end(&extensions)) {
                        xx_x509_extension extension;
                        if (!xx_x509_extensions_next(&extensions, &extension)) return false;
                    }
                }
            } else if (opt.content_size == 0U) return false; /* Unique IDs are not surfaced by this view. */
        }
    }
    return true;
}

/* ----------------------------------------------------------------------- */
/* Names                                                                    */
/* ----------------------------------------------------------------------- */

bool xx_x509_name_rdns_begin(const xx_x509_name *name, xx_asn1_cursor *cursor)
{
    xx_asn1_tlv tlv;
    size_t used;
    if (!name || !cursor) return false;
    if (!xx_asn1_parse_tlv(name->der, name->der_size, &tlv, &used) || used != name->der_size) return false;
    if (tlv.tag != XX_ASN1_TAG_SEQUENCE) return false;
    return xx_asn1_cursor_init_span(cursor, tlv.content, tlv.content_size, 1U);
}

bool xx_x509_name_rdns_next(xx_asn1_cursor *cursor, xx_asn1_tlv *out_rdn_set)
{
    if (!x509_cursor_next(cursor, out_rdn_set)) return false;
    return out_rdn_set->tag == XX_ASN1_TAG_SET;
}

bool xx_x509_rdn_attrs_begin(const xx_asn1_tlv *rdn_set, xx_asn1_cursor *cursor)
{
    if (!rdn_set || rdn_set->tag != XX_ASN1_TAG_SET || rdn_set->content_size == 0U) return false;
    return xx_asn1_cursor_init_span(cursor, rdn_set->content, rdn_set->content_size, 2U);
}

static bool x509_attribute_next(xx_asn1_cursor *cursor, xx_asn1_tlv *oid_tlv, xx_asn1_tlv *value_tlv)
{
    xx_asn1_tlv attr_seq;
    xx_asn1_cursor attr_cursor;

    if (!x509_cursor_next(cursor, &attr_seq)) return false;
    if (attr_seq.tag != XX_ASN1_TAG_SEQUENCE) return false;
    if (!xx_asn1_cursor_init_span(&attr_cursor, attr_seq.content, attr_seq.content_size, 3U)) return false;
    return x509_cursor_next(&attr_cursor, oid_tlv) && !oid_tlv->constructed && x509_cursor_next(&attr_cursor, value_tlv);
}

bool xx_x509_rdn_attrs_next(xx_asn1_cursor *cursor, xx_x509_rdn_attr *out)
{
    xx_asn1_tlv oid_tlv, value_tlv;

    if (!out || !x509_attribute_next(cursor, &oid_tlv, &value_tlv)) return false;
    out->oid_der = oid_tlv.content;
    out->oid_der_size = oid_tlv.content_size;
    if (!xx_asn1_oid_to_text(out->oid_der, out->oid_der_size, out->oid_text, sizeof(out->oid_text), NULL)) memcpy(out->oid_text, "invalid", 8U);

    out->value_tag = value_tlv.tag;
    out->value_class = value_tlv.tag_class;
    out->value_constructed = value_tlv.constructed;
    out->value = value_tlv.content;
    out->value_size = value_tlv.content_size;
    return true;
}

bool xx_x509_name_find_attribute(const xx_x509_name *name, const char *oid_text, xx_x509_rdn_attr *out)
{
    xx_asn1_cursor rdn_cursor;
    if (!name || !oid_text || !out) return false;
    if (!xx_x509_name_rdns_begin(name, &rdn_cursor)) return false;
    while (!xx_asn1_cursor_at_end(&rdn_cursor)) {
        xx_asn1_tlv rdn;
        xx_asn1_cursor attr_cursor;
        if (!xx_x509_name_rdns_next(&rdn_cursor, &rdn)) return false;
        if (!xx_x509_rdn_attrs_begin(&rdn, &attr_cursor)) return false;
        while (!xx_asn1_cursor_at_end(&attr_cursor)) {
            xx_x509_rdn_attr attr;
            if (!xx_x509_rdn_attrs_next(&attr_cursor, &attr)) return false;
            if (strcmp(attr.oid_text, oid_text) == 0) {
                *out = attr;
                return true;
            }
        }
    }
    return false;
}

/* ----------------------------------------------------------------------- */
/* Extensions                                                               */
/* ----------------------------------------------------------------------- */

bool xx_x509_extensions_begin(const xx_x509_certificate *cert, xx_asn1_cursor *cursor)
{
    if (!cert || !cert->has_extensions) return false;
    return xx_asn1_cursor_init_span(cursor, cert->extensions_der, cert->extensions_der_size, 1U);
}

bool xx_x509_extensions_next(xx_asn1_cursor *cursor, xx_x509_extension *out)
{
    xx_asn1_tlv ext_seq, oid_tlv, next_tlv;
    xx_asn1_cursor ecur;
    bool critical = false;

    if (!out || !x509_cursor_next(cursor, &ext_seq)) return false;
    if (!x509_expect(&ext_seq, XX_ASN1_TAG_SEQUENCE)) return false;
    if (!xx_asn1_cursor_init(&ecur, &ext_seq, 2U)) return false;

    if (!x509_cursor_next(&ecur, &oid_tlv)) return false;
    if (oid_tlv.constructed) return false;
    out->oid_der = oid_tlv.content;
    out->oid_der_size = oid_tlv.content_size;
    if (!xx_asn1_oid_to_text(out->oid_der, out->oid_der_size, out->oid_text, sizeof(out->oid_text), NULL)) memcpy(out->oid_text, "invalid", 8U);

    if (!x509_cursor_next(&ecur, &next_tlv)) return false;
    if (x509_expect(&next_tlv, XX_ASN1_TAG_BOOLEAN)) {
        if (!xx_asn1_read_boolean(&next_tlv, &critical)) return false;
        if (!x509_cursor_next(&ecur, &next_tlv)) return false;
    }
    out->critical = critical;
    return !next_tlv.constructed && x509_expect(&next_tlv, XX_ASN1_TAG_OCTET_STRING) && xx_asn1_read_octet_string_primitive(&next_tlv, &out->value, &out->value_size);
}

bool xx_x509_find_extension(const xx_x509_certificate *cert, const char *oid_text, xx_x509_extension *out)
{
    xx_asn1_cursor cursor;
    if (!oid_text || !out) return false;
    if (!xx_x509_extensions_begin(cert, &cursor)) return false;
    while (!xx_asn1_cursor_at_end(&cursor)) {
        xx_x509_extension ext;
        if (!xx_x509_extensions_next(&cursor, &ext)) return false;
        if (strcmp(ext.oid_text, oid_text) == 0) {
            *out = ext;
            return true;
        }
    }
    return false;
}

/* ----------------------------------------------------------------------- */
/* Hashing / verification                                                   */
/* ----------------------------------------------------------------------- */

bool xx_x509_thumbprint_sha1(const xx_x509_certificate *cert, uint8_t out_digest[20])
{
    if (!cert || !cert->der || !out_digest) return false;
    return xx_pki_hash_memory(XX_PKI_HASH_SHA1, cert->der, cert->der_size, out_digest);
}

static xx_pki_hash pss_hash_identifier(const xx_asn1_tlv *seq)
{
    xx_x509_algorithm_id id;
    const char *oid;
    if (!xx_x509_parse_algorithm_identifier(seq, &id)) return XX_PKI_HASH_NONE;
    if (id.params_der_size != 0U) {
        xx_asn1_tlv null_tlv;
        size_t used;
        if (!xx_asn1_parse_tlv(id.params_der, id.params_der_size, &null_tlv, &used) || used != id.params_der_size || !xx_asn1_read_null(&null_tlv))
            return XX_PKI_HASH_NONE;
    }
    /* hashAlgorithm names a digest, never a signature algorithm. */
    oid = pki_algorithm_oid(&id);
    if (strcmp(oid, "1.3.14.3.2.26") != 0 && strcmp(oid, "2.16.840.1.101.3.4.2.4") != 0 && strcmp(oid, "2.16.840.1.101.3.4.2.1") != 0 &&
        strcmp(oid, "2.16.840.1.101.3.4.2.2") != 0 && strcmp(oid, "2.16.840.1.101.3.4.2.3") != 0)
        return XX_PKI_HASH_NONE;
    return xx_pki_hash_from_oid(oid);
}

xx_pki_hash xx_x509_signature_hash(const xx_x509_algorithm_id *alg)
{
    const char *oid;
    if (!alg) return XX_PKI_HASH_NONE;
    oid = pki_algorithm_oid(alg);
    if (strcmp(oid, XX_X509_OID_RSASSA_PSS) != 0) return xx_pki_hash_from_oid(oid);

    /* RSASSA-PSS-params ::= SEQUENCE { hashAlgorithm [0] EXPLICIT AlgorithmIdentifier DEFAULT sha1, ... } (RFC 4055). */
    if (alg->params_der_size == 0U) return XX_PKI_HASH_SHA1;
    if (!alg->params_der) return XX_PKI_HASH_NONE;
    {
        xx_asn1_tlv params_tlv;
        size_t used;
        xx_asn1_cursor cursor;
        xx_pki_hash result = XX_PKI_HASH_SHA1;
        uint32_t previous_tag = 0U;
        bool first = true, padded = false;
        if (!xx_asn1_parse_tlv(alg->params_der, alg->params_der_size, &params_tlv, &used) || used != alg->params_der_size) return XX_PKI_HASH_NONE;
        if (!require_sequence(&params_tlv)) return XX_PKI_HASH_NONE;
        if (!xx_asn1_cursor_init(&cursor, &params_tlv, 1U)) return XX_PKI_HASH_NONE;
        while (!xx_asn1_cursor_at_end(&cursor)) {
            xx_asn1_tlv field;
            xx_asn1_tlv value;
            xx_asn1_cursor explicit_cursor;
            if (!x509_cursor_next_ex(&cursor, &field, &padded) || padded) return XX_PKI_HASH_NONE;
            if (field.tag_class != XX_ASN1_CLASS_CONTEXT || !field.constructed || field.tag > 3U || (!first && field.tag <= previous_tag)) return XX_PKI_HASH_NONE;
            first = false;
            previous_tag = field.tag;
            if (!xx_asn1_cursor_init(&explicit_cursor, &field, 2U) || !x509_cursor_next_ex(&explicit_cursor, &value, &padded) || padded ||
                !xx_asn1_cursor_at_end(&explicit_cursor))
                return XX_PKI_HASH_NONE;
            if (field.tag == 0U) {
                result = pss_hash_identifier(&value);
                if (result == XX_PKI_HASH_NONE) return result;
            } else if (field.tag == 1U) {
                xx_x509_algorithm_id mgf;
                xx_asn1_tlv hash_id;
                if (!xx_x509_parse_algorithm_identifier(&value, &mgf) || strcmp(pki_algorithm_oid(&mgf), "1.2.840.113549.1.1.8") != 0 ||
                    !xx_asn1_parse_tlv(mgf.params_der, mgf.params_der_size, &hash_id, &used) || used != mgf.params_der_size ||
                    pss_hash_identifier(&hash_id) == XX_PKI_HASH_NONE)
                    return XX_PKI_HASH_NONE;
            } else {
                int64_t n;
                if (!xx_asn1_read_int64(&value, &n) || n < 0 || (field.tag == 3U && n != 1)) return XX_PKI_HASH_NONE;
            }
        }
        return result;
    }
}

bool xx_x509_verify_signed_by(const xx_x509_certificate *cert, const xx_x509_certificate *issuer)
{
    const char *oid;
    xx_pki_hash alg;
    uint8_t digest[64]; /* SHA-512 is the largest digest xx_pki_hash can name */
    size_t digest_size;

    if (!cert || !issuer || !cert->tbs_der || !cert->tbs_der_size || !cert->signature || !cert->signature_size || !issuer->spki_der || !issuer->spki_der_size)
        return false;
    oid = pki_algorithm_oid(&cert->signature_alg);
    /* PublicKey::verify in YARA-X 1.23.0. Signature params/family are ignored. */
    {
        static const char *const accepted[] = {
            "1.2.840.113549.2.2",     "1.2.840.113549.1.1.2",  "1.2.840.113549.2.5",     "1.2.840.113549.1.1.4",   "1.3.14.3.2.26",          "1.2.840.10040.4.3",
            "1.2.840.113549.1.1.5",   "1.3.14.3.2.29",         "2.16.840.1.101.3.4.2.1", "1.2.840.113549.1.1.11",  "2.16.840.1.101.3.4.3.2", "1.2.840.10045.4.3.2",
            "2.16.840.1.101.3.4.2.2", "1.2.840.113549.1.1.12", "1.2.840.10045.4.3.3",    "2.16.840.1.101.3.4.2.3", "1.2.840.113549.1.1.13",  "1.2.840.10045.4.3.4"};
        size_t i;
        for (i = 0U; i < sizeof(accepted) / sizeof(accepted[0]); ++i)
            if (!strcmp(oid, accepted[i])) break;
        if (i == sizeof(accepted) / sizeof(accepted[0])) return false;
    }
    alg = xx_pki_hash_from_oid(oid);
    if (alg == XX_PKI_HASH_NONE) return false;
    digest_size = xx_pki_hash_size(alg);
    if (digest_size == 0U || digest_size > sizeof(digest)) return false;
    if (!xx_pki_hash_memory(alg, cert->tbs_der, cert->tbs_der_size, digest)) return false;

    return xx_pki_verify_digest(issuer->spki_der, issuer->spki_der_size, NULL, NULL, 0U, alg, digest, digest_size, cert->signature, cert->signature_size);
}

bool xx_x509_verify(const xx_x509_certificate *cert, const xx_x509_certificate *issuer)
{
    return xx_x509_verify_signed_by(cert, issuer);
}

bool xx_x509_serial_equal(const uint8_t *a, size_t as, const uint8_t *b, size_t bs)
{
    if ((!a && as) || (!b && bs)) return false;
    while (as && !*a) {
        ++a;
        --as;
    }
    while (bs && !*b) {
        ++b;
        --bs;
    }
    return as == bs && (!as || !memcmp(a, b, as));
}

/* The elements of a name, by the rules of x509_cursor_next(). The names in a
 * crafted file can make this run millions of times. */
typedef struct x509_element {
    const uint8_t *content;
    const uint8_t *end;
    uint32_t tag;
} x509_element;

static bool x509_read_element(const uint8_t *p, const uint8_t *limit, x509_element *out)
{
    size_t left = (size_t)(limit - p), length;
    if (left < 2U) return false;
    out->tag = *p++ & 0x1fU;
    --left;
    if (out->tag == 0x1fU) { /* up to five bytes, of which 32 bits count */
        unsigned count = 0U;
        out->tag = 0U;
        do {
            if (left < 2U || ++count > 5U) return false;
            out->tag = (out->tag << 7) | (uint32_t)(*p & 0x7fU);
            --left;
        } while ((*p++ & 0x80U) != 0U);
    }
    length = *p++;
    --left;
    if (length >= 0x80U) {
        size_t count = length & 0x7fU;
        uint64_t value = 0U;
        if (count == 0U || count == 0x7fU || count > left) return false; /* 0: an indefinite length */
        left -= count;
        for (; count != 0U; --count) {
            if ((value >> 56) != 0U) return false;
            value = (value << 8) | *p++;
        }
        if (value > left) return false;
        length = (size_t)value;
    }
    if (length > left) return false;
    out->content = p;
    out->end = p + length;
    return true;
}

/* x509-parser reads one attribute of an RDN at least: SET { SEQUENCE { OID, value } }. */
static bool x509_read_rdn(const uint8_t **p, const uint8_t *limit)
{
    x509_element rdn, attribute, field;
    if (!x509_read_element(*p, limit, &rdn) || rdn.tag != (uint32_t)XX_ASN1_TAG_SET || !x509_read_element(rdn.content, rdn.end, &attribute) ||
        attribute.tag != (uint32_t)XX_ASN1_TAG_SEQUENCE || !x509_read_element(attribute.content, attribute.end, &field) || (*attribute.content & 0x20U) != 0U ||
        !x509_read_element(field.end, attribute.end, &field))
        return false;
    *p = rdn.end;
    return true;
}

/* x509-parser keeps a name up to the first RDN that it cannot read, and these
 * bytes are what it compares.  This is the part of a name that is known to be
 * readable, at first nothing. */
typedef struct x509_readable {
    size_t size;
    bool complete;
} x509_readable;

/* Reads one more RDN.  Only the first KiB is searched for an unreadable one: a
 * file can name one certificate with a huge issuer in thousands of
 * countersignatures. */
static void x509_read_more(const xx_x509_name *name, x509_readable *readable)
{
    const uint8_t *p, *limit;
    if (!name->der) {
        readable->size = name->der_size;
        readable->complete = true;
        return;
    }
    limit = name->der + name->der_size;
    if (!readable->size) {
        x509_element rdns;
        if (!x509_read_element(name->der, limit, &rdns) || rdns.tag != (uint32_t)XX_ASN1_TAG_SEQUENCE || rdns.end != limit) rdns.content = limit;
        readable->size = (size_t)(rdns.content - name->der);
    }
    p = name->der + readable->size;
    if (x509_read_rdn(&p, limit)) {
        readable->size = (size_t)(p - name->der);
        if (readable->size <= 1024U) return;
        readable->size = name->der_size;
    }
    readable->complete = true;
}

/* Whether the RDN at an offset within a name cannot be read. */
static bool x509_name_ends(const uint8_t *der, size_t size, size_t at)
{
    const uint8_t *p = der + at;
    return !x509_read_rdn(&p, der + size);
}

/* Whether b is the name a.  Of a, only as much is read as the names have in
 * common: most names differ in size or in their first bytes, or are the same
 * bytes.  The compared bytes include the header, so equal names always have the
 * same size. */
static bool x509_name_is(const xx_x509_name *a, x509_readable *readable, const xx_x509_name *b)
{
    if (a->der_size != b->der_size || (a->der_size && (!a->der || !b->der))) return false;
    if (!a->der_size) return true;
    if (memcmp(a->der, b->der, readable->size)) return false;
    if (!memcmp(a->der + readable->size, b->der + readable->size, a->der_size - readable->size)) return true;
    while (!readable->complete) {
        const size_t size = readable->size;
        x509_read_more(a, readable);
        if (memcmp(a->der + size, b->der + size, readable->size - size)) return false;
    }
    return x509_name_ends(b->der, b->der_size, readable->size);
}

bool xx_x509_name_equal(const xx_x509_name *a, const xx_x509_name *b)
{
    x509_readable readable = {0};
    return a && b && x509_name_is(a, &readable, b);
}

/* An entry of the index of the certificates by subject. */
typedef struct x509_subject {
    const uint8_t *der;
    size_t size;
    size_t position;
} x509_subject;

static int x509_subject_compare(const x509_subject *a, const x509_subject *b)
{
    int order = 0;
    if (a->size != b->size) return a->size < b->size ? -1 : 1;
    if (a->size != 0U) order = memcmp(a->der, b->der, a->size);
    if (order != 0 || a->position == b->position) return order;
    return a->position < b->position ? -1 : 1;
}

/* Puts the entry i of a heap of n, whose greatest entry is the first, below the
 * greater ones. */
static void x509_sift_down(x509_subject *heap, size_t i, size_t n)
{
    const x509_subject entry = heap[i];
    size_t child;
    while ((child = 2U * i + 1U) < n) {
        if (child + 1U < n && x509_subject_compare(&heap[child], &heap[child + 1U]) < 0) ++child;
        if (x509_subject_compare(&entry, &heap[child]) >= 0) break;
        heap[i] = heap[child];
        i = child;
    }
    heap[i] = entry;
}

/* About twice the time that x509_index_subjects() takes, in looks at one
 * certificate: a name is compared with a few dozen others. */
static uint64_t x509_index_cost(const xx_x509_certificate *certs, size_t count)
{
    uint64_t cost = 0U;
    size_t i;
    for (i = 0U; i < count; ++i) cost += 256U + certs[i].subject.der_size / 2U;
    return cost;
}

/* NULL without memory, or if a subject has a size but no data. */
static x509_subject *x509_index_subjects(const xx_x509_certificate *certs, size_t count)
{
    size_t i;
    x509_subject *subjects = (x509_subject *)xx_mem_calloc(count, sizeof(*subjects));
    if (!subjects) return NULL;
    for (i = 0U; i < count; ++i) {
        subjects[i].der = certs[i].subject.der;
        subjects[i].size = certs[i].subject.der_size;
        subjects[i].position = i;
        if (!subjects[i].der && subjects[i].size) {
            xx_mem_free(subjects);
            return NULL;
        }
    }
    /* Heap sort: the time does not depend on the order in the file. */
    for (i = count / 2U; i-- != 0U;) x509_sift_down(subjects, i, count);
    for (i = count; i-- > 1U;) {
        const x509_subject last = subjects[i];
        subjects[i] = subjects[0];
        subjects[0] = last;
        x509_sift_down(subjects, 0U, i);
    }
    return subjects;
}

/* The position of the first certificate whose subject is name, of which size
 * bytes are readable; count if there is none. */
static size_t x509_find_subject(const x509_subject *subjects, size_t count, const xx_x509_name *name, size_t size)
{
    size_t low = 0U, high = count, found = count;
    if (!name->der && size) return count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        const x509_subject *entry = &subjects[middle];
        if (entry->size < name->der_size || (entry->size == name->der_size && size && memcmp(entry->der, name->der, size) < 0)) low = middle + 1U;
        else high = middle;
    }
    /* The names that begin with the readable bytes stand together, equal ones in
     * the order of the certificates. */
    for (; low < count && subjects[low].size == name->der_size && (!size || !memcmp(subjects[low].der, name->der, size)); ++low) {
        if (size == name->der_size) return subjects[low].position;
        if (subjects[low].position < found && x509_name_ends(subjects[low].der, subjects[low].size, size)) found = subjects[low].position;
    }
    return found;
}

bool xx_x509_build_chain(const xx_x509_certificate *certs, size_t count, size_t start, size_t *indices, size_t capacity, size_t *out_size)
{
    uint64_t scanned = 0U, index_cost = 0U;
    size_t n = 0U, next = start;
    x509_subject *subjects = NULL;
    bool *selected = NULL; /* as a parent; for long chains */
    bool ok = true;
    if (!out_size || (!certs && count) || (!indices && capacity) || (start != SIZE_MAX && start >= count)) return false;
    while (next != SIZE_MAX) {
        const xx_x509_certificate *current = &certs[next];
        x509_readable readable = {0};
        size_t i, j = 1U;
        if (n >= capacity || !indices) {
            ok = false;
            break;
        }
        indices[n++] = next;
        next = SIZE_MAX;
        if (x509_name_is(&current->issuer, &readable, &current->subject)) break;
        /* A file can hold thousands of certificates in one chain, and thousands
         * of chains.  The subjects are sorted when the search for the parents
         * has already taken longer than that. */
        if (!subjects && !index_cost && scanned / 256U >= count) index_cost = x509_index_cost(certs, count);
        if (!subjects && index_cost && scanned >= index_cost && (selected = (bool *)xx_mem_calloc(count, sizeof(*selected))) != NULL) {
            subjects = x509_index_subjects(certs, count);
            if (subjects) {
                for (i = 1U; i < n; ++i) selected[indices[i]] = true;
            } else {
                xx_mem_free(selected);
                selected = NULL;
            }
        }
        /* A parent is the first certificate with its subject, so another one
         * with the same subject has the same position.  Upstream remembers only
         * selected parent subjects, not the start. */
        if (subjects) {
            while (!readable.complete) x509_read_more(&current->issuer, &readable);
            i = x509_find_subject(subjects, count, &current->issuer, readable.size);
        } else {
            for (i = 0U; i < count; ++i)
                if (x509_name_is(&current->issuer, &readable, &certs[i].subject)) break;
            scanned += i;
        }
        if (i == count) break;
        if (selected) {
            if (selected[i]) break;
            selected[i] = true;
        } else {
            while (j < n && indices[j] != i) ++j;
            if (j != n) break;
        }
        next = i;
    }
    xx_mem_free(subjects);
    xx_mem_free(selected);
    if (ok) *out_size = n;
    return ok;
}

bool xx_x509_verify_chain(const xx_x509_certificate *certs, size_t count, const size_t *indices, size_t chain_size)
{
    size_t i;
    if ((!certs && count) || (!indices && chain_size)) return false;
    for (i = 0U; i < chain_size; ++i)
        if (indices[i] >= count) return false;
    for (i = 1U; i < chain_size; ++i)
        if (!xx_x509_verify_signed_by(&certs[indices[i - 1U]], &certs[indices[i]])) return false;
    return true;
}
