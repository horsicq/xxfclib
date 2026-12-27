/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TARX v1 is a QNX transport that encrypts an otherwise ordinary POSIX TAR
 * with a stateful 32-bit byte cipher.  The first encrypted 100-byte TAR
 * header contains enough structure to recover the stream seed deterministically.
 */

#include "xxfclib/algo/tarx/xx_tarx.h"
#include "xxfclib/algo/crc/xx_crc.h"

#include <string.h>
#include "xxfclib/global/xx_global.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/data/xx_data.h"

#define XX_TARX1_ANCHOR_OFFSET 95U
#define XX_TARX1_CHECK_OFFSET 99U
#define XX_TARX1_TAR_HEADER_SIZE 512U
#define XX_TARX1_CHECKSUM_OFFSET 148U
#define XX_TARX1_CHECKSUM_END 156U

typedef struct xx_tarx1_tables_s {
    uint32_t transform[256];
    uint8_t inverse_top_byte[256];
} xx_tarx1_tables;

static void xx_tarx1_make_tables(xx_tarx1_tables *tables)
{
    unsigned index;
    if (!tables) return;
    for (index = 0U; index < 256U; ++index) {
        uint8_t byte = (uint8_t)index;
        /* The cipher needs the raw one-byte CRC transition table, including
         * its inverse mapping. The common API complements its result. */
        tables->transform[index] = ~xx_crc32_calc(UINT32_MAX, &byte, 1U);
    }
    for (index = 0U; index < 256U; ++index) {
        tables->inverse_top_byte[tables->transform[index] >> 24U] = (uint8_t)index;
    }
}

/* Reverse the one-byte carry fold used while the seed is recovered. */
static uint8_t xx_tarx1_reverse_fold(uint32_t candidate_low, uint32_t table_index, uint32_t encrypted_byte)
{
    uint32_t value = (candidate_low ^ table_index ^ encrypted_byte) & 255U;
    uint32_t carry = 0U;
    unsigned bit;
    for (bit = 1U; bit <= 8U; ++bit) {
        uint32_t width = (UINT32_C(1) << bit) & 255U;
        uint32_t mask = (width - 1U) & 255U;
        carry = value ^ carry;
        value = carry;
        carry = (carry + (candidate_low & mask) + ((encrypted_byte & mask) ^ carry)) & width;
    }
    return (uint8_t)value;
}

static uint32_t xx_tarx1_decrypt(const xx_tarx1_tables *tables, uint32_t seed, uint32_t state, const uint8_t *input, uint8_t *output, size_t size)
{
    size_t index;
    for (index = 0U; index < size; ++index) {
        uint32_t plain = input[index] ^ (state & 255U);
        uint32_t table_index = ((state + seed + plain) ^ state) & 255U;
        output[index] = (uint8_t)plain;
        state = (state >> 8U) ^ tables->transform[table_index];
    }
    return state;
}

/* The checksum field counts as eight spaces in the sum it holds. Some old
 * archivers added the bytes as signed numbers. */
static bool xx_tarx1_is_tar_header(const uint8_t *header)
{
    uint32_t sum = 8U * (uint32_t)' ';
    uint32_t negative = 0U; /* bytes below zero in a signed sum */
    uint32_t stored = 0U;
    size_t index;
    for (index = 0U; index < XX_TARX1_TAR_HEADER_SIZE; ++index) {
        uint8_t value = header[index];
        if (index < XX_TARX1_CHECKSUM_OFFSET || index >= XX_TARX1_CHECKSUM_END) {
            sum += value;
            negative += value >> 7U;
        } else if (value >= (uint8_t)'0' && value <= (uint8_t)'7') {
            stored = stored * 8U + (uint32_t)(value - (uint8_t)'0');
        } else if (value != (uint8_t)' ' && value != 0U) {
            return false;
        }
    }
    return stored == sum || stored == sum - negative * 256U;
}

/* header is the encrypted first TAR header. */
static bool xx_tarx1_recover_seed(const xx_tarx1_tables *tables, const uint8_t *header, uint32_t *seed)
{
    uint32_t seeds[256];
    uint32_t anchor;
    unsigned matches = 0U;
    unsigned candidate;
    if (!tables || !header || !seed) return false;
    anchor = xx_data_get_u32(header + XX_TARX1_ANCHOR_OFFSET, 4, 0, false);
    for (candidate = 0U; candidate < 256U; ++candidate) {
        uint32_t state_words[4];
        uint32_t signature;
        uint32_t state;
        int position;
        unsigned index;
        for (index = 0U; index < 4U; ++index) {
            uint32_t value = (anchor >> (index * 8U)) & 255U;
            state_words[index] = tables->transform[((value + candidate) ^ value) & 255U];
        }
        signature = ((state_words[0] >> 24U) ^ (state_words[1] >> 16U) ^ (state_words[2] >> 8U) ^ state_words[3]) & 255U;
        if (signature != header[XX_TARX1_CHECK_OFFSET]) continue;
        state = (state_words[0] << 8U) ^ (state_words[1] << 16U) ^ (state_words[2] << 24U) ^ anchor;
        for (position = (int)XX_TARX1_ANCHOR_OFFSET - 1; position >= 0; --position) {
            uint8_t index_byte = tables->inverse_top_byte[state >> 24U];
            uint8_t folded = xx_tarx1_reverse_fold(candidate, index_byte, header[position]);
            state = ((state ^ tables->transform[index_byte]) << 8U) + folded;
        }
        if ((state & 255U) == candidate) seeds[matches++] = state;
    }
    if (matches > 1U) {
        /* Both tests above have eight bits, so in about one of 260 archives a
         * wrong candidate passes them too. It does not give a TAR header. */
        uint8_t plain[XX_TARX1_TAR_HEADER_SIZE];
        unsigned kept = 0U;
        unsigned index;
        for (index = 0U; index < matches; ++index) {
            (void)xx_tarx1_decrypt(tables, seeds[index], seeds[index], header, plain, sizeof(plain));
            if (xx_tarx1_is_tar_header(plain)) seeds[kept++] = seeds[index];
        }
        matches = kept;
    }
    if (matches != 1U) return false;
    *seed = seeds[0];
    return true;
}

