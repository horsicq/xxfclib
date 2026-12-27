/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xxfclib/algo/kpa/xx_kpa.h"
#include "xxfclib/global/xx_global.h"

#if defined(__aarch64__) || defined(_M_ARM64)
#define XX_KPA_NEON
#include <arm_neon.h>
typedef uint8x16_t kpa_vector;
#define KPA_LOAD(p) vld1q_u8(p)
#define KPA_SET(value) vdupq_n_u8(value)
#define KPA_EQ(a, b) vceqq_u8(a, b)
#define KPA_AND(a, b) vandq_u8(a, b)
#define KPA_OR(a, b) vorrq_u8(a, b)
#define KPA_XOR(a, b) veorq_u8(a, b)
#define KPA_ADD(a, b) vaddq_u8(a, b)
#define KPA_SUB(a, b) vsubq_u8(a, b)
#define KPA_ANY(a) (vmaxvq_u8(a) != 0)
#define kpa_simd_enabled() xx_is_neon_enabled()
#elif defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86) || defined(__i386__)
#define XX_KPA_SSE2
#include <emmintrin.h>
#if !defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
#define KPA_TARGET __attribute__((target("sse2")))
#endif
typedef __m128i kpa_vector;
#define KPA_LOAD(p) _mm_loadu_si128((const __m128i *)(const void *)(p))
#define KPA_SET(value) _mm_set1_epi8((char)(value))
#define KPA_EQ(a, b) _mm_cmpeq_epi8(a, b)
#define KPA_AND(a, b) _mm_and_si128(a, b)
#define KPA_OR(a, b) _mm_or_si128(a, b)
#define KPA_XOR(a, b) _mm_xor_si128(a, b)
#define KPA_ADD(a, b) _mm_add_epi8(a, b)
#define KPA_SUB(a, b) _mm_sub_epi8(a, b)
#define KPA_ANY(a) (_mm_movemask_epi8(a) != 0)
#define kpa_simd_enabled() xx_is_sse2_enabled()
#endif
#ifndef KPA_TARGET
#define KPA_TARGET
#endif

/* Precomputed KPA key offset tables for key lengths 1..20 (index 0 is dummy) */
static const uint8_t encryptedPeKey0Offsets[21] = {0, 40, 40, 42, 40, 40, 42, 42, 40, 45, 40, 44, 48, 52, 42, 45, 48, 51, 54, 57, 40};
static const uint8_t encryptedPeKey1Offsets[21] = {0, 40, 41, 40, 41, 41, 43, 43, 41, 46, 41, 45, 49, 40, 43, 46, 49, 52, 55, 58, 41};
static const uint8_t encryptedPeLfa0Offsets[21] = {0, 40, 40, 42, 40, 40, 42, 46, 44, 42, 40, 49, 48, 47, 46, 45, 44, 43, 42, 41, 40};
static const uint8_t encryptedPeLfa1Offsets[21] = {0, 40, 41, 40, 41, 41, 43, 40, 45, 43, 41, 50, 49, 48, 47, 46, 45, 44, 43, 42, 41};
static const uint8_t encryptedPeLfa2Offsets[21] = {0, 40, 40, 41, 42, 42, 44, 41, 46, 44, 42, 40, 50, 49, 48, 47, 46, 45, 44, 43, 42};

static inline uint8_t decrypt_byte(uint8_t cipher, uint8_t encZero, int mode)
{
    switch (mode) {
        case 0: return (uint8_t)(cipher ^ encZero);
        case 1: return (uint8_t)((cipher - encZero) & 0xFF);
        case 2: return (uint8_t)((encZero - cipher) & 0xFF);
        default: return 0;
    }
}

