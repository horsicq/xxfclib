/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * GRZipII container and block decoder, written from a prose description of
 * the format.
 *
 * File: 12 signature bytes, then blocks back to back to the end of the file.
 * Block: 28-byte header of LE32 fields
 *   +0 plain size, +4 mode, +8 aux, +12 primary, +16 payload size,
 *   +20 CRC-32 of the payload, +24 CRC-32 of header bytes 0..23
 * followed by the payload.
 *   mode FFFFFFFF  stored; aux = 0: payload is the plain data, otherwise the
 *                  payload is an LZP stream with parameter byte aux.
 *   mode FFFFFFFE  filter container: aux = filter type 1..4, the payload is
 *                  2 (odd type) or 4 (even type) complete inner blocks.
 *   otherwise      coded block: entropy stage (bit 0x200: MTF, else WFC) over
 *                  aux rounded up to a multiple of 8, sort-transform inverse
 *                  (bit 0x100: ST4; else BWT, the variant chosen by bit 30 of
 *                  primary), drop the padding, optional LZP (low mode byte).
 * Both CRCs cover stored bytes only; the plain data has no checksum, so every
 * stage length is checked against the header instead.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/grzip_codec/xx_grzip_codec.h"
#include "xx_grzip_codec_internal.h"

#include "xxfclib/memory/xx_memory.h"

#define XX_GRZ_MODE_STORED UINT32_C(0xFFFFFFFF)
#define XX_GRZ_MODE_FILTER UINT32_C(0xFFFFFFFE)
#define XX_GRZ_MODE_LZP 0x0FFU /* low nibble = hash size code (0: no LZP), high nibble = minimum match code */
#define XX_GRZ_MODE_ST4 0x100U
#define XX_GRZ_MODE_MTF 0x200U
#define XX_GRZ_PRIMARY_STRONG UINT32_C(0x40000000)
#define XX_GRZ_MAX_DEPTH 3U /* the encoder never nests filter containers */
#define XX_GRZ_LZP_WORDS ((size_t)1U << 18)
#define XX_GRZ_PADDED_MAX ((XX_GRZIP_CODEC_MAX_BLOCK + 7U) & ~7U)

typedef struct xx_grz_header_s {
    uint32_t plain_size, mode, aux, primary, packed_size, payload_crc;
} xx_grz_header;

typedef struct xx_grz_decoder_s {
    xx_pd_struct *pd;
    uint8_t *work;   /* stage buffer, work_size bytes */
    uint32_t *table; /* sort-transform links, work_size + 1 words */
    uint32_t *pairs; /* ST4 pair counts */
    uint32_t *lzp;   /* LZP hash table */
    uint32_t work_size;
} xx_grz_decoder;

static const uint8_t xx_grz_signature[XX_GRZIP_CODEC_SIGNATURE_SIZE] = {'G', 'R', 'Z', 'i', 'p', 'I', 'I', 0, 2, 4, ':', ')'};

static uint32_t xx_grz_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}

/* Ordinary CRC-32 (reflected 0xEDB88320, start and final inversion), 4 bits a step. */
static uint32_t xx_grz_crc32(const uint8_t *p, size_t n)
{
    static const uint32_t nibble[16] = {UINT32_C(0x00000000), UINT32_C(0x1DB71064), UINT32_C(0x3B6E20C8), UINT32_C(0x26D930AC),
                                        UINT32_C(0x76DC4190), UINT32_C(0x6B6B51F4), UINT32_C(0x4DB26158), UINT32_C(0x5005713C),
                                        UINT32_C(0xEDB88320), UINT32_C(0xF00F9344), UINT32_C(0xD6D6A3E8), UINT32_C(0xCB61B38C),
                                        UINT32_C(0x9B64C2B0), UINT32_C(0x86D3D2D4), UINT32_C(0xA00AE278), UINT32_C(0xBDBDF21C)};
    uint32_t c = UINT32_MAX;
    size_t i;
    for (i = 0U; i < n; ++i) {
        c ^= p[i];
        c = (c >> 4U) ^ nibble[c & 15U];
        c = (c >> 4U) ^ nibble[c & 15U];
    }
    return ~c;
}

