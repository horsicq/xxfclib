/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * Later GEA format reference: Copyright (c) 2026 Aron Strandberg.
 * Copyright (c) 2006-2009 The Gentee Group. All rights reserved.
 * See LICENSE.gea-unpack and LICENSE.GENTEE.
 * SPDX-License-Identifier: MIT
 *
 * Gentee installer (the script-driven setup builder from gentee.com).
 *
 * Ported from the XArchive reference modules installers/xgentee.cpp and
 * Algos/xgenteedecoder.cpp (MIT, Copyright (c) 2026 hors), restructured to
 * stream from the device instead of loading the payload into memory.
 *
 * Carrier: a 7.5 KB PE32 stub ("Gentee installer" at 0x1000).  Its header
 * padding holds a 12-byte locator at file offset 0x3F0:
 *   +0 u32 payload offset (0x1E00 normally, further out when the stub's
 *          resources were rebuilt and the overlay starts later)
 *   +4 u32 length of the first block (u32 size word plus its bit stream)
 *   +8 u32 decoded size of the first block
 * The locator is used when it points into the overlay; otherwise the
 * payload is looked for at the overlay start.  Nothing is executed.
 *
 * Payload: a chain of blocks, each
 *   u32 decoded size, then an MSB-first bit stream that ends as soon as that
 *   many bytes were produced (the leftover bits of the last byte are dropped)
 * No block stores its packed length, so the chain is walked by decoding it.
 * The first block is the installer runtime (ginstall.dll); every build ships
 * the same one, so its stream always starts AB 67 A7 36 FF 4D FB 6F, which is
 * what identifies the format.
 *
 * Codec: LZ77 over a 0x8000 window with three adaptive Huffman trees.
 *   main tree, 0x112 symbols: < 0x100 literal; 0x100 + n a match of length
 *     n + 3, n == 0x11 escaping into the length tree (0xED symbols) for
 *     0x11 + s + 3.
 *   distance tree, 0x22 symbols: < 0x1E a slot base plus extra bits read
 *     LOW BIT FIRST; 0x1E..0x21 one of four recent distances.  Every distance
 *     then moves to the front of the recent list.
 *   the match source is window[pos - length - distance].
 * A tree starts as the Huffman tree of weights 1..n built with the reference
 * builder's quirky minimum selection; after each symbol the leaf's weight is
 * raised along the path to the root, swapping a node with its uncle once the
 * uncle is no heavier, and every weight is halved when the root reaches
 * 0x200.  The trees therefore depend on every earlier symbol of their state.
 *
 * Layout after the runtime block (whose state is then reset):
 *   20 raw bytes   u32 at +0 is the archive end as a file offset; u16 at +14
 *                  is zero or 0x0100 (observed in a signed carrier). Bit 0
 *                  marks protected commands and is not supported here.
 *   2 blocks       language strings and a table, decoded and dropped
 *   command blocks same state as the two above; u16 tag at +0, body at +3.
 *                  0x87F0 ends the archive; 0x87F4 is a file member:
 *                    +0x00 u32 attributes   +0x04 i32 size   +0x08 FILETIME
 *                    +0x19 u8  0 = data follows stored, else as one block
 *                    +0x1F asciiz name ("#setuppath#\dir\file")
 *                  every other tag is an installer action and is skipped.
 * Compressed member blocks share ONE decoder state of their own, so member k
 * can only be decoded after the compressed members before it.  Listing walks
 * the whole chain; extraction replays only the member data blocks, whose
 * offsets the listing recorded.  A chain cut off inside a member's data (a
 * truncated carrier) lists that member as a record whose extraction fails.
 * Once the payload signature is found, the walk always reports the extent
 * it read, even when the chain yields nothing, so a format search skips the
 * decoded bytes instead of decoding them again from every stub before them.
 *
 * Early GEA1 / PPM variant: xx_gentee_gea.c locates the section descriptor,
 * validates the runtime/script CRC and bounded volume/table, and reads solid
 * PPM groups using xx_gentee_ppm.c. This adapter retains the existing naming
 * policy. A complete group is validated in private memory before any member
 * bytes are written; protected groups fail.
 * Later GEA 1.0/2.0 uses xx_gentee_later.c and xx_gentee_lzge.c with bounded
 * reads, member CRCs, and the same PPM model. It does not load the whole file.
 */

#include "../../xx_format_io_helpers.h"
#include "../../xx_extract_names.h"
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/installer/gentee_installer/xx_gentee_installer.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/data/xx_pd.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/global/xx_global.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <limits.h>
#include "xxfclib/data/xx_data.h"
#include "xx_gentee_gea.h"
#include "xx_gentee_later.h"
#include "../../../fs/platforms/xx_fs_platform.h"
#include "../../../io/xx_io_policy.h"

#ifdef GENTEE_INSTALLER
#define XX_GENTEE_INSTALLER_FILE_TYPE XX_FILE_TYPE_GENTEE_INSTALLER
#else
#define XX_GENTEE_INSTALLER_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define GI_LOCATOR_OFFSET 0x3F0
#define GI_LOCATOR_SIZE 12U
#define GI_PAYLOAD_HEADER 12U
#define GI_MAX_LFANEW 0x10000U
#define GI_MAX_SECTIONS 96U
#define GI_MAX_RUNTIME 0x100000U
/* The two blocks after the header hold language strings and a table; the
 * corpus has them at 38..18,194 bytes, so 4 MiB leaves a wide margin while
 * keeping a walk that fails there cheap. */
#define GI_MAX_SKIPPED_BLOCK 0x400000U
#define GI_ARCHIVE_HEADER 20U
#define GI_ARCHIVE_HEADER_FLAG 14U
#define GI_SKIPPED_BLOCKS 2U
#define GI_CMD_HEADER 3U
#define GI_MAX_CMD 0x10000U
#define GI_RECORD_MIN 0x1EU
#define GI_RECORD_SIZE_OFFSET 4U
#define GI_RECORD_TIME_OFFSET 8U
#define GI_RECORD_STORED_OFFSET 0x19U
#define GI_RECORD_NAME_OFFSET 0x1FU
#define GI_TAG_END 0x87F0U
#define GI_TAG_FILE 0x87F4U
/* Compression settings command: body byte 1 is 0 for one shared (solid)
 * decoder state over all compressed members, 2 for a fresh state per member
 * (3D Pacman Setup 1.5: its second member only decodes from a reset state). */
#define GI_TAG_COMPRESSION 0x87F3U
#define GI_COMPRESSION_PER_FILE 2U
/* A setup program with this many files is not plausible; the caps only keep
 * a crafted chain from growing the member table or the walk without bound. */
#define GI_MAX_MEMBERS 100000U
#define GI_MAX_COMMANDS 4000000UL
/* Installer paths stay far below MAX_PATH; a command block may be 64 KiB,
 * so without these a crafted chain could make the name table gigabytes. */
#define GI_MAX_NAME 1024U
#define GI_MAX_NAME_BYTES 0x800000U
/* Blocks store no packed length, so listing decodes every command.  The
 * corpus has at most 3,367 bytes of non-file commands per installer (largest
 * 613), so these caps are far above real setups but keep a crafted chain of
 * 64 KiB commands from costing minutes of CPU per walk. */
#define GI_MAX_OTHER_CMD_BYTES 0x400000UL
#define GI_MAX_ALL_CMD_BYTES 0x4000000UL

#define GI_WINDOW 0x8000U
#define GI_MAIN_SYMBOLS 0x112
#define GI_DIST_SYMBOLS 0x22
#define GI_LEN_SYMBOLS 0xED
#define GI_MAX_NODES (2 * GI_MAIN_SYMBOLS)
#define GI_DIST_SLOTS 30
#define GI_RECENT 4
#define GI_MAX_WEIGHT 0x200
#define GI_LENGTH_ESCAPE 0x11
#define GI_MIN_LENGTH 3

#define GI_PD_MASK 0xFFFFUL

static const uint8_t g_gi_signature[8] = {0xAB, 0x67, 0xA7, 0x36, 0xFF, 0x4D, 0xFB, 0x6F};

