/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IBM TERSE (TRSMAIN / AMATERSE): recycles the pair tree's nodes in the same
 * order as XTERSEDecoder / TerseWalker.  See xx_terse.h for the format.
 */
#include "xxfclib/algo/terse/xx_terse.h"

#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"

#define TERSE_NODES 4096U      /* 0x000 .. 0xFFF                            */
#define TERSE_MARK 0x100       /* record mark, stands for no output         */
#define TERSE_FIRST_NODE 0x101 /* first recyclable node                     */
#define TERSE_LAST_NODE 0xffe  /* last recyclable node                      */

/* The whole decoder state.  It lives in a heap block owned by the call, never
 * in a module-level array: this decoder is called from several threads. */
typedef struct terse_state {
    const uint8_t *input;
    size_t input_size;
    size_t position;
    uint32_t bits;
    int bit_count;
    uint8_t *output; /* NULL when only measuring                          */
    size_t limit;
    size_t count;
    int symbols; /* the defined ones are 0 .. symbols - 1 */
    /* What a node stands for, as the output range of the two codes it was
     * linked from. */
    size_t start[TERSE_NODES];
    size_t length[TERSE_NODES];
    uint16_t left[TERSE_NODES];
    uint16_t right[TERSE_NODES];
    uint16_t weights[TERSE_NODES]; /* how many children point at the node */
    /* The zero-weight nodes in the order they were released, a circular list
     * through node 0. */
    uint16_t next[TERSE_NODES];
    uint16_t prev[TERSE_NODES];
} terse_state;

/* The reference sanity probe over the first five 12-bit codes.  Even and odd
 * codes are read by two different helpers, which is why the cursor advances by
 * one byte and then by two: a pair of 12-bit MSB-first codes spans three bytes,
 * so the even code is (b[p] << 4) | (b[p+1] >> 4) and the odd one is
 * ((b[p] & 0x0F) << 8) | b[p+1].  This really is reading codes 0..4, and the
 * rising limits (0x101, 0x101, 0x102, 0x103, 0x104) are the number of symbols
 * that can be defined by that point: the record mark always is, and the second
 * code links the first node. */
static bool terse_probe(const uint8_t *data, size_t size, size_t offset)
{
    static const int limits[5] = {0x101, 0x101, 0x102, 0x103, 0x104};
    size_t position = offset;
    int i;

    if (size < offset + 8U) return false;

    for (i = 0; i < 5; ++i) {
        int value;
        if (i & 1) {
            value = (int)((((uint32_t)(data[position] & 0x0fU)) << 8) + (uint32_t)data[position + 1U]) - 1;
            position += 2U;
        } else {
            value = (int)(((uint32_t)data[position] * 16U) + ((uint32_t)data[position + 1U] >> 4)) - 1;
            position += 1U;
        }
        if (value < 0 || value >= limits[i]) return false;
    }
    return true;
}

bool xx_terse_detect(const uint8_t *input, size_t input_size, size_t *header_size)
{
    bool header_ok = false;

    if (header_size) *header_size = 0U;
    if (!input || input_size < 5U) return false;

    /* 0xA5698901 read little-endian, i.e. the bytes 01 89 69 A5. */
    if (input[0] == 0x01U && input[1] == 0x89U && input[2] == 0x69U && input[3] == 0xa5U) {
        if (header_size) *header_size = 4U;
        return true;
    }
    if (input_size < 12U) return false;

    if (input[0] == 0x05U && input[1] < 2U && (input[2] | input[3]) != 0U && input[4] == 0U && input[5] == 0U && input[6] == 0U && input[7] == 0U && input[8] == 0U &&
        input[9] == 0U && input[10] == 0U && input[11] == 0U) {
        header_ok = true;
    }
    if (!header_ok && input[0] == 0x09U && input[1] < 2U && (input[2] | input[3]) != 0U && input[4] != 0U && input[8] == 0U && input[9] == 0U && input[10] == 0U &&
        input[11] == 0U) {
        header_ok = true;
    }
    if (!header_ok && input[0] == 0x02U && input[1] < 2U && (input[2] | input[3]) != 0U && input[4] != 0U && input[8] == 0U && input[9] == 0U && input[10] == 0U &&
        input[11] == 0U) {
        header_ok = true;
    }
    if (!header_ok) return false;
    if (input_size <= 0x13U) return false;
    if (!terse_probe(input, input_size, 12U)) return false;

    if (header_size) *header_size = 12U;
    return true;
}

/* 12 bits, MSB first, out of a 32-bit MSB-aligned accumulator. */
static bool terse_get_code(terse_state *state, int *code)
{
    while (state->bit_count <= 11) {
        uint32_t byte;
        if (state->position >= state->input_size) return false;
        byte = (uint32_t)state->input[state->position];
        state->position++;
        state->bits = (uint32_t)(state->bits + (byte << (24 - state->bit_count)));
        state->bit_count += 8;
    }
    *code = (int)(state->bits >> 20);
    state->bits = (uint32_t)(state->bits << 12);
    state->bit_count -= 12;
    return true;
}

/* Append what a symbol stands for.  The two codes of a node were written next
 * to each other, so its bytes are still there to be copied.  Fails for a node
 * that was never linked: like the probe, this tells damaged data and streams of
 * another kind from real ones, which nothing else in the format does. */
