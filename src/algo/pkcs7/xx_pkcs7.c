/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xxfclib/algo/pkcs7/xx_pkcs7.h"
#include "../pki/xx_pki_der_internal.h"

#include <string.h>

/* Upstream compares only the number of a tag: an element that has the expected
 * one gets the class and the form of its type here. */
static bool has_tag(xx_asn1_tlv *tlv, uint32_t number)
{
    if (tlv->tag != number) return false;
    tlv->tag_class = XX_ASN1_CLASS_UNIVERSAL;
    tlv->constructed = number == (uint32_t)XX_ASN1_TAG_SEQUENCE || number == (uint32_t)XX_ASN1_TAG_SET;
    return true;
}

/* contentType and attrType become const_oid::ObjectIdentifier upstream, and an
 * OID that cannot rejects the structure. Readers identify them by the text, so
 * one with padded arcs or a text that does not fit gets a text no OID has. */
static bool content_type_oid_text(const uint8_t *der, size_t size, char *out, size_t capacity)
{
    static const char invalid[] = "invalid";
    bool nonminimal = false;
    if (!pki_oid_valid(der, size) || !out || capacity < sizeof(invalid)) return false;
    if (!xx_asn1_oid_to_text(der, size, out, capacity, &nonminimal) || nonminimal) memcpy(out, invalid, sizeof(invalid));
    return true;
}

/* Upstream reads the fields it knows from the front of each SEQUENCE and never
 * looks at what follows them, so the readers below do not either. */

/* ----------------------------------------------------------- ContentInfo -- */

bool xx_pkcs7_parse_content_info(const uint8_t *der, size_t size, xx_pkcs7_content_info *out)
{
    xx_asn1_tlv outer, oid_tlv;
    xx_asn1_cursor cursor;

    if (!der || !out) return false;
    memset(out, 0, sizeof(*out));

    if (pki_ber_take(&der, &size, XX_ASN1_MAX_DEPTH, -1, &outer) <= 0) return false;
    if (!has_tag(&outer, (uint32_t)XX_ASN1_TAG_SEQUENCE)) return false;
    if (!xx_asn1_cursor_init(&cursor, &outer, 1U)) return false;

    if (!pki_ber_next(&cursor, &oid_tlv) || !has_tag(&oid_tlv, (uint32_t)XX_ASN1_TAG_OID)) return false;
    if (!xx_asn1_read_oid_raw(&oid_tlv, &out->content_type_oid_der, &out->content_type_oid_der_size)) return false;
    if (!content_type_oid_text(out->content_type_oid_der, out->content_type_oid_der_size, out->content_type_oid, sizeof(out->content_type_oid))) return false;

    if (xx_asn1_cursor_at_end(&cursor)) {
        out->has_content = false;
        return true;
    }
    {
        xx_asn1_tlv explicit0, content_tlv;
        xx_asn1_cursor inner;
        if (!pki_ber_next(&cursor, &explicit0)) return false;
        if (explicit0.tag_class == XX_ASN1_CLASS_UNIVERSAL || explicit0.tag != 0U || !explicit0.constructed) return false;
        if (!xx_asn1_cursor_init(&inner, &explicit0, 2U)) return false;
        if (!pki_ber_next(&inner, &content_tlv)) return false;
        out->content_tlv = content_tlv.header;
        out->content_tlv_size = content_tlv.total_size;
        out->has_content = true;
    }
    return true;
}

/* ------------------------------------------------- EncapsulatedContentInfo -- */