static const uint8_t g_gi_dist_bits[GI_DIST_SLOTS] = {0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/* ---------------------------------------------------------------------- */
/* Small helpers                                                           */

static bool gi_read_at(xx_io_device *device, int64_t offset, void *buffer, size_t size)
{
    const size_t io_capacity = xx_get_file_buffer_size();
    if (!device || (!buffer && size != 0U)) return false;
    return xx_format_read_exact_abs(device, offset, buffer, size, io_capacity);
}

static bool gi_stopped(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}

/* ---------------------------------------------------------------------- */
/* Carrier                                                                 */

typedef struct gi_location_s {
    int64_t total;   /**< Bytes from base to the end of the device. */
    int64_t overlay; /**< Base-relative end of the PE image. */
    int64_t payload; /**< Base-relative payload start. */
    uint32_t runtime_size;
} gi_location;

static bool gi_payload_header_ok(const uint8_t *h, uint32_t *runtime)
{
    uint32_t size = xx_data_get_u32(h, 4, 0, false);
    if (size == 0U || size >= GI_MAX_RUNTIME || xx_rt_memcmp(h + 4U, g_gi_signature, sizeof(g_gi_signature)) != 0) return false;
    if (runtime) *runtime = size;
    return true;
}

/* Reads just enough of the PE to know where its image ends, then looks for
 * the payload header at the stub's locator and at the overlay start.  At
 * most five small reads, so it is cheap enough for every MZ file. */
static bool gi_locate(Abstractformat *format, gi_location *out)
{
    uint8_t mz[0x40];
    uint8_t nt[24];
    uint8_t sections[GI_MAX_SECTIONS * 40U];
    uint8_t head[GI_PAYLOAD_HEADER];
    int64_t base, total, table, overlay = 0, candidate;
    uint32_t lfanew, nsec, optsz, index, runtime = 0U;
    if (!format || !format->device || !out || format->base_address < 0) return false;
    base = format->base_address;
    total = xx_io_total_size(format->device);
    if (total < base) return false;
    total -= base;
    if (total < (int64_t)(GI_LOCATOR_OFFSET + GI_LOCATOR_SIZE)) return false;
    if (!gi_read_at(format->device, base, mz, sizeof(mz)) || mz[0] != 'M' || mz[1] != 'Z') return false;
    lfanew = xx_data_get_u32(mz + 0x3C, 4, 0, false);
    if (lfanew < 0x40U || lfanew > GI_MAX_LFANEW || (int64_t)lfanew + (int64_t)sizeof(nt) > total || !gi_read_at(format->device, base + lfanew, nt, sizeof(nt)) ||
        nt[0] != 'P' || nt[1] != 'E' || nt[2] != 0 || nt[3] != 0)
        return false;
    nsec = xx_data_get_u16(nt + 6, 2, 0, false);
    optsz = xx_data_get_u16(nt + 20, 2, 0, false);
    if (nsec == 0U || nsec > GI_MAX_SECTIONS) return false;
    table = (int64_t)lfanew + 24 + (int64_t)optsz;
    if (table + (int64_t)nsec * 40 > total || !gi_read_at(format->device, base + table, sections, nsec * 40U)) return false;
    for (index = 0U; index < nsec; ++index) {
        const uint8_t *s = sections + index * 40U;
        int64_t raw_size = (int64_t)xx_data_get_u32(s + 16, 4, 0, false);
        int64_t raw_ptr = (int64_t)xx_data_get_u32(s + 20, 4, 0, false);
        if (raw_size != 0 && raw_ptr + raw_size > overlay) overlay = raw_ptr + raw_size;
    }
    if (overlay <= 0 || overlay + (int64_t)GI_PAYLOAD_HEADER > total) return false;

    /* The locator in the stub's header padding. */
    {
        uint8_t locator[GI_LOCATOR_SIZE];
        if (gi_read_at(format->device, base + GI_LOCATOR_OFFSET, locator, sizeof(locator))) {
            candidate = (int64_t)xx_data_get_u32(locator, 4, 0, false);
            if (candidate >= overlay && candidate + (int64_t)GI_PAYLOAD_HEADER <= total && gi_read_at(format->device, base + candidate, head, sizeof(head)) &&
                gi_payload_header_ok(head, &runtime)) {
                out->total = total;
                out->overlay = overlay;
                out->payload = candidate;
                out->runtime_size = runtime;
                return true;
            }
        }
    }
    /* Otherwise the payload has to open the overlay. */
    if (!gi_read_at(format->device, base + overlay, head, sizeof(head)) || !gi_payload_header_ok(head, &runtime)) return false;
    out->total = total;
    out->overlay = overlay;
    out->payload = overlay;
    out->runtime_size = runtime;
    return true;
}

/* ---------------------------------------------------------------------- */
/* Buffered bit input                                                      */

typedef struct gi_input_s {
    xx_io_device *device;
    int64_t next; /**< Absolute offset of the next byte to buffer. */
    int64_t end;  /**< Absolute end of readable data. */
    size_t length;
    size_t position;
    uint32_t count; /**< Bits left in current. */
    uint8_t current;
    uint8_t *buffer;
    size_t io_capacity;
} gi_input;

static gi_input *gi_input_create(void)
{
    const size_t capacity = xx_get_file_buffer_size();
    gi_input *in;
    if (capacity > SIZE_MAX - sizeof(*in)) return NULL;
    in = (gi_input *)xx_mem_calloc(1U, sizeof(*in) + capacity);
    if (!in) return NULL;
    in->buffer = (uint8_t *)(in + 1);
    in->io_capacity = capacity;
    return in;
}

static void gi_in_seek(gi_input *in, int64_t offset)
{
    in->next = offset;
    in->length = 0U;
    in->position = 0U;
    in->count = 0U;
}

static int64_t gi_in_tell(const gi_input *in)
{
    return in->next - (int64_t)(in->length - in->position);
}

static bool gi_in_byte(gi_input *in, uint8_t *value)
{
    if (in->position >= in->length) {
        int64_t left = in->end - in->next;
        size_t want;
        if (left <= 0) return false;
        want = left < (int64_t)in->io_capacity ? (size_t)left : in->io_capacity;
        if (!gi_read_at(in->device, in->next, in->buffer, want)) return false;
        in->next += (int64_t)want;
        in->length = want;
        in->position = 0U;
    }
    *value = in->buffer[in->position++];
    return true;
}

/* Blocks start on a byte boundary: the bits left over are dropped. */
static void gi_in_align(gi_input *in)
{
    in->count = 0U;
}

static bool gi_in_u32(gi_input *in, uint32_t *value)
{
    uint8_t b[4];
    size_t index;
    gi_in_align(in);
    for (index = 0U; index < 4U; ++index)
        if (!gi_in_byte(in, &b[index])) return false;
    *value = xx_data_get_u32(b, 4, 0, false);
    return true;
}

static int gi_in_bit(gi_input *in)
{
    int result;
    if (in->count == 0U) {
        if (!gi_in_byte(in, &in->current)) return -1;
        in->count = 8U;
    }
    --in->count;
    result = (in->current >> 7U) & 1;
    in->current = (uint8_t)(in->current << 1U);
    return result;
}

/* ---------------------------------------------------------------------- */
/* Adaptive Huffman tree                                                   */

typedef struct gi_tree_s {
    int32_t weight[GI_MAX_NODES];
    int16_t parent[GI_MAX_NODES];
    int16_t left[GI_MAX_NODES];
    int16_t right[GI_MAX_NODES];
    int32_t symbols;
    int32_t nodes;
    int32_t root;
} gi_tree;

/* Builds the starting tree over weights 1..n.  The displaced minimum only
 * becomes the second minimum when that slot is still empty; the reference
 * builder does this and the tree shape depends on it. */
static bool gi_tree_init(gi_tree *t, int32_t symbols)
{
    int32_t i, count, total = symbols * 2 - 1, last = -1;
    t->symbols = symbols;
    for (i = 0; i < symbols * 2; ++i) {
        t->weight[i] = i < symbols ? i + 1 : 0;
        t->parent[i] = -1;
        t->left[i] = -1;
        t->right[i] = -1;
    }
    count = symbols;
    while (count < total) {
        int32_t m1 = -1, m2 = -1;
        for (i = 0; i < count; ++i) {
            if (t->parent[i] != -1) continue;
            if (m1 < 0 || t->weight[i] < t->weight[m1]) {
                if (m1 >= 0 && m2 < 0) m2 = m1;
                m1 = i;
            } else if (m2 < 0 || t->weight[i] < t->weight[m2]) {
                m2 = i;
            }
        }
        if (m1 < 0 || m2 < 0) break;
        t->weight[count] = t->weight[m1] + t->weight[m2];
        t->left[count] = (int16_t)m1;
        t->right[count] = (int16_t)m2;
        t->parent[m1] = (int16_t)count;
        t->parent[m2] = (int16_t)count;
        last = count;
        ++count;
    }
    t->nodes = count;
    if (last < 0) return false;
    t->parent[last] = -1;
    t->root = last;
    return true;
}

static int32_t gi_half(int32_t w)
{
    return w >= 0 ? w / 2 : -((1 - w) / 2);
}

/* Exchanges a with b and, when the heavier child of the node moved in
 * outweighs the sibling left behind, repeats once one level down. */
static bool gi_tree_swap(gi_tree *t, int32_t a, int32_t b)
{
    bool extra = true;
    int32_t guard;
    for (guard = 0; guard < 2; ++guard) {
        int32_t pa = t->parent[a], pb, sibling, heavy;
        if (pa < 0) return false;
        sibling = t->left[pa] == a ? t->right[pa] : t->left[pa];
        heavy = t->left[b];
        if (heavy >= 0) {
            if (t->right[b] < 0) return false;
            if (t->weight[t->left[b]] <= t->weight[t->right[b]]) heavy = t->right[b];
        }
        if (t->left[pa] == a) t->left[pa] = (int16_t)b;
        else t->right[pa] = (int16_t)b;
        pb = t->parent[b];
        if (pb < 0) return false;
        if (t->left[pb] == b) t->left[pb] = (int16_t)a;
        else t->right[pb] = (int16_t)a;
        t->parent[a] = (int16_t)pb;
        t->parent[b] = (int16_t)pa;
        if (!extra || heavy < 0 || sibling < 0 || t->weight[heavy] <= t->weight[sibling]) break;
        extra = false;
        t->weight[b] += t->weight[sibling] - t->weight[heavy];
        a = heavy;
        b = sibling;
    }
    return true;
}

static bool gi_tree_update(gi_tree *t, int32_t symbol)
{
    int32_t node = symbol, steps = 0;
    while (node >= 0) {
        int32_t par = t->parent[node];
        if (++steps > GI_MAX_NODES) return false;
        if (par >= 0 && t->parent[par] >= 0) {
            int32_t grand = t->parent[par];
            int32_t uncle = t->left[grand] == par ? t->right[grand] : t->left[grand];
            if (uncle < 0) return false;
            if (t->weight[uncle] <= t->weight[node] && !gi_tree_swap(t, node, uncle)) return false;
        }
        ++t->weight[node];
        node = t->parent[node];
    }
    if (t->weight[t->root] >= GI_MAX_WEIGHT) {
        int32_t i;
        for (i = 0; i < t->nodes; ++i) t->weight[i] = gi_half(t->weight[i]);
    }
    return true;
}

static int32_t gi_tree_symbol(gi_tree *t, gi_input *in)
{
    int32_t node = t->root, depth = 0;
    do {
        int bit = gi_in_bit(in);
        if (bit < 0 || ++depth > GI_MAX_NODES) return -1;
        node = bit ? t->right[node] : t->left[node];
        if (node < 0) return -1;
    } while (t->left[node] >= 0);
    if (node >= t->symbols || !gi_tree_update(t, node)) return -1;
    return node;
}

/* ---------------------------------------------------------------------- */
/* Decoder state and output                                                */

typedef struct gi_codec_s {
    gi_tree main_tree;
    gi_tree dist_tree;
    gi_tree len_tree;
    uint32_t recent[GI_RECENT];
    uint32_t position;
    uint8_t window[GI_WINDOW];
} gi_codec;

static bool gi_codec_reset(gi_codec *c)
{
    uint32_t i;
    if (!gi_tree_init(&c->main_tree, GI_MAIN_SYMBOLS) || !gi_tree_init(&c->dist_tree, GI_DIST_SYMBOLS) || !gi_tree_init(&c->len_tree, GI_LEN_SYMBOLS)) return false;
    for (i = 0U; i < GI_RECENT; ++i) c->recent[i] = i;
    c->position = 0U;
    xx_mem_zero(c->window, sizeof(c->window));
    return true;
}

typedef struct gi_sink_s {
    uint8_t *memory; /**< Memory target of capacity bytes, or NULL. */
    size_t capacity;
    size_t length;
    xx_io_device *device; /**< Device target, or NULL. */
    uint8_t *buffer;      /**< Captured-capacity staging for device. */
    size_t io_capacity;
    size_t staged;
    bool failed;
} gi_sink;

static bool gi_sink_flush(gi_sink *s)
{
    size_t done = 0U;
    if (!s || !s->device || s->failed) return !s || !s->failed;
    while (done < s->staged) {
        ssize_t amount = xx_io_write(s->device, s->buffer + done, s->staged - done);
        if (amount <= 0 || (size_t)amount > s->staged - done) {
            s->failed = true;
            return false;
        }
        done += (size_t)amount;
    }
    s->staged = 0U;
    return true;
}

static void gi_sink_put(gi_sink *s, uint8_t value)
{
    if (!s || s->failed) return;
    if (s->memory) {
        if (s->length >= s->capacity) {
            s->failed = true;
            return;
        }
        s->memory[s->length++] = value;
    }
    if (s->device) {
        s->buffer[s->staged++] = value;
        if (s->staged == s->io_capacity) (void)gi_sink_flush(s);
    }
}

static int32_t gi_dist_base(int32_t slot)
{
    int32_t base = 0, i;
    for (i = 0; i < slot; ++i) base += 1 << g_gi_dist_bits[i];
    return base;
}

/* Decodes one block body of exactly size bytes. */
static bool gi_unpack(gi_codec *c, gi_input *in, uint32_t size, gi_sink *sink, xx_pd_struct *pd)
{
    unsigned long counter = 0UL;
    while (size > 0U) {
        int32_t symbol;
        uint32_t length, distance;
        int32_t dsym;
        uint32_t index, source;
        if ((counter++ & GI_PD_MASK) == 0UL && gi_stopped(pd)) return false;
        if (sink && sink->failed) return false;
        symbol = gi_tree_symbol(&c->main_tree, in);
        if (symbol < 0) return false;
        if (symbol < 0x100) {
            gi_sink_put(sink, (uint8_t)symbol);
            c->window[c->position] = (uint8_t)symbol;
            c->position = (c->position + 1U) & (GI_WINDOW - 1U);
            --size;
            continue;
        }
        symbol -= 0x100;
        if (symbol >= GI_LENGTH_ESCAPE) {
            symbol = gi_tree_symbol(&c->len_tree, in);
            if (symbol < 0) return false;
            symbol += GI_LENGTH_ESCAPE;
        }
        length = (uint32_t)symbol + GI_MIN_LENGTH;
        dsym = gi_tree_symbol(&c->dist_tree, in);
        if (dsym < 0) return false;
        if (dsym < GI_DIST_SLOTS) {
            uint32_t extra = 0U, mask = 1U, bits = g_gi_dist_bits[dsym];
            for (index = 0U; index < bits; ++index) {
                int bit = gi_in_bit(in);
                if (bit < 0) return false;
                if (bit) extra |= mask;
                mask <<= 1U;
            }
            distance = (uint32_t)gi_dist_base(dsym) + extra;
        } else {
            distance = c->recent[dsym - GI_DIST_SLOTS];
        }
        index = 0U;
        while (index < GI_RECENT && c->recent[index] != distance) ++index;
        if (index > GI_RECENT - 1U) index = GI_RECENT - 1U;
        for (; index > 0U; --index) c->recent[index] = c->recent[index - 1U];
        c->recent[0] = distance;
        if (size < length) return false;
        size -= length;
        source = (c->position - length - distance) & (GI_WINDOW - 1U);
        for (index = 0U; index < length; ++index) {
            uint8_t value = c->window[source];
            gi_sink_put(sink, value);
            c->window[c->position] = value;
            source = (source + 1U) & (GI_WINDOW - 1U);
            c->position = (c->position + 1U) & (GI_WINDOW - 1U);
        }
    }
    return !(sink && sink->failed);
}

/* One block: its size word (checked against limit when limit != 0), then
 * the bit stream.  The input is left on the first byte not taken. */
static bool gi_block(gi_codec *c, gi_input *in, uint32_t limit, uint32_t *decoded, gi_sink *sink, xx_pd_struct *pd)
{
    uint32_t size;
    if (!gi_in_u32(in, &size) || (limit != 0U && size > limit)) return false;
    if (decoded) *decoded = size;
    if (!gi_unpack(c, in, size, sink, pd)) return false;
    gi_in_align(in);
    return true;
}

/* ---------------------------------------------------------------------- */
/* Member table                                                            */

typedef struct gi_member_s {
    char *name; /**< UTF-8, '/' separated, unique among safe names. */
    bool safe;
    bool stored;
    bool broken; /**< Its data is cut off or does not decode. */
    bool encrypted;
    uint32_t size;
    uint32_t attributes;
    uint64_t filetime;
    int64_t command_offset; /**< Absolute. */
    int64_t command_size;
    int64_t data_offset; /**< Absolute. */
    int64_t data_size;   /**< Bytes the member data occupies. */
} gi_member;

typedef struct gi_replay_s {
    gi_input *input;
    gi_codec *codec;
    uint8_t *out_buffer;
    size_t next; /**< Member whose data the codec would decode next. */
    size_t io_capacity;
} gi_replay;

typedef struct gi_list_s {
    gi_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    gi_location location;
    int64_t end; /**< Base-relative end of what was walked. */
    bool complete;
    bool per_file; /**< Every compressed member starts from a reset state. */
    gi_replay replay;
    xx_gea_archive *gea; /**< Early GEA1 variant; borrows gea_input. */
    uint8_t *gea_input;
    xx_later_archive *later; /**< Later GEA, reads bounded ranges on demand. */
    struct gi_volumes_s *volumes; /**< Companion files read by later; owned. */
    bool detached; /**< The later GEA lives in a companion volume-1 file. */
} gi_list;

static void gi_volumes_free(struct gi_volumes_s *volumes);

static void gi_list_free(void *opaque)
{
    gi_list *list = (gi_list *)opaque;
    size_t index;
    if (!list) return;
    /* A walk without names only counts: items stays NULL then. */
    if (list->items) {
        for (index = 0U; index < list->count; ++index)
            if (list->items[index].name) xx_mem_free(list->items[index].name);
        xx_mem_free(list->items);
    }
    if (list->replay.input) xx_mem_free(list->replay.input);
    if (list->replay.codec) xx_mem_free(list->replay.codec);
    if (list->replay.out_buffer) xx_mem_free(list->replay.out_buffer);
    xx_gea_close(list->gea);
    xx_later_close(list->later);
    gi_volumes_free(list->volumes);
    if (list->gea_input) xx_mem_free(list->gea_input);
    xx_mem_free(list);
}

static bool gi_list_add(gi_list *list, const gi_member *member)
{
    if (list->count >= GI_MAX_MEMBERS) return false;
    if (list->count == list->capacity) {
        size_t grown = list->capacity ? list->capacity * 2U : 16U;
        gi_member *items;
        if (grown > GI_MAX_MEMBERS) grown = GI_MAX_MEMBERS;
        items = (gi_member *)xx_mem_realloc(list->items, grown * sizeof(*items));
        if (!items) return false;
        list->items = items;
        list->capacity = grown;
    }
    list->items[list->count++] = *member;
    return true;
}

/* ---------------------------------------------------------------------- */
/* Names                                                                   */

static char gi_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

/* Case fold of one byte of a UTF-8 name made by gi_make_name, given the
 * byte before it.  Besides ASCII, the Latin-1 small letters U+00E0..U+00FE
 * (C3 A0..C3 BE, except the division sign C3 B7) fold onto their capitals
 * C3 80..C3 9E, as NTFS does.  0xC3 is never a continuation byte, so prev
 * is always a lead byte when it is 0xC3. */
static uint8_t gi_fold(uint8_t prev, uint8_t c)
{
    if (prev == 0xC3U && c >= 0xA0U && c <= 0xBEU && c != 0xB7U) return (uint8_t)(c - 0x20U);
    return (uint8_t)gi_upper((char)c);
}

/* True when the component's stem (before its first dot, trailing spaces
 * ignored) is a Windows device name. */
static bool gi_is_device(const uint8_t *comp, size_t length)
{
    static const char *const names[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", "CLOCK$"};
    size_t stem = 0U, index, k;
    while (stem < length && comp[stem] != '.') ++stem;
    while (stem > 0U && comp[stem - 1U] == ' ') --stem;
    for (index = 0U; index < sizeof(names) / sizeof(names[0]); ++index) {
        const char *n = names[index];
        for (k = 0U; k < stem && n[k]; ++k)
            if (gi_upper((char)comp[k]) != n[k]) break;
        if (k == stem && n[k] == 0) return true;
    }
    /* Windows also takes the Latin-1 superscripts 1, 2 and 3 as the digit
     * of COM#/LPT#. */
    if (stem == 4U && ((comp[3] >= '0' && comp[3] <= '9') || comp[3] == 0xB9U || comp[3] == 0xB2U || comp[3] == 0xB3U)) {
        char a = gi_upper((char)comp[0]), b = gi_upper((char)comp[1]), c = gi_upper((char)comp[2]);
        if ((a == 'C' && b == 'O' && c == 'M') || (a == 'L' && b == 'P' && c == 'T')) return true;
    }
    return false;
}

/* A name is extracted only when it is relative, has no empty, "." or ".."
 * (or dots-and-spaces-only) component, no control byte, no character that
 * Windows reserves and no device-name component.  A component ending in a
 * dot or a space is refused too: Windows drops those, so "a.txt." would land
 * on the file of a different member "a.txt". */
static bool gi_name_safe(const uint8_t *raw, size_t length)
{
    size_t start = 0U, index;
    if (length == 0U) return false;
    for (index = 0U; index < length; ++index) {
        uint8_t c = raw[index];
        if (c == 0x7FU || (!xx_extract_maps_names() && (c < 0x20U || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|'))) return false;
    }
    for (index = 0U; index <= length; ++index) {
        if (index == length || raw[index] == '\\' || raw[index] == '/') {
            size_t k;
            bool meaningful = false;
            if (index == start) return false;
            for (k = start; k < index; ++k)
                if (raw[k] != '.' && raw[k] != ' ') meaningful = true;
            if (!meaningful || raw[index - 1U] == '.' || raw[index - 1U] == ' ' || gi_is_device(raw + start, index - start)) return false;
            start = index + 1U;
        }
    }
    return true;
}

/* True when the component has the form of an 8.3 short alias: a stem of 1..8
 * bytes without '.', ending in '~' and one or more digits, and an optional
 * extension of at most 3 bytes.  On a volume that makes short names, such a
 * member would open the file an earlier long-named member was written to. */
static bool gi_short_alias(const uint8_t *comp, size_t length)
{
    size_t dot = length, index, tilde = 0U;
    bool found = false;
    for (index = length; index > 0U; --index)
        if (comp[index - 1U] == '.') {
            dot = index - 1U;
            break;
        }
    if (dot == 0U || dot > 8U || (dot < length && length - dot - 1U > 3U)) return false;
    for (index = 0U; index < dot; ++index) {
        if (comp[index] == '.') return false;
        if (comp[index] == '~') {
            tilde = index;
            found = true;
        }
    }
    if (!found || tilde + 1U >= dot) return false;
    for (index = tilde + 1U; index < dot; ++index)
        if (comp[index] < '0' || comp[index] > '9') return false;
    return true;
}

/* '\' becomes '/', bytes 0x80..0xFF are taken as Latin-1 and written as
 * UTF-8, control bytes and '%' as %XX, and '~' as '_' in a component of
 * 8.3 short-alias form.  suffix > 0 appends "_<suffix>" before the last
 * component's extension. */
static char *gi_make_name(const uint8_t *raw, size_t length, uint32_t suffix)
{
    static const char hex[] = "0123456789ABCDEF";
    char digits[12];
    size_t ndigits = 0U, out_length = 0U, index, insert = length, o = 0U;
    bool alias = false;
    char *name;
    if (suffix) {
        uint32_t v = suffix;
        size_t last_sep = 0U;
        bool has_sep = false;
        while (v && ndigits < sizeof(digits)) {
            digits[ndigits++] = (char)('0' + v % 10U);
            v /= 10U;
        }
        for (index = 0U; index < length; ++index)
            if (raw[index] == '\\' || raw[index] == '/') {
                last_sep = index;
                has_sep = true;
            }
        for (index = length; index > (has_sep ? last_sep + 1U : 0U); --index)
            if (raw[index - 1U] == '.') {
                insert = index - 1U;
                break;
            }
        if (insert == (has_sep ? last_sep + 1U : 0U)) insert = length;
    }
    for (index = 0U; index < length; ++index) {
        uint8_t c = raw[index];
        out_length += (c >= 0x80U) ? 2U : (c < 0x20U || c == 0x7FU || c == '%') ? 3U : 1U;
    }
    if (suffix) out_length += 1U + ndigits;
    name = (char *)xx_mem_alloc(out_length + 1U);
    if (!name) return NULL;
    for (index = 0U; index <= length; ++index) {
        uint8_t c;
        if (suffix && index == insert) {
            size_t d;
            name[o++] = '_';
            for (d = ndigits; d > 0U; --d) name[o++] = digits[d - 1U];
        }
        if (index == length) break;
        c = raw[index];
        if (index == 0U || raw[index - 1U] == '\\' || raw[index - 1U] == '/') {
            size_t end = index;
            while (end < length && raw[end] != '\\' && raw[end] != '/') ++end;
            alias = gi_short_alias(raw + index, end - index);
        }
        if (c == '\\' || c == '/') {
            name[o++] = '/';
        } else if (c == '~' && alias) {
            name[o++] = '_';
        } else if (c >= 0x80U) {
            o += xx_codepage_byte_to_utf8(xx_codepage_by_number(28591), c, (unsigned char *)name + (o), 2);
        } else if (xx_extract_maps_names() && c < 0x20U) {
            name[o++] = '_';
        } else if (c < 0x20U || c == 0x7FU || c == '%') {
            name[o++] = '%';
            name[o++] = hex[c >> 4U];
            name[o++] = hex[c & 0x0FU];
        } else {
            name[o++] = (char)c;
        }
    }
    name[o] = 0;
    return name;
}

/* Names compare without case (output lands on case-insensitive file
 * systems); a small open-addressing set keeps duplicates linear. */
static uint32_t gi_hash(const char *s)
{
    uint32_t h = 2166136261U;
    uint8_t prev = 0U;
    while (*s) {
        uint8_t c = (uint8_t)*s++;
        h ^= gi_fold(prev, c);
        h *= 16777619U;
        prev = c;
    }
    return h;
}

/* Folded bytes match only where the bytes before them matched too, so both
 * sides always fold with the same lead byte. */
static bool gi_same(const char *a, const char *b)
{
    uint8_t prev = 0U;
    while (*a && *b && gi_fold(prev, (uint8_t)*a) == gi_fold(prev, (uint8_t)*b)) {
        prev = (uint8_t)*a;
        ++a, ++b;
    }
    return *a == 0 && *b == 0;
}

/* Each slot also keeps the last suffix handed out for that name, so a run of
 * identical names costs one probe each instead of a quadratic search. */
typedef struct gi_names_s {
    const char **slots;
    uint32_t *hints;
    size_t mask;
} gi_names;

static size_t gi_names_find(const gi_names *set, const char *name)
{
    size_t at = gi_hash(name) & set->mask;
    while (set->slots[at]) {
        if (gi_same(set->slots[at], name)) return at;
        at = (at + 1U) & set->mask;
    }
    return SIZE_MAX;
}

static void gi_names_insert(gi_names *set, const char *name)
{
    size_t at = gi_hash(name) & set->mask;
    while (set->slots[at]) at = (at + 1U) & set->mask;
    set->slots[at] = name;
    set->hints[at] = 0U;
}

/* Gives m a name no earlier safe member uses.  The set holds at most count
 * names, so at most count + 1 suffixes are ever tried. */
static bool gi_unique_name(gi_names *set, gi_member *m, const uint8_t *raw, size_t length, size_t count)
{
    size_t slot = gi_names_find(set, m->name), tries = 0U;
    uint32_t suffix;
    char *candidate = NULL;
    if (slot == SIZE_MAX) {
        gi_names_insert(set, m->name);
        return true;
    }
    suffix = set->hints[slot];
    do {
        if (candidate) xx_mem_free(candidate);
        if (suffix == 0xFFFFFFFFU || ++tries > count + 1U) {
            m->safe = false; /* never reached with count <= GI_MAX_MEMBERS */
            return true;
        }
        candidate = gi_make_name(raw, length, ++suffix);
        if (!candidate) return false;
    } while (gi_names_find(set, candidate) != SIZE_MAX);
    set->hints[slot] = suffix;
    xx_mem_free(m->name);
    m->name = candidate;
    gi_names_insert(set, m->name);
    return true;
}

/* ---------------------------------------------------------------------- */
/* Walk                                                                    */

typedef struct gi_raw_names_s {
    uint8_t *bytes;
    size_t length;
    size_t capacity;
    size_t *offsets; /**< Per member: offset of its raw name in bytes. */
    size_t *lengths;
} gi_raw_names;

static bool gi_walk_layout(Abstractformat *format, gi_list **result, bool names, xx_pd_struct *pd, size_t archive_header_size)
{
    gi_list *list = NULL;
    gi_input *in = NULL;
    gi_codec *cmd = NULL, *data = NULL;
    uint8_t *buffer = NULL;
    gi_raw_names raw;
    int64_t base, last_good, declared_end = 0;
    unsigned long commands = 0UL;
    uint64_t cmd_bytes = 0U, other_cmd_bytes = 0U, member_bytes = 0U;
    size_t name_bytes = 0U;
    uint32_t decoded, declared_bytes = 0U;
    bool ok = false, flagged_header = false;
    xx_mem_zero(&raw, sizeof(raw));
    if (!result) return false;
    *result = NULL;
    list = (gi_list *)xx_mem_calloc(1U, sizeof(*list));
    if (!list) return false;
    if (!gi_locate(format, &list->location)) goto done;
    base = format->base_address;
    in = gi_input_create();
    cmd = (gi_codec *)xx_mem_alloc(sizeof(*cmd));
    data = (gi_codec *)xx_mem_alloc(sizeof(*data));
    buffer = (uint8_t *)xx_mem_alloc(GI_MAX_CMD);
    if (!in || !cmd || !data || !buffer || !gi_codec_reset(cmd) || !gi_codec_reset(data)) goto done;
    in->device = format->device;
    in->end = base + list->location.total;
    gi_in_seek(in, base + list->location.payload);
    last_good = base + list->location.payload;

    /* From here on the payload signature is known.  Wherever the chain stops,
     * the walk still reports the extent it read (see stop below), so a
     * format search moves past every byte this walk decoded instead of
     * decoding them again for the next candidate that points here. */

    /* The runtime image; its state is dropped afterwards. */
    if (!gi_block(cmd, in, GI_MAX_RUNTIME - 1U, &decoded, NULL, pd) || decoded == 0U || !gi_codec_reset(cmd)) goto stop;
    {
        uint8_t header[GI_ARCHIVE_HEADER];
        size_t index;
        for (index = 0U; index < archive_header_size; ++index)
            if (!gi_in_byte(in, &header[index])) goto stop;
        if (archive_header_size == 14U) {
            if (list->location.total > UINT32_MAX || xx_data_get_u32(header, 4, 0, false) != (uint32_t)list->location.total ||
                xx_data_get_u16(header + 12U, 2, 0, false) != 1U)
                goto stop;
        } else {
            uint32_t flag = xx_data_get_u16(header + GI_ARCHIVE_HEADER_FLAG, 2, 0, false);
            if (flag != 0U) {
                /* Do not treat password-protected commands (bit 0) or
                 * unknown flags as this variant. Require the complete
                 * chain to end at its declared extent before publishing. */
                if (flag != 0x0100U) goto stop;
                flagged_header = true;
                declared_end = (int64_t)xx_data_get_u32(header, 4, 0, false);
                declared_bytes = xx_data_get_u32(header + 8U, 4, 0, false);
                if (declared_end <= gi_in_tell(in) - base || declared_end > list->location.total) goto done;
                in->end = base + declared_end;
                /* Discard any bytes buffered beyond the new bound. */
                gi_in_seek(in, gi_in_tell(in));
            }
        }
    }
    {
        uint32_t index;
        for (index = 0U; index < GI_SKIPPED_BLOCKS; ++index)
            if (!gi_block(cmd, in, GI_MAX_SKIPPED_BLOCK, NULL, NULL, pd)) goto stop;
    }
    last_good = gi_in_tell(in);

    for (;;) {
        gi_sink sink;
        uint32_t size, tag;
        int64_t command_offset = gi_in_tell(in);
        const uint8_t *record;
        size_t record_size, name_end, name_length;
        gi_member member;
        if (++commands > GI_MAX_COMMANDS || gi_stopped(pd)) break;
        if (!gi_in_u32(in, &size) || size <= 2U || size > GI_MAX_CMD) break;
        cmd_bytes += size;
        if (cmd_bytes > GI_MAX_ALL_CMD_BYTES) break;
        xx_mem_zero(&sink, sizeof(sink));
        sink.memory = buffer;
        sink.capacity = GI_MAX_CMD;
        if (!gi_unpack(cmd, in, size, &sink, pd) || sink.length != size) break;
        gi_in_align(in);
        tag = xx_data_get_u16(buffer, 2, 0, false);
        if (tag == GI_TAG_END) {
            list->complete = true;
            last_good = gi_in_tell(in);
            break;
        }
        if (tag == GI_TAG_COMPRESSION && size >= GI_CMD_HEADER + 2U) list->per_file = buffer[GI_CMD_HEADER + 1U] == GI_COMPRESSION_PER_FILE;
        if (tag != GI_TAG_FILE) {
            other_cmd_bytes += size;
            if (other_cmd_bytes > GI_MAX_OTHER_CMD_BYTES) break;
            last_good = gi_in_tell(in);
            continue;
        }
        record = buffer + GI_CMD_HEADER;
        record_size = size - GI_CMD_HEADER;
        if (record_size <= GI_RECORD_MIN) break;
        name_end = GI_RECORD_NAME_OFFSET;
        while (name_end < record_size && record[name_end] != 0U) ++name_end;
        if (name_end >= record_size || name_end == GI_RECORD_NAME_OFFSET || name_end - GI_RECORD_NAME_OFFSET > GI_MAX_NAME) break;
        xx_mem_zero(&member, sizeof(member));
        member.attributes = xx_data_get_u32(record, 4, 0, false);
        member.size = xx_data_get_u32(record + GI_RECORD_SIZE_OFFSET, 4, 0, false);
        if (member.size > 0x7FFFFFFFU) break;
        member.filetime = xx_data_get_u64(record + GI_RECORD_TIME_OFFSET, 8, 0, false);
        member.stored = record[GI_RECORD_STORED_OFFSET] == 0U;
        member.command_offset = command_offset;
        member.command_size = gi_in_tell(in) - command_offset;
        member.data_offset = gi_in_tell(in);
        /* A member whose command decoded but whose data is cut off (a
         * truncated carrier) or does not decode is still listed, marked
         * broken: extracting it fails, and it ends the chain. */
        if (member.stored) {
            if ((int64_t)member.size > in->end - member.data_offset) {
                member.broken = true;
                gi_in_seek(in, in->end);
            } else {
                gi_in_seek(in, member.data_offset + (int64_t)member.size);
            }
        } else {
            uint32_t block_size;
            int64_t probe = member.data_offset;
            uint8_t word[4];
            if (probe + 4 > in->end || !gi_read_at(in->device, probe, word, sizeof(word))) {
                member.broken = true;
                gi_in_seek(in, in->end);
            } else {
                block_size = xx_data_get_u32(word, 4, 0, false);
                if (block_size != member.size) {
                    member.broken = true;
                } else if ((list->per_file && !gi_codec_reset(data)) || !gi_block(data, in, 0U, NULL, NULL, pd)) {
                    if (gi_stopped(pd)) break;
                    member.broken = true;
                }
            }
        }
        member.data_size = gi_in_tell(in) - member.data_offset;
        member_bytes += member.size;
        /* The same caps with and without names, so counting and listing
         * always agree on where the chain stops. */
        name_length = name_end - GI_RECORD_NAME_OFFSET;
        if (list->count >= GI_MAX_MEMBERS || name_bytes + name_length > GI_MAX_NAME_BYTES) break;
        name_bytes += name_length;
        if (names) {
            if (raw.length + name_length > raw.capacity) {
                size_t grown = raw.capacity ? raw.capacity * 2U : 4096U;
                uint8_t *bytes;
                while (grown < raw.length + name_length) grown *= 2U;
                bytes = (uint8_t *)xx_mem_realloc(raw.bytes, grown);
                if (!bytes) goto done;
                raw.bytes = bytes;
                raw.capacity = grown;
            }
            xx_rt_memcpy(raw.bytes + raw.length, record + GI_RECORD_NAME_OFFSET, name_length);
            if (list->count == list->capacity) {
                size_t grown = list->capacity ? list->capacity * 2U : 16U;
                size_t *offsets, *lengths;
                if (grown > GI_MAX_MEMBERS) grown = GI_MAX_MEMBERS;
                offsets = (size_t *)xx_mem_realloc(raw.offsets, grown * sizeof(size_t));
                if (!offsets) goto done;
                raw.offsets = offsets;
                lengths = (size_t *)xx_mem_realloc(raw.lengths, grown * sizeof(size_t));
                if (!lengths) goto done;
                raw.lengths = lengths;
            }
            raw.offsets[list->count] = raw.length;
            raw.lengths[list->count] = name_length;
            raw.length += name_length;
            if (!gi_list_add(list, &member)) goto done;
        } else {
            ++list->count;
        }
        if (member.broken) break;
        last_good = gi_in_tell(in);
    }

stop:
    if (gi_stopped(pd)) goto done;
    if (flagged_header && (!list->complete || last_good - base != declared_end || member_bytes != declared_bytes)) goto done;
    /* A chain that stops early (a truncated or damaged carrier) keeps the
     * members that were listed, and its extent is everything the walk read,
     * so that no later search candidate decodes these bytes again.  Even a
     * chain that yields nothing still reports that extent; the detector
     * names such a file from the payload signature alone anyway. */
    if (list->complete) {
        list->end = last_good - base;
    } else {
        int64_t reach = gi_in_tell(in);
        if (reach < last_good) reach = last_good;
        list->end = reach - base;
    }

    if (names && list->count) {
        gi_names set;
        size_t slots = 16U, index;
        while (slots < list->count * 2U) slots *= 2U;
        set.slots = (const char **)xx_mem_calloc(slots, sizeof(char *));
        set.hints = (uint32_t *)xx_mem_calloc(slots, sizeof(uint32_t));
        set.mask = slots - 1U;
        if (!set.slots || !set.hints) {
            if (set.slots) xx_mem_free((void *)set.slots);
            if (set.hints) xx_mem_free(set.hints);
            goto done;
        }
        for (index = 0U; index < list->count; ++index) {
            gi_member *m = &list->items[index];
            const uint8_t *r = raw.bytes + raw.offsets[index];
            size_t n = raw.lengths[index];
            m->safe = gi_name_safe(r, n);
            m->name = gi_make_name(r, n, 0U);
            if (!m->name) break;
            if (m->safe && !gi_unique_name(&set, m, r, n, list->count)) break;
        }
        xx_mem_free((void *)set.slots);
        xx_mem_free(set.hints);
        if (index != list->count) goto done;
    }
    ok = true;
done:
    if (raw.bytes) xx_mem_free(raw.bytes);
    if (raw.offsets) xx_mem_free(raw.offsets);
    if (raw.lengths) xx_mem_free(raw.lengths);
    if (in) xx_mem_free(in);
    if (cmd) xx_mem_free(cmd);
    if (data) xx_mem_free(data);
    if (buffer) xx_mem_free(buffer);
    if (!ok) {
        gi_list_free(list);
        return false;
    }
    *result = list;
    return true;
}

/* Old builders put the two shared-state table blocks after a 14-byte
 * prelude. Retry that layout only when the ordinary walk found no records,
 * and publish it only after every data block and END reach exact EOF. */
/* Cheap gate before the early-GEA reader loads the whole input: a PE whose
 * overlay (the end of the last section's raw data) starts 02 06 0a 04 05,
 * as every early GEA1 sample does. */
static bool gi_gea_probe(xx_io_device *device, int64_t base, int64_t total)
{
    uint8_t head[4096];
    uint8_t mark[5];
    uint32_t pe, i, count, optional, table;
    uint64_t overlay = 0U;
    size_t avail = total < (int64_t)sizeof(head) ? (size_t)total : sizeof(head);
    if (avail < 64U || !gi_read_at(device, base, head, avail)) return false;
    if (head[0] != 'M' || head[1] != 'Z') return false;
    pe = (uint32_t)head[60] | ((uint32_t)head[61] << 8) | ((uint32_t)head[62] << 16) | ((uint32_t)head[63] << 24);
    if (pe < 64U || (size_t)pe + 24U > avail || xx_rt_memcmp(head + pe, "PE\0\0", 4) != 0) return false;
    count = (uint32_t)head[pe + 6U] | ((uint32_t)head[pe + 7U] << 8);
    optional = (uint32_t)head[pe + 20U] | ((uint32_t)head[pe + 21U] << 8);
    table = pe + 24U + optional;
    if (count == 0U || count > 96U || (size_t)table + (size_t)count * 40U > avail) return false;
    for (i = 0U; i < count; ++i) {
        const uint8_t *s = head + table + i * 40U;
        uint64_t size = (uint32_t)s[16] | ((uint32_t)s[17] << 8) | ((uint32_t)s[18] << 16) | ((uint32_t)s[19] << 24);
        uint64_t offset = (uint32_t)s[20] | ((uint32_t)s[21] << 8) | ((uint32_t)s[22] << 16) | ((uint32_t)s[23] << 24);
        if (size && offset + size > overlay) overlay = offset + size;
    }
    if (overlay == 0U || overlay + 5U > (uint64_t)total) return false;
    if (!gi_read_at(device, base + (int64_t)overlay, mark, sizeof(mark))) return false;
    return mark[0] == 0x02U && mark[1] == 0x06U && mark[2] == 0x0aU && mark[3] == 0x04U && mark[4] == 0x05U;
}

/* ---------------------------------------------------------------------- */
/* Companion volumes of the later GEA                                      */
/*
 * A later GEA names its continuation volumes by the pattern stored after its
 * 73-byte header ("disk%i.pak": volume index k is the file for k + 1).  A
 * CreateInstall "volume" build goes one step further: the setup exe carries
 * no GEA at all, and volume 1 (disk1.pak) is a complete GEA of its own whose
 * self-size field equals its file size.  Ported from XArchive
 * installers/xcreateinstall.cpp (ciFindExternalGeaFile, ciIsMainGeaFile,
 * ciFormatVolumeName).
 *
 * Every companion is opened read-only, only from the directory of the input
 * file itself (a plain file, base address 0), and only by a name that passes
 * the same base-name check as the Qt reader: no separator, drive colon,
 * wildcard, control byte, trailing dot or space, or device name.  Links and
 * reparse points are not followed.  The volume-1 file of a detached setup is
 * the one regular file in that directory that is a GEA whose own pattern,
 * formatted for volume 1, gives its own name; none or more than one fails.
 */

#define GI_VOLUME_NAME_MAX 255U
#define GI_VOLUME_SCAN_LIMIT 100000U
#define GI_VOLUME_FILE_MAX (INT64_C(256) * 1024 * 1024)
#define GI_GEA_HEADER 73U
/* Largest header or table xx_later_open() takes (its LT_TABLE). */
#define GI_GEA_TABLE_MAX 0x1000000U

typedef struct gi_volumes_s {
    Abstractformat *format;
    char *directory;      /**< Directory of the input, ending in a separator. */
    const char *self;     /**< Borrowed file name of the input. */
    xx_io_device *primary; /**< Owned detached volume-1 file, or NULL. */
    char primary_name[GI_VOLUME_NAME_MAX + 1U];
    xx_io_device *cached; /**< Last continuation volume opened. */
    char cached_name[GI_VOLUME_NAME_MAX + 1U];
} gi_volumes;

static void gi_volumes_free(gi_volumes *volumes)
{
    if (!volumes) return;
    if (volumes->primary) xx_io_close(volumes->primary);
    if (volumes->cached) xx_io_close(volumes->cached);
    if (volumes->directory) xx_str_free(volumes->directory);
    xx_mem_free(volumes);
}

/* ASCII case fold: the companions sit on case-insensitive file systems. */
static bool gi_same_name(const char *a, const char *b)
{
    while (*a && *b && gi_upper(*a) == gi_upper(*b)) ++a, ++b;
    return *a == 0 && *b == 0;
}

static bool gi_volume_name_safe(const char *name)
{
    size_t length = xx_str_len(name), index;
    bool meaningful = false;
    if (length == 0U || length > GI_VOLUME_NAME_MAX || name[length - 1U] == '.' || name[length - 1U] == ' ') return false;
    for (index = 0U; index < length; ++index) {
        uint8_t c = (uint8_t)name[index];
        if (c < 0x20U || c == 0x7FU || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return false;
        if (c != '.' && c != ' ') meaningful = true;
    }
    return meaningful && !gi_is_device((const uint8_t *)name, length);
}

/* The volume name for a 1-based volume number: one '%', an optional '0'
 * fill flag, at most two width digits (<= 10), then 'i' or 'd'. */
static bool gi_format_volume(const char *pattern, unsigned volume, char *out, size_t capacity)
{
    const char *percent = NULL, *p;
    char number[16];
    size_t digits = 0U, width = 0U, width_digits = 0U, prefix, o = 0U, k;
    bool zero = false;
    unsigned v = volume;
    if (!pattern || !out || capacity == 0U || volume == 0U || !gi_volume_name_safe(pattern)) return false;
    for (p = pattern; *p; ++p)
        if (*p == '%') {
            if (percent) return false;
            percent = p;
        }
    if (!percent) return false;
    p = percent + 1;
    if (*p == '0') {
        zero = true;
        ++p;
    }
    while (*p >= '0' && *p <= '9') {
        if (++width_digits > 2U) return false;
        width = width * 10U + (size_t)(*p - '0');
        if (width > 10U) return false;
        ++p;
    }
    if (*p != 'i' && *p != 'd') return false;
    do {
        number[digits++] = (char)('0' + v % 10U);
        v /= 10U;
    } while (v && digits < sizeof(number));
    prefix = (size_t)(percent - pattern);
    if (prefix + (width > digits ? width : digits) + xx_str_len(p + 1) + 1U > capacity) return false;
    for (k = 0U; k < prefix; ++k) out[o++] = pattern[k];
    for (k = digits; k < width; ++k) out[o++] = zero ? '0' : ' ';
    for (k = digits; k > 0U; --k) out[o++] = number[k - 1U];
    for (p = p + 1; *p; ++p) out[o++] = *p;
    out[o] = 0;
    return gi_volume_name_safe(out);
}

/* Opens <directory><name> read-only when it is a regular file there. */
static xx_io_device *gi_volume_open(const gi_volumes *volumes, const char *name)
{
    xx_io_device *device;
    char *path;
    if (!volumes || !volumes->directory || !gi_volume_name_safe(name) || (volumes->self && gi_same_name(name, volumes->self))) return NULL;
    path = xx_str_concat(volumes->directory, name);
    if (!path) return NULL;
    /* One no-follow, non-blocking open that verifies the handle is a regular
     * non-reparse file: no FIFO, device or link, and no check/open race. */
    device = xx_io_file_open_regular_ro(path);
    xx_str_free(path);
    return device;
}

static xx_io_device *gi_volume_device(gi_volumes *volumes, const char *name)
{
    if (volumes->cached && !xx_rt_strcmp(volumes->cached_name, name)) return volumes->cached;
    if (volumes->cached) xx_io_close(volumes->cached);
    volumes->cached = NULL;
    volumes->cached_name[0] = 0;
    if (xx_str_len(name) > GI_VOLUME_NAME_MAX || !(volumes->cached = gi_volume_open(volumes, name))) return NULL;
    xx_rt_memcpy(volumes->cached_name, name, xx_str_len(name) + 1U);
    return volumes->cached;
}

static int gi_later_read(void *context, const char *volume, uint64_t offset, void *buffer, size_t size)
{
    gi_volumes *volumes = (gi_volumes *)context;
    Abstractformat *format = volumes ? volumes->format : NULL;
    xx_io_device *device;
    if (!format || format->base_address < 0 || offset > (uint64_t)INT64_MAX - (uint64_t)format->base_address) return 0;
    if (!volume) {
        if (volumes->primary) return gi_read_at(volumes->primary, (int64_t)offset, buffer, size);
        return gi_read_at(format->device, format->base_address + (int64_t)offset, buffer, size);
    }
    /* Continuation volumes exist only beside a plain input file. Without
     * one the container lists their spans as missing and refuses them. */
    device = gi_volume_device(volumes, volume);
    return device && gi_read_at(device, (int64_t)offset, buffer, size);
}

static uint64_t gi_later_size(void *context, const char *volume)
{
    gi_volumes *volumes = (gi_volumes *)context;
    Abstractformat *format = volumes ? volumes->format : NULL;
    xx_io_device *device;
    int64_t size;
    if (!format || format->base_address < 0) return 0;
    if (!volume) {
        if (volumes->primary) {
            size = xx_io_total_size(volumes->primary);
            return size < 0 ? 0 : (uint64_t)size;
        }
        size = xx_io_total_size(format->device);
        return size < format->base_address ? 0 : (uint64_t)(size - format->base_address);
    }
    device = gi_volume_device(volumes, volume);
    size = device ? xx_io_total_size(device) : 0;
    return size < 0 || size > GI_VOLUME_FILE_MAX ? 0 : (uint64_t)size;
}

/* Companions are looked for only next to a plain file read from offset 0. */
static gi_volumes *gi_volumes_create(Abstractformat *format)
{
    gi_volumes *volumes = (gi_volumes *)xx_mem_calloc(1U, sizeof(*volumes));
    const char *source, *cursor;
    size_t prefix = 0U;
    if (!volumes) return NULL;
    volumes->format = format;
    source = format->base_address == 0 ? xx_io_source_path(format->device) : NULL;
    if (!source || xx_str_len(source) > 4094U) return volumes;
    for (cursor = source; *cursor; ++cursor)
        if (*cursor == '/' || *cursor == '\\') prefix = (size_t)(cursor - source) + 1U;
    volumes->directory = prefix ? xx_str_create_len(prefix) : xx_str_dup("./");
    if (!volumes->directory) {
        xx_mem_free(volumes);
        return NULL;
    }
    if (prefix) {
        xx_rt_memcpy(volumes->directory, source, prefix);
        volumes->directory[prefix] = 0;
    }
    volumes->self = source + prefix;
    return volumes;
}

/* A setup built for "volume" output: the Gentee launcher PE with its one
 * .gentee section, but no GEA signature in the overlay window the later
 * reader searches.  A damaged embedded GEA is therefore never taken for a
 * detached setup. */
static bool gi_later_detached(Abstractformat *format)
{
    uint8_t mz[0x40], nt[24], sections[GI_MAX_SECTIONS * 40U];
    uint8_t *window;
    int64_t base, total, table, overlay = 0, length, index;
    uint32_t lfanew, nsec, optsz, s, gentee = 0U;
    bool found = false;
    if (!format || !format->device || format->base_address < 0) return false;
    base = format->base_address;
    total = xx_io_total_size(format->device) - base;
    if (total < (int64_t)sizeof(mz) || !gi_read_at(format->device, base, mz, sizeof(mz)) || mz[0] != 'M' || mz[1] != 'Z') return false;
    lfanew = xx_data_get_u32(mz + 0x3C, 4, 0, false);
    if (lfanew < 0x40U || lfanew > GI_MAX_LFANEW || (int64_t)lfanew + (int64_t)sizeof(nt) > total || !gi_read_at(format->device, base + lfanew, nt, sizeof(nt)) ||
        xx_rt_memcmp(nt, "PE\0\0", 4) != 0)
        return false;
    nsec = xx_data_get_u16(nt + 6, 2, 0, false);
    optsz = xx_data_get_u16(nt + 20, 2, 0, false);
    table = (int64_t)lfanew + 24 + (int64_t)optsz;
    if (nsec == 0U || nsec > GI_MAX_SECTIONS || table + (int64_t)nsec * 40 > total || !gi_read_at(format->device, base + table, sections, nsec * 40U)) return false;
    for (s = 0U; s < nsec; ++s) {
        const uint8_t *h = sections + s * 40U;
        int64_t raw_size = (int64_t)xx_data_get_u32(h + 16, 4, 0, false), raw_ptr = (int64_t)xx_data_get_u32(h + 20, 4, 0, false);
        if (!xx_rt_memcmp(h, ".gentee\0", 8)) ++gentee;
        if (raw_size != 0 && raw_ptr + raw_size > overlay) overlay = raw_ptr + raw_size;
    }
    if (gentee != 1U || overlay <= 0 || overlay > total) return false;
    length = total - overlay < 65536 ? total - overlay : 65536;
    if (length < 6) return true;
    window = (uint8_t *)xx_mem_alloc((size_t)length);
    if (!window) return false;
    if (!gi_read_at(format->device, base + overlay, window, (size_t)length)) {
        xx_mem_free(window);
        return false;
    }
    /* The same test as the search of xx_later_open(): magic, version 1 or
     * 2, a header longer than its fixed part and an end inside the file. */
    for (index = 0; index + (int64_t)GI_GEA_HEADER <= length && !found; ++index) {
        const uint8_t *b = window + index;
        uint32_t version, header_size;
        if (b[0] != 'G' || xx_rt_memcmp(b, "GEA\0\0\0", 6) != 0) continue;
        version = xx_data_get_u16(b + 10, 2, 0, false);
        header_size = xx_data_get_u32(b + 26, 4, 0, false);
        if ((version == 1U || version == 2U) && header_size > GI_GEA_HEADER && header_size <= GI_GEA_TABLE_MAX &&
            xx_data_get_u64(b + 42, 8, 0, false) <= (uint64_t)total)
            found = true;
    }
    xx_mem_free(window);
    return !found;
}

typedef struct gi_scan_s {
    gi_volumes *volumes;
    xx_pd_struct *pd;
    uint32_t seen;
    uint32_t matches;
    char name[GI_VOLUME_NAME_MAX + 1U];
} gi_scan;

/* A volume-1 GEA: magic, version 1 or 2, 1..1024 volumes, a header longer
 * than its 73 fixed bytes and inside the file, a self-size equal to the file
 * size, the fixed fields xx_later_open() also insists on (flags, table size,
 * memory, block and solid sizes, moved bytes), and a pattern that formats to
 * the file's own name.  The pattern grammar (%[0][w]i|d) is the one
 * xx_later_open accepts too. */
static bool gi_volume_candidate(void *opaque, const char *name, bool directory)
{
    gi_scan *scan = (gi_scan *)opaque;
    uint8_t head[GI_GEA_HEADER + GI_VOLUME_NAME_MAX + 1U];
    char expected[GI_VOLUME_NAME_MAX + 1U];
    xx_io_device *device;
    int64_t size;
    size_t take, end;
    uint32_t header_size, count, version;
    if (++scan->seen > GI_VOLUME_SCAN_LIMIT || gi_stopped(scan->pd)) return false;
    if (directory || !gi_volume_name_safe(name) || (scan->volumes->self && gi_same_name(name, scan->volumes->self))) return true;
    device = gi_volume_open(scan->volumes, name);
    if (!device) return true;
    size = xx_io_total_size(device);
    take = size > (int64_t)sizeof(head) ? sizeof(head) : (size_t)(size < 0 ? 0 : size);
    if (size < (int64_t)GI_GEA_HEADER || size > GI_VOLUME_FILE_MAX || !gi_read_at(device, 0, head, take) || xx_rt_memcmp(head, "GEA\0\0\0", 6) != 0) {
        xx_io_close(device);
        return true;
    }
    xx_io_close(device);
    header_size = xx_data_get_u32(head + 26, 4, 0, false);
    count = xx_data_get_u16(head + 24, 2, 0, false);
    /* Versions 1 and 2 only: the ones xx_later_open decodes (Qt takes any
     * nonzero version byte, but nothing else could be read afterwards). */
    version = xx_data_get_u16(head + 10, 2, 0, false);
    if ((version != 1U && version != 2U) || count == 0U || count > 1024U || header_size <= GI_GEA_HEADER || header_size > GI_GEA_TABLE_MAX ||
        (int64_t)header_size > size || xx_data_get_u64(head + 42, 8, 0, false) != (uint64_t)size)
        return true;
    {
        uint32_t flags = xx_data_get_u32(head + 20, 4, 0, false), table = xx_data_get_u32(head + 38, 4, 0, false);
        uint32_t moved = xx_data_get_u32(head + 66, 4, 0, false);
        if ((flags & ~6U) != 0U || (version == 2U) != ((flags & 4U) != 0U) || table == 0U || table > GI_GEA_TABLE_MAX || head[70] == 0U || head[70] > 64U ||
            head[71] == 0U || head[71] > 32U || head[72] > 32U || (uint64_t)moved > (uint64_t)size - header_size)
            return true;
    }
    if (take > header_size) take = header_size;
    for (end = GI_GEA_HEADER; end < take && head[end] != 0U; ++end) {
    }
    if (end >= take || end == GI_GEA_HEADER || end - GI_GEA_HEADER > GI_VOLUME_NAME_MAX) return true;
    head[end] = 0;
    if (!gi_format_volume((const char *)head + GI_GEA_HEADER, 1U, expected, sizeof(expected)) || !gi_same_name(expected, name)) return true;
    if (++scan->matches == 1U) xx_rt_memcpy(scan->name, name, xx_str_len(name) + 1U);
    return true;
}

/* Finds and opens the volume-1 file of a detached setup; sets the reason on
 * failure. */
static bool gi_open_detached(gi_volumes *volumes, xx_pd_struct *pd)
{
    gi_scan scan;
    if (!volumes->directory) {
        xx_pd_set_error(pd, XXFC_ERR_IO, "detached Gentee/CreateInstall setup: its GEA volume (disk1.pak) is only read beside a plain file");
        return false;
    }
    xx_mem_zero(&scan, sizeof(scan));
    scan.volumes = volumes;
    scan.pd = pd;
    if (!xx_fs_platform_enumerate(volumes->directory, gi_volume_candidate, &scan) || gi_stopped(pd)) {
        if (!gi_stopped(pd)) xx_pd_set_error(pd, XXFC_ERR_IO, "detached Gentee/CreateInstall setup: its directory could not be searched for disk1.pak");
        return false;
    }
    if (scan.matches != 1U) {
        xx_pd_set_error(pd, XXFC_ERR_IO,
                        scan.matches ? "detached Gentee/CreateInstall setup: more than one GEA volume-1 file (disk1.pak) beside it"
                                     : "detached Gentee/CreateInstall setup: its data volume disk1.pak (GEA volume 1) is missing");
        return false;
    }
    volumes->primary = gi_volume_open(volumes, scan.name);
    if (!volumes->primary) {
        xx_pd_set_error(pd, XXFC_ERR_IO, "detached Gentee/CreateInstall setup: its data volume could not be opened");
        return false;
    }
    xx_rt_memcpy(volumes->primary_name, scan.name, xx_str_len(scan.name) + 1U);
    return true;
}

static bool gi_later_walk(Abstractformat *format, gi_list **result, xx_pd_struct *pd)
{
    gi_list *list = NULL;
    gi_names set;
    size_t i, slots = 16U;
    bool ok = false;
    gi_volumes *volumes;
    uint64_t total;
    xx_mem_zero(&set, sizeof(set));
    if (!format || !result || gi_stopped(pd) || !(volumes = gi_volumes_create(format))) return false;
    total = gi_later_size(volumes, NULL);
    if (!total || !xx_later_probe(gi_later_read, volumes, total)) {
        gi_volumes_free(volumes);
        return false;
    }
    list = (gi_list *)xx_mem_calloc(1U, sizeof(*list));
    if (!list) {
        gi_volumes_free(volumes);
        return false;
    }
    list->volumes = volumes;
    list->later = xx_later_open(gi_later_read, gi_later_size, volumes);
    if (!list->later && !gi_stopped(pd) && gi_later_detached(format)) {
        /* The setup itself holds no GEA: read the volume-1 file instead and
         * keep this file's own extent as the format size. */
        if (!gi_open_detached(volumes, pd)) goto done;
        list->later = xx_later_open(gi_later_read, gi_later_size, volumes);
        if (!list->later) {
            xx_pd_set_error(pd, XXFC_ERR_GENERIC, "detached Gentee/CreateInstall setup: its GEA volume does not hold up");
            goto done;
        }
        list->detached = true;
    }
    if (!list->later) goto done;
    list->location.total = (int64_t)total;
    list->location.payload = (int64_t)list->later->gea;
    list->end = (int64_t)list->later->end;
    if (list->detached) {
        int64_t own = xx_io_total_size(format->device) - format->base_address;
        list->location.total = own;
        list->location.payload = -1;
        list->end = own;
    }
    list->complete = true;
    while (slots < list->later->count * 2U) slots *= 2U;
    set.slots = (const char **)xx_mem_calloc(slots, sizeof(char *));
    set.hints = (uint32_t *)xx_mem_calloc(slots, sizeof(uint32_t));
    set.mask = slots - 1U;
    if (!set.slots || !set.hints) goto done;
    for (i = 0; i < list->later->count; ++i) {
        const xx_later_member *lm = &list->later->members[i];
        const uint8_t *raw = (const uint8_t *)lm->name;
        size_t length = xx_str_len(lm->name);
        gi_member m;
        if (gi_stopped(pd)) goto done;
        xx_mem_zero(&m, sizeof(m));
        m.size = (uint32_t)lm->size;
        m.attributes = lm->attributes;
        m.filetime = lm->filetime;
        m.encrypted = lm->password != 0;
        m.broken = m.encrypted || lm->missing;
        m.safe = gi_name_safe(raw, length);
        m.name = gi_make_name(raw, length, 0U);
        /* A detached setup's table lies in its volume-1 file, not here. */
        m.command_offset = list->detached ? -1 : format->base_address + (int64_t)list->later->gea;
        m.command_size = list->detached ? 0 : (int64_t)(list->later->data_start - list->later->gea);
        /* Logical offsets may rotate or cross volumes. Do not claim one
         * contiguous physical source span in the public record. */
        m.data_offset = -1;
        m.data_size = (int64_t)lm->packed;
        if (!m.name) goto done;
        if (m.safe && !gi_unique_name(&set, &m, raw, length, list->later->count)) { xx_mem_free(m.name); goto done; }
        if (!gi_list_add(list, &m)) { xx_mem_free(m.name); goto done; }
    }
    *result = list;
    ok = true;
done:
    if (set.slots) xx_mem_free((void *)set.slots);
    if (set.hints) xx_mem_free(set.hints);
    if (!ok) gi_list_free(list);
    return ok;
}

static bool gi_gea_walk(Abstractformat *format, gi_list **result, bool names, xx_pd_struct *pd)
{
    gi_list *list = NULL;
    int64_t total;
    size_t i, slots = 16U;
    gi_names set;
    bool ok = false;
    (void)names;
    xx_mem_zero(&set, sizeof(set));
    if (!result) return false;
    *result = NULL;
    if (!format || !format->device || format->base_address < 0 || gi_stopped(pd)) return false;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    total -= format->base_address;
    if (total < 64 || total > 0x20000000) return false;
    if (!gi_gea_probe(format->device, format->base_address, total)) return gi_later_walk(format, result, pd);
    list = (gi_list *)xx_mem_calloc(1U, sizeof(*list));
    if (!list) return false;
    list->gea_input = (uint8_t *)xx_mem_alloc((size_t)total);
    if (!list->gea_input || !gi_read_at(format->device, format->base_address, list->gea_input, (size_t)total)) goto done;
    list->gea = xx_gea_open(list->gea_input, (size_t)total);
    if (!list->gea) goto done;
    list->location.total = total;
    list->location.payload = (int64_t)list->gea->payload;
    list->end = (int64_t)list->gea->end;
    list->complete = true;
    while (slots < list->gea->count * 2U) slots *= 2U;
    set.slots = (const char **)xx_mem_calloc(slots, sizeof(char *));
    set.hints = (uint32_t *)xx_mem_calloc(slots, sizeof(uint32_t));
    set.mask = slots - 1U;
    if (!set.slots || !set.hints) goto done;
    for (i = 0U; i < list->gea->count; ++i) {
        const xx_gea_member *gm = &list->gea->members[i];
        const xx_gea_group *gg = &list->gea->groups[gm->group];
        const uint8_t *raw = (const uint8_t *)gm->name;
        size_t length = xx_str_len(gm->name);
        gi_member m;
        if (gi_stopped(pd)) goto done;
        xx_mem_zero(&m, sizeof(m));
        m.size = gm->size;
        m.attributes = gm->attributes;
        m.filetime = gm->filetime;
        m.encrypted = gg->protected_group != 0;
        m.broken = m.encrypted || gg->packed == 0U;
        if (gg->packed != 0U) {
            size_t physical = (size_t)gg->offset + list->gea->moved;
            if (physical >= list->gea->data_size) physical -= list->gea->data_size;
            m.stored = list->gea_input[list->gea->data_start + physical] == 0U;
        }
        m.safe = gi_name_safe(raw, length);
        m.name = gi_make_name(raw, length, 0U);
        m.command_offset = format->base_address + (int64_t)list->gea->gea;
        m.command_size = (int64_t)(list->gea->data_start - list->gea->gea);
        m.data_offset = format->base_address + (int64_t)list->gea->data_start;
        m.data_size = gg->packed;
        if (!m.name) goto done;
        if (m.safe && !gi_unique_name(&set, &m, raw, length, list->gea->count)) {
            xx_mem_free(m.name);
            goto done;
        }
        if (!gi_list_add(list, &m)) {
            xx_mem_free(m.name);
            goto done;
        }
    }
    *result = list;
    ok = true;
done:
    if (set.slots) xx_mem_free((void *)set.slots);
    if (set.hints) xx_mem_free(set.hints);
    if (!ok) gi_list_free(list);
    return ok;
}

static bool gi_walk(Abstractformat *format, gi_list **result, bool names, xx_pd_struct *pd)
{
    gi_list *legacy = NULL;
    gi_location probe;
    if (!gi_locate(format, &probe)) return gi_gea_walk(format, result, names, pd);
    if (!gi_walk_layout(format, result, names, pd, GI_ARCHIVE_HEADER)) return false;
    if ((*result)->count == 0U && !(*result)->complete && !gi_stopped(pd)) {
        bool decoded = gi_walk_layout(format, &legacy, names, pd, 14U);
        if (decoded && legacy->complete && legacy->end == legacy->location.total && !gi_stopped(pd)) {
            gi_list_free(*result);
            *result = legacy;
        } else if (legacy) gi_list_free(legacy);
    }
    if (gi_stopped(pd)) {
        gi_list_free(*result);
        *result = NULL;
        return false;
    }
    return true;
}

/* ---------------------------------------------------------------------- */
/* Extraction                                                              */

static bool gi_replay_member(Abstractformat *format, gi_list *list, size_t target, xx_io_device *destination, xx_pd_struct *pd)
{
    gi_replay *r = &list->replay;
    gi_sink sink;
    const gi_member *m;
    size_t k;
    if (target >= list->count || list->items[target].broken) return false;
    if (list->gea || list->later) {
        uint8_t *bytes = NULL;
        size_t size = 0U, done = 0U;
        bool ok = false;
        /* Validate in private memory before the first output byte. */
        if (gi_stopped(pd)) return false;
        if (list->later) {
            if (!xx_later_extract(list->later, target, &bytes, &size)) return false;
        } else if (!xx_gea_extract(list->gea, target, &bytes, &size)) return false;
        while (destination && done < size) {
            size_t request = size - done;
            ssize_t written;
            if (gi_stopped(pd)) goto gea_done;
            if (request > xx_get_file_buffer_size()) request = xx_get_file_buffer_size();
            written = xx_io_write(destination, bytes + done, request);
            if (written <= 0 || (size_t)written > request) goto gea_done;
            done += (size_t)written;
        }
        ok = true;
gea_done:
        xx_mem_free(bytes);
        return ok;
    }
    if (!r->input) {
        r->input = gi_input_create();
        if (!r->input) return false;
        r->io_capacity = r->input->io_capacity;
        r->codec = (gi_codec *)xx_mem_alloc(sizeof(*r->codec));
        r->out_buffer = (uint8_t *)xx_mem_alloc(r->io_capacity);
        if (!r->codec || !r->out_buffer) {
            xx_mem_free(r->input);
            if (r->codec) xx_mem_free(r->codec);
            if (r->out_buffer) xx_mem_free(r->out_buffer);
            r->input = NULL;
            r->codec = NULL;
            r->out_buffer = NULL;
            return false;
        }
        r->next = SIZE_MAX;
    }
    r->input->device = format->device;
    r->input->end = format->base_address + list->location.total;
    if (list->per_file) {
        /* No state carries over from one member to the next. */
        if (!gi_codec_reset(r->codec)) return false;
        r->next = target;
    } else if (r->next > target) {
        if (!gi_codec_reset(r->codec)) return false;
        r->next = 0U;
    }
    /* Everything compressed ahead of the target feeds the shared state. */
    for (k = r->next; k < target; ++k) {
        m = &list->items[k];
        r->next = SIZE_MAX;
        if (!m->stored) {
            gi_in_seek(r->input, m->data_offset);
            if (!gi_block(r->codec, r->input, 0U, NULL, NULL, pd)) return false;
        }
        r->next = k + 1U;
    }
    m = &list->items[target];
    xx_mem_zero(&sink, sizeof(sink));
    sink.device = destination;
    sink.buffer = r->out_buffer;
    sink.io_capacity = r->io_capacity;
    r->next = SIZE_MAX;
    if (m->stored) {
        int64_t done = 0;
        gi_in_seek(r->input, m->data_offset);
        while (done < (int64_t)m->size) {
            uint8_t value;
            if ((done & (int64_t)GI_PD_MASK) == 0 && gi_stopped(pd)) return false;
            if (!gi_in_byte(r->input, &value)) return false;
            if (destination) gi_sink_put(&sink, value);
            ++done;
        }
    } else {
        uint32_t decoded = 0U;
        gi_in_seek(r->input, m->data_offset);
        if (!gi_block(r->codec, r->input, 0U, &decoded, destination ? &sink : NULL, pd) || decoded != m->size) return false;
    }
    r->next = target + 1U;
    return gi_sink_flush(&sink);
}

/* ---------------------------------------------------------------------- */
/* Records                                                                 */

static bool gi_set_record(xx_archive_record *record, const gi_member *m)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = m->command_offset;
    record->header_size = m->command_size;
    record->data_offset = m->data_offset;
    record->compressed_size = m->data_size;
    return xx_archive_record_set_original_name(record, m->name) && xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, m->size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)m->data_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, m->stored ? 0U : 1U) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_ATTRIBUTES, m->attributes) && xx_archive_record_set_meta_u64(record, XX_META_ID_TIMESTAMP, m->filetime) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, m->encrypted) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, false);
}