static bool terse_emit(terse_state *state, int symbol)
{
    size_t length = (symbol < TERSE_MARK) ? 1U : state->length[symbol];

    if (symbol >= state->symbols || length > state->limit - state->count) return false;
    if (state->output) {
        uint8_t *target = state->output + state->count;

        if (symbol < TERSE_MARK) {
            *target = (uint8_t)symbol;
        } else {
            xx_rt_memcpy(target, state->output + state->start[symbol], length);
        }
    }
    state->count += length;
    return true;
}

static void terse_free_append(terse_state *state, int node)
{
    int tail = (int)state->prev[0];

    state->next[tail] = (uint16_t)node;
    state->prev[node] = (uint16_t)tail;
    state->next[node] = 0U;
    state->prev[0] = (uint16_t)node;
}

static void terse_free_remove(terse_state *state, int node)
{
    int before = (int)state->prev[node];
    int after = (int)state->next[node];

    state->next[before] = (uint16_t)after;
    state->prev[after] = (uint16_t)before;
}

static void terse_ref(terse_state *state, int symbol)
{
    if (symbol > TERSE_MARK && state->weights[symbol]++ == 0U) terse_free_remove(state, symbol);
}

static void terse_unref(terse_state *state, int symbol)
{
    if (symbol > TERSE_MARK && --state->weights[symbol] == 0U) terse_free_append(state, symbol);
}

static void terse_init(terse_state *state, const uint8_t *input, size_t input_size, size_t header_size, uint8_t *output, size_t limit)
{
    int i;

    xx_rt_memset(state, 0, sizeof(*state));
    state->input = input;
    state->input_size = input_size;
    state->position = header_size;
    state->output = output;
    state->limit = limit;
    state->symbols = TERSE_FIRST_NODE;

    for (i = TERSE_FIRST_NODE; i <= TERSE_LAST_NODE; ++i) terse_free_append(state, i);
}

/* The decode loop, shared by both entry points.  With state->output NULL
 * nothing is kept and only the lengths are added up. */
static bool terse_run(terse_state *state)
{
    int code = 0;
    int previous;
    size_t previous_start = 0U;

    if (!terse_get_code(state, &code)) return false;
    if (code == 0) return true;
    previous = code - 1;
    if (!terse_emit(state, previous)) return false;

    for (;;) {
        size_t start = state->count;
        int node;

        if (!terse_get_code(state, &code)) return false;
        if (code == 0) return true;
        code--;
        if (!terse_emit(state, code)) return false;

        /* Never empty: the node linked last has no references yet. */
        node = (int)state->next[0];
        /* It would become its own child, so nothing but the end code can follow. */
        if (code == node) return terse_get_code(state, &code) && code == 0;
        if (node == state->symbols) state->symbols++;
        terse_free_remove(state, node);
        terse_unref(state, (int)state->left[node]);
        terse_unref(state, (int)state->right[node]);
        state->left[node] = (uint16_t)previous;
        state->right[node] = (uint16_t)code;
        terse_ref(state, previous);
        terse_ref(state, code);
        terse_free_append(state, node);
        state->start[node] = previous_start;
        state->length[node] = state->count - previous_start;

        previous = code;
        previous_start = start;
    }
}

/*
 * One core routine for both entry points.
 *
 * DEVIATION FROM THE REFERENCE, deliberate: XTERSEDecoder::measure() and
 * ::decode() both ignore the return value of TerseWalker::run() and keep
 * whatever a truncated stream produced before the cut.  This library's contract
 * forbids reporting a partial decode as success, so a stream that runs out of
 * input before its end code fails here instead.  A stream that terminates
 * cleanly produces byte-for-byte the same output either way.
 */
static bool terse_core(const uint8_t *input, size_t input_size, uint8_t *output, size_t limit, size_t *produced, size_t *consumed)
{
    terse_state *state;
    size_t header_size = 0U;
    bool ok;

    if (produced) *produced = 0U;
    if (consumed) *consumed = 0U;
    /* limit == 0 is legal: a stream whose first code is the end code decodes
     * to nothing, and any byte produced then trips the overflow check. */
    if (!input) return false;
    if (!xx_terse_detect(input, input_size, &header_size)) return false;
    if (input_size <= header_size) return false;

    state = (terse_state *)xx_mem_alloc(sizeof(*state));
    if (!state) return false;
    terse_init(state, input, input_size, header_size, output, limit);

    ok = terse_run(state);
    if (ok) {
        /* Whole bytes still sitting unread in the bit cache were never part of
         * the stream: a caller checking that a container ends exactly at EOF
         * needs the position the decoder actually reached. */
        size_t buffered = (size_t)(state->bit_count / 8);
        if (produced) *produced = state->count;
        if (consumed) {
            *consumed = state->position > buffered ? state->position - buffered : 0U;
        }
    }
    xx_mem_free(state);
    return ok;
}

bool xx_terse_decode_memory(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written)
{
    size_t produced = 0U;

    if (written) *written = 0U;
    if (!output) return false;
    if (!terse_core(input, input_size, output, output_size, &produced, NULL)) {
        return false;
    }
    if (produced != output_size) return false;
    if (written) *written = produced;
    return true;
}

bool xx_terse_scan_memory(const uint8_t *input, size_t input_size, size_t max_output, size_t *consumed, size_t *produced)
{
    if (consumed) *consumed = 0U;
    if (produced) *produced = 0U;
    if (max_output == 0U) return false;
    if (max_output > XX_TERSE_MAX_UNCOMPRESSED_SIZE) {
        max_output = XX_TERSE_MAX_UNCOMPRESSED_SIZE;
    }
    return terse_core(input, input_size, NULL, max_output, produced, consumed);
}