static bool verify_encrypted_pe_signature(const uint8_t *buf, size_t peStartOffset, size_t maxValidLfaNew, int keyLength, int mode)
{
    uint8_t encZero = buf[peStartOffset + encryptedPeLfa2Offsets[keyLength]];
    uint8_t cipherByte = buf[peStartOffset + 0x3E];
    uint32_t valLfa2 = decrypt_byte(cipherByte, encZero, mode);

    if (((size_t)valLfa2 << 16) >= maxValidLfaNew) {
        return false;
    }

    encZero = buf[peStartOffset + encryptedPeLfa1Offsets[keyLength]];
    cipherByte = buf[peStartOffset + 0x3D];
    uint32_t valLfa1 = decrypt_byte(cipherByte, encZero, mode);

    encZero = buf[peStartOffset + encryptedPeLfa0Offsets[keyLength]];
    cipherByte = buf[peStartOffset + 0x3C];
    uint32_t valLfa0 = decrypt_byte(cipherByte, encZero, mode);

    uint32_t lfaNewOffset = valLfa0 | (valLfa1 << 8) | (valLfa2 << 16);

    if (lfaNewOffset <= 0x40 || (size_t)lfaNewOffset >= maxValidLfaNew) {
        return false;
    }

    size_t baseZeroOffset = peStartOffset + 40;
    size_t peSignatureOffset = peStartOffset + lfaNewOffset;
    unsigned int baseRemainder = (unsigned int)((lfaNewOffset - 40) % (uint32_t)keyLength);

    /* Verify PE signature "PE\0\0" */
    encZero = buf[baseZeroOffset + (baseRemainder % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset];
    if (decrypt_byte(cipherByte, encZero, mode) != 0x50) {
        return false;
    }

    encZero = buf[baseZeroOffset + ((baseRemainder + 1) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 1];
    if (decrypt_byte(cipherByte, encZero, mode) != 0x45) {
        return false;
    }

    encZero = buf[baseZeroOffset + ((baseRemainder + 2) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 2];
    if (decrypt_byte(cipherByte, encZero, mode) != 0x00) {
        return false;
    }

    encZero = buf[baseZeroOffset + ((baseRemainder + 3) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 3];
    if (decrypt_byte(cipherByte, encZero, mode) != 0x00) {
        return false;
    }

    /* Verify OptionalHeader Magic: 0x010B (PE32) or 0x020B (PE32+) at offset 0x18 */
    encZero = buf[baseZeroOffset + ((baseRemainder + 0x18) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 0x18];
    uint16_t magic1 = decrypt_byte(cipherByte, encZero, mode);

    encZero = buf[baseZeroOffset + ((baseRemainder + 0x19) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 0x19];
    uint16_t magic2 = decrypt_byte(cipherByte, encZero, mode);
    uint16_t headerMagic = (uint16_t)(magic1 | (magic2 << 8));

    if (headerMagic != 0x010B && headerMagic != 0x020B) {
        return false;
    }

    /* Verify NumberOfSections at offset 0x06: 0 < totalSections <= 48 */
    encZero = buf[baseZeroOffset + ((baseRemainder + 0x06) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 0x06];
    uint16_t sec1 = decrypt_byte(cipherByte, encZero, mode);

    encZero = buf[baseZeroOffset + ((baseRemainder + 0x07) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 0x07];
    uint16_t sec2 = decrypt_byte(cipherByte, encZero, mode);
    uint16_t totalSections = (uint16_t)(sec1 | (sec2 << 8));

    if (totalSections == 0 || totalSections > 48) {
        return false;
    }

    /* Verify Characteristics at offset 0x16: IMAGE_FILE_EXECUTABLE_IMAGE (0x0002) */
    encZero = buf[baseZeroOffset + ((baseRemainder + 0x16) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 0x16];
    uint16_t char1 = decrypt_byte(cipherByte, encZero, mode);

    encZero = buf[baseZeroOffset + ((baseRemainder + 0x17) % (uint32_t)keyLength)];
    cipherByte = buf[peSignatureOffset + 0x17];
    uint16_t char2 = decrypt_byte(cipherByte, encZero, mode);
    uint16_t characteristics = (uint16_t)(char1 | (char2 << 8));

    return (characteristics & 0x0002) != 0;
}

/* The algorithm found at one offset, or NULL. offset < size - 0x100. */
static const char *kpa_check_offset(const uint8_t *buf, size_t size, size_t offset)
{
    const uint8_t cipherByte3 = buf[offset + 3];
    const uint8_t cipherLfaMsb = buf[offset + 0x3F];
    uint32_t candidateKeyLengths = 0;

    if (cipherByte3 == buf[offset + 40] && cipherLfaMsb == buf[offset + 40]) {
        candidateKeyLengths |= 0x00001; /* 1 */
    }

    if (cipherByte3 == buf[offset + 41]) {
        if (cipherLfaMsb == buf[offset + 41]) candidateKeyLengths |= 0x00002; /* 2 */
        if (cipherLfaMsb == buf[offset + 44]) candidateKeyLengths |= 0x40000; /* 19 */
    }

    if (cipherByte3 == buf[offset + 42]) {
        if (cipherLfaMsb == buf[offset + 42]) candidateKeyLengths |= 0x00004; /* 3 */
        if (cipherLfaMsb == buf[offset + 50]) candidateKeyLengths |= 0x01000; /* 13 */
    }

    if (cipherByte3 == buf[offset + 43]) {
        if (cipherLfaMsb == buf[offset + 43]) candidateKeyLengths |= 0x80218; /* 4, 5, 10, 20 */
        if (cipherLfaMsb == buf[offset + 47]) candidateKeyLengths |= 0x00080; /* 8 */
    }

    if (cipherByte3 == buf[offset + 45]) {
        if (cipherLfaMsb == buf[offset + 45]) candidateKeyLengths |= 0x00020; /* 6 */
        if (cipherLfaMsb == buf[offset + 42]) candidateKeyLengths |= 0x00040; /* 7 */
        if (cipherLfaMsb == buf[offset + 49]) candidateKeyLengths |= 0x02000; /* 14 */
    }

    if (cipherByte3 == buf[offset + 47] && cipherLfaMsb == buf[offset + 41]) {
        candidateKeyLengths |= 0x00400; /* 11 */
    }

    if (cipherByte3 == buf[offset + 48]) {
        if (cipherLfaMsb == buf[offset + 45]) candidateKeyLengths |= 0x00100; /* 9 */
        if (cipherLfaMsb == buf[offset + 48]) candidateKeyLengths |= 0x04000; /* 15 */
    }

    if (cipherByte3 == buf[offset + 51]) {
        if (cipherLfaMsb == buf[offset + 51]) candidateKeyLengths |= 0x00800; /* 12 */
        if (cipherLfaMsb == buf[offset + 47]) candidateKeyLengths |= 0x08000; /* 16 */
    }

    if (cipherByte3 == buf[offset + 54] && cipherLfaMsb == buf[offset + 46]) {
        candidateKeyLengths |= 0x10000; /* 17 */
    }

    if (cipherByte3 == buf[offset + 57] && cipherLfaMsb == buf[offset + 45]) {
        candidateKeyLengths |= 0x20000; /* 18 */
    }

    if (candidateKeyLengths == 0) {
        return NULL;
    }

    const uint8_t cipherM = buf[offset];
    const uint8_t cipherZ = buf[offset + 1];

    if (cipherM == 0x4D && cipherZ == 0x5A) {
        return NULL; /* Plain unencrypted PE, ignore */
    }

    const uint8_t keyXorM = cipherM ^ 0x4D;
    const uint8_t keyXorZ = cipherZ ^ 0x5A;
    const uint8_t keyAddM = (uint8_t)((cipherM - 0x4D) & 0xFF);
    const uint8_t keyAddZ = (uint8_t)((cipherZ - 0x5A) & 0xFF);
    const uint8_t keyRevM = (uint8_t)((cipherM + 0x4D) & 0xFF);
    const uint8_t keyRevZ = (uint8_t)((cipherZ + 0x5A) & 0xFF);
    const size_t maxValidLfaNew = size - offset - 0x20;

    for (int keyLength = 1, keyLengthBit = 1; candidateKeyLengths != 0; keyLength++, keyLengthBit <<= 1) {
        if (!(candidateKeyLengths & (uint32_t)keyLengthBit)) {
            continue;
        }

        candidateKeyLengths ^= (uint32_t)keyLengthBit;

        const uint8_t cipherByteKey0 = buf[offset + encryptedPeKey0Offsets[keyLength]];
        const uint8_t cipherByteKey1 = buf[offset + encryptedPeKey1Offsets[keyLength]];

        if (cipherByteKey0 != keyXorM && cipherByteKey0 != keyAddM && cipherByteKey0 != keyRevM) {
            continue;
        }

        /* The same key bytes can turn "MZ" into this cipher text under more than
         * one scheme, so a failed proof does not exclude the next scheme. */
        if (cipherByteKey0 == keyXorM && cipherByteKey1 == keyXorZ && verify_encrypted_pe_signature(buf, offset, maxValidLfaNew, keyLength, 0)) {
            return "XOR-XNOR";
        }
        if (cipherByteKey0 == keyAddM && cipherByteKey1 == keyAddZ && verify_encrypted_pe_signature(buf, offset, maxValidLfaNew, keyLength, 1)) {
            return "ADD-SUB";
        }
        if (cipherByteKey0 == keyRevM && cipherByteKey1 == keyRevZ && verify_encrypted_pe_signature(buf, offset, maxValidLfaNew, keyLength, 2)) {
            return "SUB-REV";
        }
    }

    return NULL;
}

#if defined(XX_KPA_NEON) || defined(XX_KPA_SSE2)
/* Whether any of the 16 offsets from p on passes the first two tests of
 * kpa_check_offset() for a key length: bytes 3 and 0x3F repeat the key where
 * that length puts it, and so does the "M". Reads p[0..0x4E]. */
KPA_TARGET static bool kpa_block_has_candidate(const uint8_t *p)
{
    const kpa_vector third = KPA_LOAD(p + 3), msb = KPA_LOAD(p + 0x3F), m = KPA_LOAD(p), letter = KPA_SET(0x4D);
    const kpa_vector b40 = KPA_LOAD(p + 40), b41 = KPA_LOAD(p + 41), b42 = KPA_LOAD(p + 42), b43 = KPA_LOAD(p + 43), b45 = KPA_LOAD(p + 45);
    const kpa_vector b47 = KPA_LOAD(p + 47), b48 = KPA_LOAD(p + 48), b51 = KPA_LOAD(p + 51);
    const kpa_vector t41 = KPA_EQ(third, b41), t42 = KPA_EQ(third, b42), t43 = KPA_EQ(third, b43), t45 = KPA_EQ(third, b45);
    const kpa_vector t48 = KPA_EQ(third, b48), t51 = KPA_EQ(third, b51);
    const kpa_vector m41 = KPA_EQ(msb, b41), m42 = KPA_EQ(msb, b42), m43 = KPA_EQ(msb, b43), m45 = KPA_EQ(msb, b45), m47 = KPA_EQ(msb, b47);
    kpa_vector at40, at42, at44, at45, at48, at51, at52, at54, at57, any, x, a, r;

    /* Key lengths, grouped by the offset their "M" key byte repeats at. */
    at40 = KPA_OR(KPA_AND(KPA_EQ(third, b40), KPA_EQ(msb, b40)), KPA_AND(t41, m41));                    /* 1, 2 */
    at40 = KPA_OR(at40, KPA_AND(t43, KPA_OR(m43, m47)));                                                /* 4, 5, 10, 20, 8 */
    at42 = KPA_OR(KPA_AND(t42, m42), KPA_AND(t45, KPA_OR(m45, KPA_OR(m42, KPA_EQ(msb, KPA_LOAD(p + 49)))))); /* 3, 6, 7, 14 */
    at44 = KPA_AND(KPA_EQ(third, b47), m41);                                                            /* 11 */
    at45 = KPA_AND(t48, KPA_OR(m45, KPA_EQ(msb, b48)));                                                 /* 9, 15 */
    at48 = KPA_AND(t51, KPA_OR(KPA_EQ(msb, b51), m47));                                                 /* 12, 16 */
    at51 = KPA_AND(KPA_EQ(third, KPA_LOAD(p + 54)), KPA_EQ(msb, KPA_LOAD(p + 46)));                     /* 17 */
    at52 = KPA_AND(t42, KPA_EQ(msb, KPA_LOAD(p + 50)));                                                 /* 13 */
    at54 = KPA_AND(KPA_EQ(third, KPA_LOAD(p + 57)), m45);                                               /* 18 */
    at57 = KPA_AND(t41, KPA_EQ(msb, KPA_LOAD(p + 44)));                                                 /* 19 */
    any = KPA_OR(KPA_OR(KPA_OR(at40, at42), KPA_OR(at44, at45)), KPA_OR(KPA_OR(at48, at51), KPA_OR(at52, KPA_OR(at54, at57))));
    if (!KPA_ANY(any)) return false;

    x = KPA_XOR(m, letter);
    a = KPA_SUB(m, letter);
    r = KPA_ADD(m, letter);
#define KPA_KEY(mask, key) KPA_AND(mask, KPA_OR(KPA_EQ(key, x), KPA_OR(KPA_EQ(key, a), KPA_EQ(key, r))))
    any = KPA_OR(KPA_KEY(at40, b40), KPA_KEY(at42, b42));
    any = KPA_OR(any, KPA_OR(KPA_KEY(at44, KPA_LOAD(p + 44)), KPA_KEY(at45, b45)));
    any = KPA_OR(any, KPA_OR(KPA_KEY(at48, b48), KPA_KEY(at51, b51)));
    any = KPA_OR(any, KPA_OR(KPA_KEY(at52, KPA_LOAD(p + 52)), KPA_OR(KPA_KEY(at54, KPA_LOAD(p + 54)), KPA_KEY(at57, KPA_LOAD(p + 57)))));
#undef KPA_KEY
    return KPA_ANY(any);
}
#endif

const char *xx_kpa_scan_buffer_encrypted_pe(const void *data, size_t size)
{
    const uint8_t *buf = (const uint8_t *)data;
    size_t maxSearchIndex, offset = 0;

    if (!data || size < 0x100) {
        return "";
    }
    maxSearchIndex = size - 0x100;

#if defined(XX_KPA_NEON) || defined(XX_KPA_SSE2)
    if (kpa_simd_enabled()) {
        while (maxSearchIndex - offset >= 16) {
            const size_t end = offset + 16;
            if (!kpa_block_has_candidate(buf + offset)) {
                offset = end;
                continue;
            }
            for (; offset < end; offset++) {
                const char *found = kpa_check_offset(buf, size, offset);
                if (found) return found;
            }
        }
    }
#endif
    for (; offset < maxSearchIndex; offset++) {
        const char *found = kpa_check_offset(buf, size, offset);
        if (found) return found;
    }

    return "";
}

const char *xx_scan_buffer_for_encrypted_pe(const void *data, size_t size)
{
    return xx_kpa_scan_buffer_encrypted_pe(data, size);
}