/* ---------------------------------------------------------------------- */
/* Public API                                                              */

void xx_gentee_installer_init(xx_gentee_installer *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_GENTEE_INSTALLER_FILE_TYPE,
    "application/x-gentee-installer", "exe", xx_gentee_installer, archive->payload_offset = -1;)

xx_gentee_installer *xx_gentee_installer_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_gentee_installer, archive, xx_gentee_installer_init, device, base_address)

void xx_gentee_installer_destroy(xx_gentee_installer *archive)
{
    if (archive) xx_format_cleanup_extra_parameters(&archive->format);
}

void xx_gentee_installer_free(xx_gentee_installer *archive)
{
    if (!archive) return;
    xx_gentee_installer_destroy(archive);
    xx_mem_free(archive);
}

/* Cheap: the PE headers, the locator and one 12-byte payload header. */
bool xx_gentee_installer_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    gi_location location;
    gi_list *list = NULL;
    if (gi_locate(format, &location)) return true;
    if (!gi_gea_walk(format, &list, false, pd)) {
        /* A detached setup stays this format without its volume-1 file, so
         * that opening it reports the missing volume by name. */
        gi_volumes probe;
        xx_mem_zero(&probe, sizeof(probe));
        probe.format = format;
        return !gi_stopped(pd) && format && format->device && xx_later_probe(gi_later_read, &probe, gi_later_size(&probe, NULL)) && gi_later_detached(format);
    }
    gi_list_free(list);
    return true;
}