/* Read and bound one header; the payload must fit in the `left` bytes that follow the header start. */
static bool xx_grz_read_header(const uint8_t *p, size_t left, xx_grz_header *h)
{
    if (left < XX_GRZIP_CODEC_HEADER_SIZE) return false;
    if (xx_grz_crc32(p, 24U) != xx_grz_le32(p + 24U)) return false;
    h->plain_size = xx_grz_le32(p);
    h->mode = xx_grz_le32(p + 4U);
    h->aux = xx_grz_le32(p + 8U);
    h->primary = xx_grz_le32(p + 12U);
    h->packed_size = xx_grz_le32(p + 16U);
    h->payload_crc = xx_grz_le32(p + 20U);
    /* Limits the original does not have; encoder output never exceeds them. */
    if (h->plain_size > XX_GRZIP_CODEC_MAX_BLOCK || h->packed_size > XX_GRZIP_CODEC_MAX_BLOCK) return false;
    return h->packed_size <= left - XX_GRZIP_CODEC_HEADER_SIZE;
}

static bool xx_grz_stopped(const xx_grz_decoder *d)
{
    return d->pd && xx_pd_is_stopped(d->pd);
}

/* Stage memory grows to the largest block seen: n bytes and n + 1 link words. */
static bool xx_grz_need_stage(xx_grz_decoder *d, uint32_t n)
{
    if (d->work_size >= n && d->work && d->table) return true;
    xx_mem_free(d->work);
    xx_mem_free(d->table);
    d->work_size = 0U;
    d->work = (uint8_t *)xx_mem_alloc(n);
    d->table = (uint32_t *)xx_mem_alloc(((size_t)n + 1U) * sizeof(uint32_t));
    if (!d->work || !d->table) return false;
    d->work_size = n;
    return true;
}

static bool xx_grz_need_lzp(xx_grz_decoder *d)
{
    if (!d->lzp) d->lzp = (uint32_t *)xx_mem_alloc(XX_GRZ_LZP_WORDS * sizeof(uint32_t));
    return d->lzp != NULL;
}

static bool xx_grz_blocks(xx_grz_decoder *d, const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, unsigned count, unsigned depth);

/* Decode one block whose header was read and whose payload is p[0..packed_size-1]. */
static bool xx_grz_block(xx_grz_decoder *d, const xx_grz_header *h, const uint8_t *p, uint8_t *out, unsigned depth)
{
    uint32_t n;
    if (xx_grz_stopped(d) || xx_grz_crc32(p, h->packed_size) != h->payload_crc) return false;
    if (h->mode == XX_GRZ_MODE_STORED) {
        if (!h->aux) {
            if (h->packed_size != h->plain_size) return false;
            if (h->plain_size) xx_rt_memcpy(out, p, h->plain_size);
            return true;
        }
        /* Stored after LZP (the encoder's later stages did not pay off). */
        return xx_grz_need_lzp(d) && xx_grzip_unlzp(p, h->packed_size, out, h->plain_size, h->aux & 0xFFU, d->lzp);
    }
    if (h->mode == XX_GRZ_MODE_FILTER) {
        /* The primary field of a container is not written by the encoder; it is covered by the header CRC only. */
        uint8_t *planes;
        bool ok;
        if (h->aux < 1U || h->aux > 4U || depth >= XX_GRZ_MAX_DEPTH) return false;
        if (!h->plain_size) return false;
        planes = (uint8_t *)xx_mem_alloc(h->plain_size);
        if (!planes) return false;
        ok = xx_grz_blocks(d, p, h->packed_size, planes, h->plain_size, (h->aux & 1U) ? 2U : 4U, depth + 1U) &&
             xx_grzip_unfilter(planes, out, h->plain_size, h->aux);
        xx_mem_free(planes);
        return ok;
    }
    /* Coded block. Three lengths: n (padded) for the entropy stage and the
     * sort transform, aux for the LZP input, plain_size for the result. */
    if (!h->aux || h->aux > XX_GRZIP_CODEC_MAX_BLOCK) return false;
    n = (h->aux + 7U) & ~(uint32_t)7U;
    if (!xx_grz_need_stage(d, n)) return false;
    if (!xx_grzip_entropy_decode(p, h->packed_size, d->work, n, (h->mode & XX_GRZ_MODE_MTF) != 0U, d->pd)) return false;
    if (xx_grz_stopped(d)) return false;
    if (h->mode & XX_GRZ_MODE_ST4) {
        if (!d->pairs) d->pairs = (uint32_t *)xx_mem_alloc((size_t)65536U * sizeof(uint32_t));
        if (!d->pairs || !xx_grzip_unst4(d->work, n, h->primary, d->table, d->pairs)) return false;
    } else if (h->primary & XX_GRZ_PRIMARY_STRONG) {
        /* Mode bit 0x400 only records that the encoder tried its other sorter; this flag decides. */
        if (!xx_grzip_unbwt_strong(d->work, n, h->primary & ~XX_GRZ_PRIMARY_STRONG, d->table)) return false;
    } else if (!xx_grzip_unbwt_fast(d->work, n, h->primary, d->table)) {
        return false;
    }
    if (xx_grz_stopped(d)) return false;
    /* The 0..7 padding bytes behind aux are dropped unchecked, as the original does. */
    if (h->mode & 0x0FU) return xx_grz_need_lzp(d) && xx_grzip_unlzp(d->work, h->aux, out, h->plain_size, h->mode & XX_GRZ_MODE_LZP, d->lzp);
    if (h->aux != h->plain_size) return false;
    xx_rt_memcpy(out, d->work, h->plain_size);
    return true;
}

