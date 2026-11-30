/* Copyright (c) 2026 hors<horsicq@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "xxfclib/algo/zipcrypto/xx_zipcrypto.h"
#include "xxfclib/algo/crc/xx_crc.h"

typedef struct xx_zipcrypto_state {
    uint32_t key0;
    uint32_t key1;
    uint32_t key2;
} xx_zipcrypto_state;

/* Dictionary of known traditional ZipCrypto key-states (provenance-free generated
 * data). Declares xx_zipcrypto_keystate_table (defined in its own translation
 * unit xx_zipcrypto_keystates.c) and XX_ZIPCRYPTO_KEYSTATE_COUNT. */
#include "xx_zipcrypto_keystates.h"

static void xx_zipcrypto_secure_clear(void *data, size_t size)
{
    volatile uint8_t *bytes = (volatile uint8_t *)data;
    while (size > 0U) {
        *bytes++ = 0U;
        --size;
    }
}

/* One raw reflected CRC-32 update. No initial/final complement is applied. */
static uint32_t xx_zipcrypto_crc32_byte(uint32_t crc, uint8_t value)
{
    /* ZipCrypto keeps the raw register. The common API accepts and returns
     * complemented CRC-32 values, so complement on both sides of the call. */
    return ~xx_crc32_calc(~crc, &value, 1U);
}

static void xx_zipcrypto_update_keys(xx_zipcrypto_state *state, uint8_t plain_byte)
{
    state->key0 = xx_zipcrypto_crc32_byte(state->key0, plain_byte);
    state->key1 = (state->key1 + (state->key0 & 0xFFU)) * 0x08088405U + 1U;
    state->key2 = xx_zipcrypto_crc32_byte(state->key2, (uint8_t)(state->key1 >> 24U));
}

static uint8_t xx_zipcrypto_stream_byte(const xx_zipcrypto_state *state)
{
    uint32_t value = (state->key2 | 2U) & 0xFFFFU;
    return (uint8_t)((value * (value ^ 1U)) >> 8U);
}

static bool xx_zipcrypto_initialize(xx_zipcrypto_state *state, const uint8_t *password, size_t password_size, xx_pd_struct *pd)
{
    size_t index;
    state->key0 = 0x12345678U;
    state->key1 = 0x23456789U;
    state->key2 = 0x34567890U;

    for (index = 0U; index < password_size; ++index) {
        if ((index & 4095U) == 0 && xx_pd_is_stopped(pd)) return false;
        xx_zipcrypto_update_keys(state, password[index]);
    }
    return !xx_pd_is_stopped(pd);
}

static uint8_t xx_zipcrypto_decrypt_byte(xx_zipcrypto_state *state, uint8_t encrypted_byte)
{
    uint8_t plain_byte = (uint8_t)(encrypted_byte ^ xx_zipcrypto_stream_byte(state));
    xx_zipcrypto_update_keys(state, plain_byte);
    return plain_byte;
}

static uint8_t xx_zipcrypto_encrypt_byte(xx_zipcrypto_state *state, uint8_t plain_byte)
{
    uint8_t encrypted_byte = (uint8_t)(plain_byte ^ xx_zipcrypto_stream_byte(state));
    xx_zipcrypto_update_keys(state, plain_byte);
    return encrypted_byte;
}

uint8_t xx_zipcrypto_verifier_byte(uint32_t crc32, uint16_t last_mod_time, bool has_data_descriptor)
{
    if (has_data_descriptor) {
        return (uint8_t)(last_mod_time >> 8U);
    }
    return (uint8_t)(crc32 >> 24U);
}

bool xx_zipcrypto_encrypt_envelope(const uint8_t *input, size_t input_size, const uint8_t *password, size_t password_size, uint32_t crc32, uint16_t last_mod_time,
                                   bool has_data_descriptor, const uint8_t random_header[XX_ZIPCRYPTO_RANDOM_HEADER_SIZE], uint8_t *output, size_t output_capacity,
                                   size_t *output_size)
{
    return xx_zipcrypto_encrypt_envelope_progress(input, input_size, password, password_size, crc32, last_mod_time, has_data_descriptor, random_header, output,
                                                  output_capacity, output_size, NULL);
}