static bool parse_encap_content_info(xx_asn1_tlv *seq, xx_pkcs7_encap_content_info *out)
{
    xx_asn1_cursor cursor;
    xx_asn1_tlv oid_tlv;

    memset(out, 0, sizeof(*out));
    if (!has_tag(seq, (uint32_t)XX_ASN1_TAG_SEQUENCE)) return false;
    if (!xx_asn1_cursor_init(&cursor, seq, 2U)) return false;

    if (!pki_ber_next(&cursor, &oid_tlv) || !has_tag(&oid_tlv, (uint32_t)XX_ASN1_TAG_OID)) return false;
    if (!xx_asn1_read_oid_raw(&oid_tlv, &out->content_type_oid_der, &out->content_type_oid_der_size)) return false;
    if (!content_type_oid_text(out->content_type_oid_der, out->content_type_oid_der_size, out->content_type_oid, sizeof(out->content_type_oid))) return false;

    if (xx_asn1_cursor_at_end(&cursor)) {
        out->has_content = false;
        return true;
    }
    {
        xx_asn1_tlv explicit0, content_tlv;
        xx_asn1_cursor inner;
        if (!pki_ber_next(&cursor, &explicit0)) return false;
        if (explicit0.tag_class == XX_ASN1_CLASS_UNIVERSAL || explicit0.tag != 0U || !explicit0.constructed) return false;
        if (!xx_asn1_cursor_init(&inner, &explicit0, 3U)) return false;
        if (!pki_ber_next(&inner, &content_tlv)) return false;
        out->content_tlv = content_tlv.header;
        out->content_tlv_size = content_tlv.total_size;
        out->content_data = content_tlv.content;
        out->content_data_size = content_tlv.content_size;
        out->has_content = true;
        out->content_is_octet_string = xx_asn1_is_universal(&content_tlv, (uint32_t)XX_ASN1_TAG_OCTET_STRING);
        if (out->content_is_octet_string && !content_tlv.constructed) {
            out->octet_string_content = content_tlv.content;
            out->octet_string_content_size = content_tlv.content_size;
        }
    }
    return true;
}

/* ----------------------------------------------------------------- SignerInfo -- */

/* The next attribute, with the results of pki_ber_take(). Of the tags only the
 * number is compared, and that of the type before its content. */
static int take_attribute(const uint8_t **data, size_t *size, xx_pkcs7_attribute *out)
{
    xx_asn1_tlv attr, type, values, value;
    int status = pki_ber_take(data, size, XX_ASN1_MAX_DEPTH, -1, &attr);
    if (status <= 0) return status;
    if (attr.tag != (uint32_t)XX_ASN1_TAG_SEQUENCE) return -1;
    status = pki_ber_take(&attr.content, &attr.content_size, XX_ASN1_MAX_DEPTH, 0, &type);
    if (type.header && type.tag != (uint32_t)XX_ASN1_TAG_OID) return -1;
    if (status <= 0) return status;
    status = pki_ber_take(&attr.content, &attr.content_size, XX_ASN1_MAX_DEPTH, -1, &values);
    if (status <= 0) return status;
    if (values.tag != (uint32_t)XX_ASN1_TAG_SET || !content_type_oid_text(type.content, type.content_size, out->oid_text, sizeof(out->oid_text))) return -1;
    out->oid_der = type.content;
    out->oid_der_size = type.content_size;
    out->values_der = values.content;
    out->values_der_size = values.content_size;
    while (values.content_size != 0U)
        if (pki_ber_take(&values.content, &values.content_size, XX_ASN1_MAX_DEPTH, 0, &value) <= 0) return -1;
    return 1;
}

/* Upstream reads the attributes together with the SignerInfo: a malformed one
 * rejects it, but where the data ends within a header or within the type the
 * list just ends. */
static bool attributes_valid(const uint8_t *attrs, size_t size)
{
    xx_pkcs7_attribute attr;
    int status;
    do status = take_attribute(&attrs, &size, &attr);
    while (status > 0);
    return status == 0;
}

/* Upstream takes a version as i32: no content is 0, leading zeros do not count,
 * and four bytes are taken as they are. */
static bool read_version(xx_asn1_tlv *tlv, int64_t *out)
{
    const uint8_t *p = tlv->content;
    size_t n = tlv->content_size;
    int64_t value = 0;
    if (!has_tag(tlv, (uint32_t)XX_ASN1_TAG_INTEGER)) return false;
    if (n != 0U && (p[0] & 0x80U) != 0U && n <= 4U) return xx_asn1_read_int64(tlv, out);
    while (n != 0U && *p == 0U) {
        ++p;
        --n;
    }
    if (n > 4U) return false;
    while (n-- != 0U) value = value * 256 + *p++;
    *out = value > INT32_MAX ? value - ((int64_t)1 << 32) : value;
    return true;
}