/* Decode blocks that must fill out[0..out_size-1] and consume in[0..in_size-1]
 * exactly. count = 0: as many as the input holds (file level); otherwise
 * exactly that many (filter container). Zero-length stored blocks are legal. */
static bool xx_grz_blocks(xx_grz_decoder *d, const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, unsigned count, unsigned depth)
{
    size_t ip = 0U, op = 0U;
    unsigned done = 0U;
    while (count ? done < count : ip < in_size) {
        xx_grz_header h;
        if (!xx_grz_read_header(in + ip, in_size - ip, &h) || h.plain_size > out_size - op) return false;
        ip += XX_GRZIP_CODEC_HEADER_SIZE;
        if (!xx_grz_block(d, &h, in + ip, out ? out + op : NULL, depth)) return false;
        ip += h.packed_size;
        op += h.plain_size;
        ++done;
    }
    return ip == in_size && op == out_size;
}

bool xx_grzip_codec_scan(const uint8_t *input, size_t input_size, uint64_t *plain_size, uint64_t *workspace)
{
    size_t at = XX_GRZIP_CODEC_SIGNATURE_SIZE;
    uint64_t total = 0U;
    uint32_t stage = 0U;
    bool coded = false, filter = false;
    if (!input || input_size < XX_GRZIP_CODEC_SIGNATURE_SIZE || xx_rt_memcmp(input, xx_grz_signature, XX_GRZIP_CODEC_SIGNATURE_SIZE) != 0) return false;
    while (at < input_size) {
        xx_grz_header h;
        if (!xx_grz_read_header(input + at, input_size - at, &h)) return false;
        if (h.mode == XX_GRZ_MODE_FILTER) {
            filter = coded = true;
            stage = XX_GRZ_PADDED_MAX; /* inner headers are not walked here: assume the largest block */
        } else if (h.mode != XX_GRZ_MODE_STORED) {
            uint32_t n = h.aux > XX_GRZIP_CODEC_MAX_BLOCK ? XX_GRZ_PADDED_MAX : ((h.aux + 7U) & ~(uint32_t)7U);
            coded = true;
            if (n > stage) stage = n;
        } else if (h.aux) {
            coded = true;
        }
        total += h.plain_size;
        at += XX_GRZIP_CODEC_HEADER_SIZE + (size_t)h.packed_size;
    }
    if (plain_size) *plain_size = total;
    if (workspace) {
        /* Stage buffer, link table, ST4 pair counts, LZP table; one plane buffer per container level. */
        uint64_t need = 0U;
        if (coded) need += (uint64_t)stage + ((uint64_t)stage + 1U) * 4U + 65536U * 4U + XX_GRZ_LZP_WORDS * 4U + 81920U; /* entropy state: 68,664 bytes measured, rounded up */
        if (filter) need += (uint64_t)XX_GRZ_MAX_DEPTH * XX_GRZIP_CODEC_MAX_BLOCK;
        *workspace = need;
    }
    return true;
}

bool xx_grzip_codec_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, xx_pd_struct *pd)
{
    xx_grz_decoder d;
    bool ok;
    if (!input || input_size < XX_GRZIP_CODEC_SIGNATURE_SIZE || (output_size && !output) ||
        xx_rt_memcmp(input, xx_grz_signature, XX_GRZIP_CODEC_SIGNATURE_SIZE) != 0)
        return false;
    xx_rt_memset(&d, 0, sizeof(d));
    d.pd = pd;
    /* A file with no block at all is a valid empty file (one front end writes it). */
    ok = xx_grz_blocks(&d, input + XX_GRZIP_CODEC_SIGNATURE_SIZE, input_size - XX_GRZIP_CODEC_SIGNATURE_SIZE, output, output_size, 0U, 0U) &&
         !xx_grz_stopped(&d);
    xx_mem_free(d.work);
    xx_mem_free(d.table);
    xx_mem_free(d.pairs);
    xx_mem_free(d.lzp);
    return ok;
}