bool xx_gentee_installer_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    gi_list *list;
    xx_gentee_installer *archive;
    if (!format) return false;
    if (!gi_walk(format, &list, false, pd)) {
        format->is_valid = false;
        format->base_info_handled = false;
        format->format_size = -1;
        format->number_of_archive_records = 0U;
        return false;
    }
    archive = (xx_gentee_installer *)format;
    archive->number_of_records = list->count;
    archive->payload_offset = list->location.payload < 0 ? -1 : format->base_address + list->location.payload;
    archive->runtime_size = list->location.runtime_size;
    archive->complete = list->complete;
    format->number_of_archive_records = list->count;
    format->format_size = list->end;
    format->overlay_offset = -1;
    format->overlay_size = 0;
    format->file_type = XX_GENTEE_INSTALLER_FILE_TYPE;
    format->format_type = XX_TYPE_ARCHIVE;
    format->is_archive = true;
    format->is_valid = true;
    format->base_info_handled = true;
    gi_list_free(list);
    return true;
}

int64_t xx_gentee_installer_get_format_size(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_gentee_installer_handle_base_info(format, pd)) ? format->format_size : -1;
}

uint64_t xx_gentee_installer_get_number_of_archive_records(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_gentee_installer_handle_base_info(format, pd)) ? ((xx_gentee_installer *)format)->number_of_records : 0U;
}