bool xx_pkcs7_parse_signer_info(const uint8_t *der, size_t size, xx_pkcs7_signer_info *out)
{
    xx_asn1_tlv seq;
    xx_asn1_cursor cursor;
    xx_asn1_tlv version_tlv, sid_tlv, digest_alg_tlv, next_tlv, sig_tlv;

    if (!der || !out) return false;
    memset(out, 0, sizeof(*out));

    if (pki_ber_take(&der, &size, XX_ASN1_MAX_DEPTH, -1, &seq) <= 0 || size != 0U) return false;
    if (!has_tag(&seq, (uint32_t)XX_ASN1_TAG_SEQUENCE)) return false;
    if (!xx_asn1_cursor_init(&cursor, &seq, 1U)) return false;

    if (!pki_ber_next(&cursor, &version_tlv) || !read_version(&version_tlv, &out->version)) return false;

    if (!pki_ber_next(&cursor, &sid_tlv)) return false;
    if (has_tag(&sid_tlv, (uint32_t)XX_ASN1_TAG_SEQUENCE)) {
        /* issuerAndSerialNumber ::= SEQUENCE { issuer Name, serialNumber INTEGER } */
        xx_asn1_cursor sid_cursor;
        xx_asn1_tlv issuer_tlv, serial_tlv;
        if (!xx_asn1_cursor_init(&sid_cursor, &sid_tlv, 2U)) return false;
        /* upstream reads the name with the reader for certificates */
        if (!pki_ber_next(&sid_cursor, &issuer_tlv) || issuer_tlv.tag != (uint32_t)XX_ASN1_TAG_SEQUENCE || issuer_tlv.indefinite) return false;
        if (!pki_ber_next(&sid_cursor, &serial_tlv) || !has_tag(&serial_tlv, (uint32_t)XX_ASN1_TAG_INTEGER)) return false;
        out->sid.serial = serial_tlv.content; /* without content it is 0 */
        out->sid.serial_size = serial_tlv.content_size;
        out->sid.kind = XX_PKCS7_SID_ISSUER_AND_SERIAL;
        out->sid.issuer.der = issuer_tlv.header;
        out->sid.issuer.der_size = issuer_tlv.total_size;
    } else {
        return false; /* YARA-X only accepts issuerAndSerialNumber. */
    }
    if (!pki_ber_next(&cursor, &digest_alg_tlv)) return false;
    if (!pki_ber_algorithm(&digest_alg_tlv, &out->digest_algorithm)) return false;

    if (!pki_ber_next(&cursor, &next_tlv)) return false;
    if (next_tlv.tag == 0U) {
        if (next_tlv.tag_class != XX_ASN1_CLASS_CONTEXT) return false;
        out->has_signed_attrs = true;
        out->signed_attrs_content = next_tlv.content;
        out->signed_attrs_content_size = next_tlv.content_size;
        if (!attributes_valid(next_tlv.content, next_tlv.content_size)) return false;
        if (!pki_ber_next(&cursor, &next_tlv)) return false;
    }
    if (!pki_ber_algorithm(&next_tlv, &out->signature_algorithm)) return false;

    if (!pki_ber_next(&cursor, &sig_tlv) || !has_tag(&sig_tlv, (uint32_t)XX_ASN1_TAG_OCTET_STRING)) return false;
    if (!xx_asn1_read_octet_string_primitive(&sig_tlv, &out->signature, &out->signature_size)) return false;

    if (!xx_asn1_cursor_at_end(&cursor)) {
        /* Another tag number here means that unsignedAttrs is absent. */
        if (!pki_ber_next(&cursor, &next_tlv)) return false;
        if (next_tlv.tag == 1U) {
            if (next_tlv.tag_class != XX_ASN1_CLASS_CONTEXT) return false;
            out->has_unsigned_attrs = true;
            out->unsigned_attrs_content = next_tlv.content;
            out->unsigned_attrs_content_size = next_tlv.content_size;
            if (!attributes_valid(next_tlv.content, next_tlv.content_size)) return false;
        }
    }
    return true;
}

/* ----------------------------------------------------------------- SignedData -- */