bool xx_zipcrypto_encrypt_envelope_progress(const uint8_t *input, size_t input_size, const uint8_t *password, size_t password_size, uint32_t crc32,
                                            uint16_t last_mod_time, bool has_data_descriptor, const uint8_t random_header[XX_ZIPCRYPTO_RANDOM_HEADER_SIZE],
                                            uint8_t *output, size_t output_capacity, size_t *output_size, xx_pd_struct *pd)
{
    xx_zipcrypto_state state;
    uint8_t header[XX_ZIPCRYPTO_HEADER_SIZE];
    size_t envelope_size;
    size_t index;
    size_t written = 0;
    bool success = false;

    if (output_size) {
        *output_size = 0U;
    }
    if (xx_pd_is_stopped(pd)) return false;
    if ((input_size > 0U && !input) || (password_size > 0U && !password) || !random_header || !output || input_size > SIZE_MAX - XX_ZIPCRYPTO_HEADER_SIZE) {
        return false;
    }

    envelope_size = XX_ZIPCRYPTO_HEADER_SIZE + input_size;
    if (envelope_size > output_capacity) {
        return false;
    }

    for (index = 0U; index < XX_ZIPCRYPTO_RANDOM_HEADER_SIZE; ++index) {
        header[index] = random_header[index];
    }
    header[XX_ZIPCRYPTO_HEADER_SIZE - 1U] = xx_zipcrypto_verifier_byte(crc32, last_mod_time, has_data_descriptor);

    if (!xx_zipcrypto_initialize(&state, password, password_size, pd)) goto cleanup;
    for (index = 0U; index < XX_ZIPCRYPTO_HEADER_SIZE; ++index) {
        output[index] = xx_zipcrypto_encrypt_byte(&state, header[index]);
    }
    written = XX_ZIPCRYPTO_HEADER_SIZE;
    for (index = 0U; index < input_size; ++index) {
        if ((index & 4095U) == 0 && xx_pd_is_stopped(pd)) goto cleanup;
        output[XX_ZIPCRYPTO_HEADER_SIZE + index] = xx_zipcrypto_encrypt_byte(&state, input[index]);
        ++written;
    }
    if (xx_pd_is_stopped(pd)) goto cleanup;

    if (output_size) {
        *output_size = envelope_size;
    }
    success = true;
cleanup:
    if (!success && written) xx_zipcrypto_secure_clear(output, written);
    xx_zipcrypto_secure_clear(header, sizeof(header));
    xx_zipcrypto_secure_clear(&state, sizeof(state));
    return success;
}

bool xx_zipcrypto_decrypt_envelope(const uint8_t *envelope, size_t envelope_size, const uint8_t *password, size_t password_size, uint32_t crc32, uint16_t last_mod_time,
                                   bool has_data_descriptor, uint8_t *output, size_t output_capacity, size_t *output_size)
{
    return xx_zipcrypto_decrypt_envelope_progress(envelope, envelope_size, password, password_size, crc32, last_mod_time, has_data_descriptor, output, output_capacity,
                                                  output_size, NULL);
}

/* Shared decrypt body. The caller supplies an already-seeded cipher state (from
 * a password or from a known key-state triple) and this routine verifies the
 * 12-byte header check byte and, when it matches, decrypts the payload. The
 * state is consumed (mutated) and left to the caller to clear. */
static bool xx_zipcrypto_decrypt_seeded(xx_zipcrypto_state *state, const uint8_t *envelope, size_t envelope_size, uint32_t crc32, uint16_t last_mod_time,
                                        bool has_data_descriptor, uint8_t *output, size_t output_capacity, size_t *output_size, xx_pd_struct *pd)
{
    uint8_t header[XX_ZIPCRYPTO_HEADER_SIZE];
    size_t payload_size;
    size_t index;
    size_t written = 0;
    bool success = false;

    payload_size = envelope_size - XX_ZIPCRYPTO_HEADER_SIZE;

    for (index = 0U; index < XX_ZIPCRYPTO_HEADER_SIZE; ++index) {
        header[index] = xx_zipcrypto_decrypt_byte(state, envelope[index]);
    }

    if (header[XX_ZIPCRYPTO_HEADER_SIZE - 1U] != xx_zipcrypto_verifier_byte(crc32, last_mod_time, has_data_descriptor)) {
        goto cleanup;
    }

    for (index = 0U; index < payload_size; ++index) {
        if ((index & 4095U) == 0 && xx_pd_is_stopped(pd)) goto cleanup;
        output[index] = xx_zipcrypto_decrypt_byte(state, envelope[XX_ZIPCRYPTO_HEADER_SIZE + index]);
        ++written;
    }
    if (xx_pd_is_stopped(pd)) goto cleanup;

    if (output_size) {
        *output_size = payload_size;
    }
    success = true;

cleanup:
    if (!success && written) xx_zipcrypto_secure_clear(output, written);
    xx_zipcrypto_secure_clear(header, sizeof(header));
    return success;
}