xx_archive_record_state *xx_gentee_installer_create_archive_records_reading(Abstractformat *format, const xx_list_s *options, xx_pd_struct *pd)
{
    gi_list *list;
    xx_archive_record_state *state;
    if (!gi_walk(format, &list, true, pd)) return NULL;
    /* An empty installer is valid only after a decoded END command at exact
     * physical EOF. Runtime-only templates and interrupted chains still fail. */
    if (list->count == 0U && (!list->complete || list->end != list->location.total)) {
        gi_list_free(list);
        return NULL;
    }
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) {
        gi_list_free(list);
        return NULL;
    }
    xx_archive_record_state_init(state, format);
    state->internal_state = list;
    state->free_internal = gi_list_free;
    state->total_records = (int64_t)list->count;
    if (!xx_format_append_options(&state->options, options) || (list->count && !gi_set_record(&state->current_record, &list->items[0]))) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = list->count != 0U;
    return state;
}

const xx_archive_record *xx_gentee_installer_get_current_archive_record(Abstractformat *format, xx_archive_record_state *state)
{
    return format && state && state->format == format && state->has_record ? &state->current_record : NULL;
}

bool xx_gentee_installer_archive_record_move_to_next(Abstractformat *format, xx_archive_record_state *state, xx_pd_struct *pd)
{
    gi_list *list;
    (void)pd;
    if (!format || !state || state->format != format || !(list = (gi_list *)state->internal_state) || ++list->index >= list->count) {
        if (state) state->has_record = false;
        return false;
    }
    ++state->current_index;
    state->has_record = gi_set_record(&state->current_record, &list->items[list->index]);
    return state->has_record;
}