bool xx_pkcs7_parse_signed_data(const uint8_t *der, size_t size, xx_pkcs7_signed_data *out)
{
    xx_asn1_tlv seq;
    xx_asn1_cursor cursor;
    xx_asn1_tlv version_tlv, digest_algs_tlv, encap_tlv;

    if (!der || !out) return false;
    memset(out, 0, sizeof(*out));

    if (pki_ber_take(&der, &size, XX_ASN1_MAX_DEPTH, -1, &seq) <= 0 || size != 0U) return false;
    if (!has_tag(&seq, (uint32_t)XX_ASN1_TAG_SEQUENCE)) return false;
    out->der = seq.header;
    out->der_size = seq.total_size;
    if (!xx_asn1_cursor_init(&cursor, &seq, 1U)) return false;

    if (!pki_ber_next(&cursor, &version_tlv) || !read_version(&version_tlv, &out->version)) return false;

    if (!pki_ber_next(&cursor, &digest_algs_tlv)) return false;
    if (!has_tag(&digest_algs_tlv, (uint32_t)XX_ASN1_TAG_SET)) return false;
    out->digest_algorithms_der = digest_algs_tlv.content;
    out->digest_algorithms_der_size = digest_algs_tlv.content_size;

    if (!pki_ber_next(&cursor, &encap_tlv)) return false;
    if (!parse_encap_content_info(&encap_tlv, &out->content_info)) return false;

    for (;;) {
        xx_asn1_tlv field;
        if (!pki_ber_next(&cursor, &field)) return false; /* signerInfos is mandatory */
        if (field.tag_class == XX_ASN1_CLASS_CONTEXT && field.tag <= 1U) {
            if (field.tag == 0U) {
                if (out->has_certificates || out->has_crls) return false;
                out->certificates_der = field.content;
                out->certificates_der_size = field.content_size;
                out->has_certificates = true;
                continue;
            }
            if (field.tag == 1U) {
                /* Upstream reads one element.  It also refuses values that are
                 * malformed for their universal type, which is not checked here. */
                xx_asn1_tlv first;
                const uint8_t *at = field.content;
                size_t left = field.content_size;
                if (out->has_crls || pki_ber_take(&at, &left, XX_ASN1_MAX_DEPTH, -1, &first) <= 0) return false;
                out->crls_der = field.content;
                out->crls_der_size = field.content_size;
                out->has_crls = true;
                continue;
            }
        }
        if (!has_tag(&field, (uint32_t)XX_ASN1_TAG_SET)) return false;
        out->signer_infos_der = field.content;
        out->signer_infos_der_size = field.content_size;
        break;
    }
    return true;
}

bool xx_pkcs7_parse_signed_data_content_info(const uint8_t *der, size_t size, xx_pkcs7_content_info *out_content_info, xx_pkcs7_signed_data *out_signed_data)
{
    if (!xx_pkcs7_parse_content_info(der, size, out_content_info)) return false;
    if (strcmp(out_content_info->content_type_oid, XX_PKCS7_OID_SIGNED_DATA) != 0) return false;
    if (!out_content_info->has_content) return false;
    return xx_pkcs7_parse_signed_data(out_content_info->content_tlv, out_content_info->content_tlv_size, out_signed_data);
}

bool xx_pkcs7_digest_algorithms_begin(const xx_pkcs7_signed_data *sd, xx_asn1_cursor *cursor)
{
    if (!sd) return false;
    return xx_asn1_cursor_init_span(cursor, sd->digest_algorithms_der, sd->digest_algorithms_der_size, 1U);
}

bool xx_pkcs7_digest_algorithms_next(xx_asn1_cursor *cursor, xx_x509_algorithm_id *out)
{
    xx_asn1_tlv alg_seq;
    return out && pki_ber_next(cursor, &alg_seq) && pki_ber_algorithm(&alg_seq, out);
}

bool xx_pkcs7_certificates_begin(const xx_pkcs7_signed_data *sd, xx_asn1_cursor *cursor)
{
    if (!sd || !sd->has_certificates) return false;
    return xx_asn1_cursor_init_span(cursor, sd->certificates_der, sd->certificates_der_size, 1U);
}

bool xx_pkcs7_certificates_next(xx_asn1_cursor *cursor, xx_pkcs7_certificate_choice *out)
{
    xx_asn1_tlv choice;
    if (!cursor || !out) return false;
    memset(out, 0, sizeof(*out));
    if (!xx_asn1_cursor_next(cursor, &choice) || !xx_x509_parse_certificate(choice.header, choice.total_size, &out->certificate)) {
        cursor->pos = cursor->limit; /* valid prefix, as parse_certificates upstream */
        return false;
    }
    out->raw = choice.header;
    out->raw_size = choice.total_size;
    out->is_certificate = true;
    return true;
}

bool xx_pkcs7_signer_infos_begin(const xx_pkcs7_signed_data *sd, xx_asn1_cursor *cursor)
{
    if (!sd) return false;
    return xx_asn1_cursor_init_span(cursor, sd->signer_infos_der, sd->signer_infos_der_size, 1U);
}

bool xx_pkcs7_signer_infos_next(xx_asn1_cursor *cursor, xx_pkcs7_signer_info *out)
{
    xx_asn1_tlv si_seq;
    if (!pki_ber_next(cursor, &si_seq)) return false;
    return xx_pkcs7_parse_signer_info(si_seq.header, si_seq.total_size, out);
}