static bool xx_tarx1_read_exact_at(xx_io_device *device, int64_t offset, void *data, size_t size, size_t io_capacity)
{
    size_t done = 0U;
    if (!device || (!data && size != 0U) || offset < 0 || xx_io_seek64(device, offset, SEEK_SET) != 0) {
        return false;
    }
    while (done < size) {
        size_t request = size - done;
        if (request > io_capacity) request = io_capacity;
        ssize_t amount = xx_io_read(device, (uint8_t *)data + done, request);
        if (amount <= 0 || (size_t)amount > request) return false;
        done += (size_t)amount;
    }
    return true;
}

static bool xx_tarx1_write_all(xx_io_device *device, const uint8_t *data, size_t size, size_t io_capacity)
{
    size_t done = 0U;
    if (!device || (!data && size != 0U)) return false;
    while (done < size) {
        size_t request = size - done;
        if (request > io_capacity) request = io_capacity;
        ssize_t amount = xx_io_write(device, data + done, request);
        if (amount <= 0 || (size_t)amount > request) return false;
        done += (size_t)amount;
    }
    return true;
}

bool xx_tarx1_has_header(const uint8_t *data, size_t size)
{
    return data && size >= XX_TARX1_MAGIC_SIZE && data[0] == (uint8_t)'T' && data[1] == (uint8_t)'a' && data[2] == (uint8_t)'R' && data[3] == (uint8_t)'x';
}

bool xx_tarx1_decode_device(xx_io_device *source, int64_t source_offset, int64_t source_size, xx_io_device *destination, int64_t *output_size, xx_pd_struct *pd)
{
    uint8_t magic[XX_TARX1_MAGIC_SIZE];
    uint8_t header[XX_TARX1_TAR_HEADER_SIZE];
    uint8_t *input = NULL, *output = NULL;
    size_t capacity = xx_get_file_buffer_size();
    bool result = false;
    xx_tarx1_tables tables;
    int64_t total_size;
    int64_t cipher_offset;
    int64_t cipher_size;
    int64_t remaining;
    uint32_t seed;
    uint32_t state;

    if (capacity > (SIZE_MAX >> 1)) capacity = SIZE_MAX >> 1;
    if (output_size) *output_size = -1;
    if (!source || !destination || source_offset < 0 || source_size < (int64_t)(XX_TARX1_MAGIC_SIZE + XX_TARX1_TAR_HEADER_SIZE) ||
        (source_size & 511) != (int64_t)XX_TARX1_MAGIC_SIZE || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    total_size = xx_io_total_size(source);
    if (total_size < source_offset || source_size > total_size - source_offset || !xx_tarx1_read_exact_at(source, source_offset, magic, sizeof(magic), capacity) ||
        !xx_tarx1_has_header(magic, sizeof(magic))) {
        return false;
    }
    cipher_offset = source_offset + (int64_t)sizeof(magic);
    cipher_size = source_size - (int64_t)sizeof(magic);
    xx_tarx1_make_tables(&tables);
    if (!xx_tarx1_read_exact_at(source, cipher_offset, header, sizeof(header), capacity) || !xx_tarx1_recover_seed(&tables, header, &seed) ||
        xx_io_seek64(source, cipher_offset, SEEK_SET) != 0) {
        return false;
    }
    if ((uint64_t)cipher_size < capacity) capacity = (size_t)cipher_size;
    input = (uint8_t *)xx_mem_alloc(capacity);
    output = (uint8_t *)xx_mem_alloc(capacity);
    if (!input || !output) goto done;
    state = seed;
    remaining = cipher_size;
    while (remaining != 0) {
        size_t requested = (uint64_t)remaining > capacity ? capacity : (size_t)remaining;
        ssize_t amount = xx_io_read(source, input, requested);
        if ((pd && xx_pd_is_stopped(pd)) || amount <= 0 || (size_t)amount > requested) {
            goto done;
        }
        state = xx_tarx1_decrypt(&tables, seed, state, input, output, (size_t)amount);
        if (!xx_tarx1_write_all(destination, output, (size_t)amount, capacity)) {
            goto done;
        }
        remaining -= amount;
    }
    if (output_size) *output_size = cipher_size;
    result = true;
done:
    xx_mem_free(input);
    xx_mem_free(output);
    return result;
}