bool xx_zipcrypto_decrypt_envelope_progress(const uint8_t *envelope, size_t envelope_size, const uint8_t *password, size_t password_size, uint32_t crc32,
                                            uint16_t last_mod_time, bool has_data_descriptor, uint8_t *output, size_t output_capacity, size_t *output_size,
                                            xx_pd_struct *pd)
{
    xx_zipcrypto_state state;
    bool success = false;

    if (output_size) {
        *output_size = 0U;
    }
    if (xx_pd_is_stopped(pd)) return false;

    if (!envelope || envelope_size < XX_ZIPCRYPTO_HEADER_SIZE || (password_size > 0U && !password)) {
        return false;
    }
    if (envelope_size - XX_ZIPCRYPTO_HEADER_SIZE > output_capacity || (envelope_size - XX_ZIPCRYPTO_HEADER_SIZE > 0U && !output)) {
        return false;
    }

    if (xx_zipcrypto_initialize(&state, password, password_size, pd)) {
        success = xx_zipcrypto_decrypt_seeded(&state, envelope, envelope_size, crc32, last_mod_time, has_data_descriptor, output, output_capacity, output_size, pd);
    }
    xx_zipcrypto_secure_clear(&state, sizeof(state));
    return success;
}

bool xx_zipcrypto_decrypt_envelope_keystate(const uint8_t *envelope, size_t envelope_size, uint32_t key0, uint32_t key1, uint32_t key2, uint32_t crc32,
                                            uint16_t last_mod_time, bool has_data_descriptor, uint8_t *output, size_t output_capacity, size_t *output_size,
                                            xx_pd_struct *pd)
{
    xx_zipcrypto_state state;
    bool success = false;

    if (output_size) {
        *output_size = 0U;
    }
    if (xx_pd_is_stopped(pd)) return false;

    if (!envelope || envelope_size < XX_ZIPCRYPTO_HEADER_SIZE) {
        return false;
    }
    if (envelope_size - XX_ZIPCRYPTO_HEADER_SIZE > output_capacity || (envelope_size - XX_ZIPCRYPTO_HEADER_SIZE > 0U && !output)) {
        return false;
    }

    state.key0 = key0;
    state.key1 = key1;
    state.key2 = key2;
    success = xx_zipcrypto_decrypt_seeded(&state, envelope, envelope_size, crc32, last_mod_time, has_data_descriptor, output, output_capacity, output_size, pd);
    xx_zipcrypto_secure_clear(&state, sizeof(state));
    return success;
}

size_t xx_zipcrypto_keystate_count(void)
{
    return (size_t)XX_ZIPCRYPTO_KEYSTATE_COUNT;
}

bool xx_zipcrypto_keystate_lookup(size_t index, uint32_t *key0, uint32_t *key1, uint32_t *key2)
{
    if (index >= (size_t)XX_ZIPCRYPTO_KEYSTATE_COUNT) {
        return false;
    }
    if (key0) *key0 = xx_zipcrypto_keystate_table[index][0];
    if (key1) *key1 = xx_zipcrypto_keystate_table[index][1];
    if (key2) *key2 = xx_zipcrypto_keystate_table[index][2];
    return true;
}

bool xx_zipcrypto_recover_keystate(const uint8_t *header12, uint32_t crc32, uint16_t last_mod_time, bool has_data_descriptor, size_t start_index, size_t *out_index)
{
    size_t index;
    uint8_t verifier;

    if (!header12) {
        return false;
    }
    verifier = xx_zipcrypto_verifier_byte(crc32, last_mod_time, has_data_descriptor);
    for (index = start_index; index < (size_t)XX_ZIPCRYPTO_KEYSTATE_COUNT; ++index) {
        xx_zipcrypto_state state;
        uint8_t check;
        size_t j;
        state.key0 = xx_zipcrypto_keystate_table[index][0];
        state.key1 = xx_zipcrypto_keystate_table[index][1];
        state.key2 = xx_zipcrypto_keystate_table[index][2];
        check = 0U;
        for (j = 0U; j < XX_ZIPCRYPTO_HEADER_SIZE; ++j) {
            check = xx_zipcrypto_decrypt_byte(&state, header12[j]);
        }
        xx_zipcrypto_secure_clear(&state, sizeof(state));
        if (check == verifier) {
            if (out_index) *out_index = index;
            return true;
        }
    }
    return false;
}