/* ----------------------------------------------------------------- Attributes -- */

/* The cursor ends where upstream's list does: in front of the attribute that
 * ends within its header or type. */
static bool attributes_begin(const uint8_t *attrs, size_t size, xx_asn1_cursor *cursor)
{
    const uint8_t *next = attrs;
    size_t left = size, read;
    xx_pkcs7_attribute attr;
    int status;
    if (!attrs && size) return false;
    do {
        read = size - left;
        status = take_attribute(&next, &left, &attr);
    } while (status > 0);
    return xx_asn1_cursor_init_span(cursor, attrs, status == 0 ? read : size, 1U);
}

bool xx_pkcs7_attrs_begin_signed(const xx_pkcs7_signer_info *si, xx_asn1_cursor *cursor)
{
    return si && si->has_signed_attrs && attributes_begin(si->signed_attrs_content, si->signed_attrs_content_size, cursor);
}

bool xx_pkcs7_attrs_begin_unsigned(const xx_pkcs7_signer_info *si, xx_asn1_cursor *cursor)
{
    return si && si->has_unsigned_attrs && attributes_begin(si->unsigned_attrs_content, si->unsigned_attrs_content_size, cursor);
}

bool xx_pkcs7_attrs_next(xx_asn1_cursor *cursor, xx_pkcs7_attribute *out)
{
    size_t left;
    if (!out || xx_asn1_cursor_at_end(cursor)) return false;
    left = (size_t)(cursor->limit - cursor->pos);
    return take_attribute(&cursor->pos, &left, out) > 0;
}

bool xx_pkcs7_attr_values_begin(const xx_pkcs7_attribute *attr, xx_asn1_cursor *cursor)
{
    if (!attr) return false;
    return xx_asn1_cursor_init_span(cursor, attr->values_der, attr->values_der_size, 1U);
}

/* The list ends where xx_pkcs7_attrs_next() fails; xx_pkcs7_parse_signer_info()
 * refused the malformed ones. */
static bool find_attr(const uint8_t *content, size_t content_size, const char *oid_text, xx_pkcs7_attribute *out)
{
    xx_asn1_cursor cursor;
    xx_pkcs7_attribute attr;
    if (!xx_asn1_cursor_init_span(&cursor, content, content_size, 1U)) return false;
    while (xx_pkcs7_attrs_next(&cursor, &attr)) {
        if (strcmp(attr.oid_text, oid_text) != 0) continue;
        *out = attr;
        return true;
    }
    return false;
}

bool xx_pkcs7_find_attr_signed(const xx_pkcs7_signer_info *si, const char *oid_text, xx_pkcs7_attribute *out)
{
    if (!si || !si->has_signed_attrs || !oid_text || !out) return false;
    return find_attr(si->signed_attrs_content, si->signed_attrs_content_size, oid_text, out);
}

bool xx_pkcs7_find_attr_unsigned(const xx_pkcs7_signer_info *si, const char *oid_text, xx_pkcs7_attribute *out)
{
    if (!si || !si->has_unsigned_attrs || !oid_text || !out) return false;
    return find_attr(si->unsigned_attrs_content, si->unsigned_attrs_content_size, oid_text, out);
}

/* --------------------------------------------------------------- helpers -- */

bool xx_pkcs7_signed_attrs_der_set(const xx_pkcs7_signer_info *si, uint8_t *out, size_t out_capacity, size_t *out_size)
{
    xx_asn1_tlv fake_tlv;
    if (!si || !si->has_signed_attrs || !out_size) return false;
    if (!si->signed_attrs_content && si->signed_attrs_content_size) return false;
    memset(&fake_tlv, 0, sizeof(fake_tlv));
    fake_tlv.constructed = true;
    fake_tlv.content = si->signed_attrs_content;
    fake_tlv.content_size = si->signed_attrs_content_size;
    return xx_asn1_reencode(&fake_tlv, XX_ASN1_CLASS_UNIVERSAL, true, (uint32_t)XX_ASN1_TAG_SET, out, out_capacity, out_size);
}