bool xx_gentee_installer_unpack_current_archive_record(Abstractformat *format, xx_archive_record_state *state, xx_pd_struct *pd)
{
    gi_list *list;
    gi_member *member;
    const xx_var *path_option;
    const char *base = NULL;
    char *owned_base = NULL;
    char *path = NULL;
    bool result = false;
    bool created = false;
    if (!format || !state || state->format != format || !state->has_record || !(list = (gi_list *)state->internal_state) || list->index >= list->count || gi_stopped(pd))
        return false;
    member = &list->items[list->index];
    /* Cut off or undecodable: fail before any output file is created. */
    if (member->broken) return false;
    path_option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) return gi_replay_member(format, list, list->index, NULL, pd);
    if (!member->safe || !member->name || xx_extract_name_refused(member->name)) return false;
    if (path_option->type == XX_VAR_TYPE_STRING || path_option->type == XX_VAR_TYPE_STRING_VIEW) {
        base = xx_var_get_str(path_option);
    } else if (path_option->type == XX_VAR_TYPE_WSTRING || path_option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned_base = xx_str_unicode_to_utf8(xx_var_get_wstr(path_option));
        base = owned_base;
    }
    if (!base) goto done;
    path = (base[0] && base[xx_str_len(base) - 1U] != '/' && base[xx_str_len(base) - 1U] != '\\') ? xx_str_concat3(base, "/", member->name)
                                                                                                  : xx_str_concat(base, member->name);
    if (!path || !xx_store_create_dirs_a(path, false)) goto done;
    {
        xx_io_device *destination = xx_io_file_open(path, "wb");
        created = destination != NULL;
        if (!destination) goto done;
        result = gi_replay_member(format, list, list->index, destination, pd);
        if (xx_io_close(destination) != 0) result = false;
    }
done:
    if (!result && path && created) xx_rt_remove(path);
    if (path) xx_str_free(path);
    if (owned_base) xx_str_free(owned_base);
    return result;
}

void xx_gentee_installer_free_archive_records_reading(Abstractformat *format, xx_archive_record_state *state)
{
    (void)format;
    xx_archive_record_state_free(state);
}