bool xx_pkcs7_find_signer_certificate(const xx_pkcs7_signed_data *sd, const xx_pkcs7_signer_info *si, xx_x509_certificate *out)
{
    xx_asn1_cursor cursor;
    if (!sd || !si || !out) return false;
    if (!xx_pkcs7_certificates_begin(sd, &cursor)) return false;
    while (!xx_asn1_cursor_at_end(&cursor)) {
        xx_pkcs7_certificate_choice choice;
        if (!xx_pkcs7_certificates_next(&cursor, &choice)) return false;
        if (!choice.is_certificate) continue;

        if (si->sid.kind == XX_PKCS7_SID_ISSUER_AND_SERIAL) {
            if (xx_x509_serial_equal(choice.certificate.serial, choice.certificate.serial_size, si->sid.serial, si->sid.serial_size) &&
                xx_x509_name_equal(&choice.certificate.issuer, &si->sid.issuer)) {
                *out = choice.certificate;
                return true;
            }
        } else {
            xx_x509_extension ski_ext;
            if (xx_x509_find_extension(&choice.certificate, "2.5.29.14", &ski_ext)) {
                /* SubjectKeyIdentifier ::= KeyIdentifier ::= OCTET STRING, itself DER-encoded
                 * inside extnValue (which is ALSO an OCTET STRING) - two layers to unwrap. */
                xx_asn1_tlv ski_tlv;
                size_t used;
                if (xx_asn1_parse_tlv(ski_ext.value, ski_ext.value_size, &ski_tlv, &used) && used == ski_ext.value_size) {
                    const uint8_t *ski_bytes;
                    size_t ski_size;
                    if (xx_asn1_read_octet_string_primitive(&ski_tlv, &ski_bytes, &ski_size)) {
                        if (ski_size == si->sid.subject_key_id_size && memcmp(ski_bytes, si->sid.subject_key_id, ski_size) == 0) {
                            *out = choice.certificate;
                            return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

bool xx_pkcs7_check_message_digest(const xx_pkcs7_signer_info *si, const uint8_t *content_digest, size_t content_digest_size)
{
    xx_pkcs7_attribute attr, digest_attr;
    xx_asn1_cursor cursor;
    xx_asn1_tlv value_tlv;
    const uint8_t *attr_digest;
    size_t attr_digest_size;
    bool found = false;

    if (!content_digest || content_digest_size == 0U || !xx_pkcs7_attrs_begin_signed(si, &cursor)) return false;
    /* RFC 5652, 11.2: the attribute occurs once and has one value. */
    while (xx_pkcs7_attrs_next(&cursor, &attr)) {
        if (strcmp(attr.oid_text, XX_PKCS9_OID_MESSAGE_DIGEST) != 0) continue;
        if (found) return false;
        digest_attr = attr;
        found = true;
    }
    if (!found || !xx_pkcs7_attr_values_begin(&digest_attr, &cursor)) return false;
    if (!pki_ber_next(&cursor, &value_tlv) || !xx_asn1_cursor_at_end(&cursor)) return false;
    if (!xx_asn1_read_octet_string_primitive(&value_tlv, &attr_digest, &attr_digest_size)) return false;
    if (attr_digest_size != content_digest_size) return false;
    return memcmp(attr_digest, content_digest, content_digest_size) == 0;
}

bool xx_pkcs7_verify_signer_info(const xx_pkcs7_signer_info *si, const xx_x509_certificate *signer_cert, const uint8_t *econtent, size_t econtent_size)
{
    xx_pki_hash alg;
    uint8_t digest[64];
    size_t digest_size;

    if (!si || !signer_cert) return false;
    alg = xx_pki_hash_from_oid(pki_algorithm_oid(&si->digest_algorithm));
    if (alg == XX_PKI_HASH_NONE) return false;
    digest_size = xx_pki_hash_size(alg);
    if (digest_size == 0U || digest_size > sizeof(digest)) return false;

    if (si->has_signed_attrs) {
        uint8_t header[16];
        size_t header_size;
        xx_pki_hash_part parts[2];
        header_size = xx_asn1_encode_header(XX_ASN1_CLASS_UNIVERSAL, true, XX_ASN1_TAG_SET, si->signed_attrs_content_size, header, sizeof(header));
        if (!header_size) return false;
        parts[0].data = header;
        parts[0].size = header_size;
        parts[1].data = si->signed_attrs_content;
        parts[1].size = si->signed_attrs_content_size;
        if (!xx_pki_hash_memoryv(alg, parts, 2U, digest)) return false;
    } else {
        if (!econtent) return false;
        if (!xx_pki_hash_memory(alg, econtent, econtent_size, digest)) return false;
    }

    return xx_pki_verify_digest(signer_cert->spki_der, signer_cert->spki_der_size, NULL, NULL, 0U, alg, digest, digest_size, si->signature, si->signature_size);
}
