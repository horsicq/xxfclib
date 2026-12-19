/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Visioneer / ScanSoft PaperPort desktop files ("~DESKTOP.nnn", ".max").
 * Ported from XArchive's documents/xpaperport.cpp and cross-checked against
 * the reference reader's PaperPort handler (class jlb, VMT 006c20c8).
 *
 *   file header, 200 bytes at offset 0:
 *     0x00   3  char[3]  "ViG"
 *     0x03   1  u8       variant letter, 'C' 'D' 'E' or 'F'
 *     0x05   1  u8       0x1a
 *     0xa4   4  i32 LE   offset of the root object
 *
 *   every object is a 32-byte chunk header plus its payload:
 *     +0x00  2  char[2]  "VZ"
 *     +0x02  4  i32 LE   payload size, counted past this header
 *     +0x1a  2  u16 LE   chunk type: 0x8000 root, 0x4000 item, 0x1000 image
 *
 *   the root payload opens with 22 bytes whose u16 at +0 and u16 at +10 are
 *   both the page count, then one 12-byte entry per page whose i32 at +4
 *   points at that page's item object.  An item payload is 62 bytes whose
 *   i32 at +34 points at the page's image object.
 *
 * Recognition walks that whole tree: "ViG" plus the variant letter plus the
 * 0x1a, then the root chunk's type, then the duplicated page count (the two
 * copies must agree -- that is what makes a six-byte signature safe), then
 * for every page the item chunk's type and the image chunk's type.  A file
 * that reaches the end of that walk is a PaperPort desktop.
 *
 * Each page becomes one member.  A page is not a stored file: it is an image
 * object whose pixels live in a grid of independently coded tiles.
 *
 *   image object payload (everything after its "VZ" chunk header):
 *     +10    2  u16 LE   width in pixels
 *     +12    2  u16 LE   height in pixels
 *     +20    2  u16 LE   bits per pixel: 1, 8 or 24
 *     +34    2  i16 LE   tag, always 5
 *     +60    4  i32 LE   offset of the tile header
 *     +68    4  i32 LE   offset of the tile records
 *   tile header, 14 bytes:
 *     +0     2  u16 LE   0x000e
 *     +4     2  u16 LE   tile width (in bytes when the page is 1 bpp)
 *     +6     2  u16 LE   tile height
 *     +8     2  u16 LE   tiles across
 *     +10    2  u16 LE   tiles down
 *   then one 10-byte directory entry per tile, row by row:
 *     +0     2  u16 LE   compression: 1 raw, 2 line coded, 4 JPEG
 *     +2     4  i32 LE   record size
 *     +6     4  i32 LE   raw size
 *   and, at the tile record offset, the records in the same order:
 *     +0     2  u16 LE   tile index
 *     +2     2  u16 LE   tag: 0x43, or 0x44 for a stored full-width tile
 *     +4        record size - 4 payload bytes
 *
 * Compression 2 is a Visioneer line wrapper around CCITT T.6 two-dimensional
 * coding.  Every row opens with a 2-bit selector: 0 an uncompressed row, 1 an
 * explicit list of big-endian changing-element positions, 2 a T.6 coded row
 * against the previous one, 3 a 6-bit count of blank rows.
 *
 * A 1-bpp page is rendered (ported from XArchive's Algos/xpaperportdecoder.cpp)
 * to a bottom-up 1-bpp Windows BMP named "<page>.bmp", byte for byte what the
 * Qt reader writes for the known files.  An 8- or 24-bpp page carries JPEG
 * tiles, which neither reader decodes; such a page, and any page whose tile
 * grid, tile directory or record heads do not hold up (parse checks them all
 * before it calls a page rendered, within a work bound proportional to the
 * file), stays the raw image object payload, "<page>.ppobj", which is exactly
 * what the file holds.  The checks are structural: a page whose tile
 * bitstream is corrupt is listed as a BMP and fails when it is unpacked.
 *
 * Where this renderer differs from the Qt one, on input the known files never
 * contain: a T.6 row that ends in pass mode keeps its last changing element
 * (the colour of a0 runs on to the row end, as T.6 defines pass mode); a run
 * past the row end is cut at the row end instead of painting into the rows
 * below; stored (compression 1) rows are whole bytes, so a last-column tile
 * whose width is not a multiple of eight keeps its last pixels; and the pages
 * Qt would list as BMP and then fail on for a broken tile directory are raw
 * objects here.
 *
 * All 4 corpus samples in F:\ARC\ARC\PAPERPORT parse.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_names.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/document/paperport/xx_paperport.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef PAPERPORT
#define XX_PAPERPORT_FILE_TYPE XX_FILE_TYPE_PAPERPORT
#else
#define XX_PAPERPORT_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_PAPERPORT_METHOD_STORE 0U
/* A 1-bpp page rendered from its tile grid to a BMP. */
#define XX_PAPERPORT_METHOD_TILES 1U
#define XX_PAPERPORT_FILE_HEADER_SIZE 200
#define XX_PAPERPORT_ROOT_POINTER_OFFSET 164
#define XX_PAPERPORT_CHUNK_HEADER_SIZE 32
#define XX_PAPERPORT_ROOT_PREFIX_SIZE 22
#define XX_PAPERPORT_ROOT_ENTRY_SIZE 12
#define XX_PAPERPORT_ITEM_RECORD_SIZE 62
#define XX_PAPERPORT_OBJECT_HEADER_SIZE 0x88
#define XX_PAPERPORT_CHUNK_ROOT 0x8000U
#define XX_PAPERPORT_CHUNK_ITEM 0x4000U
#define XX_PAPERPORT_CHUNK_IMAGE 0x1000U
/* The root payload must be bigger than 0x35 for the count block to fit. */
#define XX_PAPERPORT_MIN_ROOT_PAYLOAD 0x36
/* The page count is a u16, so it is its own ceiling. */
#define XX_PAPERPORT_MAX_PAGES 0xffffU

#define XX_PAPERPORT_TILE_HEADER_SIZE 14
#define XX_PAPERPORT_TILE_DIR_SIZE 10
/* BITMAPFILEHEADER + BITMAPINFOHEADER + the two palette entries. */
#define XX_PAPERPORT_BMP_HEADER_SIZE 62
#define XX_PAPERPORT_MODE_BITS 7
#define XX_PAPERPORT_RUN_BITS 13
#define XX_PAPERPORT_MODE_SIZE (1 << XX_PAPERPORT_MODE_BITS)
#define XX_PAPERPORT_RUN_SIZE (1 << XX_PAPERPORT_RUN_BITS)
#define XX_PAPERPORT_MAX_DIMENSION 65535
/* The line codec may look this many bytes past a tile payload; they read as
 * zero. */
#define XX_PAPERPORT_TILE_PADDING 16
/* A page never needs more canvas than this; a corrupt geometry stops here. */
#define XX_PAPERPORT_MAX_CANVAS ((int64_t)256 * 1024 * 1024)
/* The two changing-element lists of the widest possible tile. */
#define XX_PAPERPORT_LINE_BUFFER_BYTES ((uint64_t)(2 * (XX_PAPERPORT_MAX_DIMENSION + 4) + 8) * sizeof(int32_t))

typedef struct xx_paperport_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t packed_size;
    uint64_t unpacked_size;
    uint32_t crc32;
    uint32_t method;
    bool has_crc;
    bool is_folder;
    /* The memory limit of the unpack in progress (the operation's option,
     * else the format's), set just before the member is decoded. */
    bool has_memory_limit;
    uint64_t memory_limit;
} xx_paperport_member;

/* What the object header and the tile header say about one page. */
typedef struct xx_paperport_geometry_s {
    int32_t width;
    int32_t height;
    int32_t bits_per_pixel;
    int32_t tile_header_offset;
    int32_t tile_data_offset;
    int32_t stride;      /* bytes per BMP row */
    int64_t output_size; /* size of the rendered BMP */
} xx_paperport_geometry;

/* One slot of a flat prefix-code lookup table. */
typedef struct xx_paperport_code_s {
    uint8_t length;
    uint16_t value;
} xx_paperport_code;

typedef struct xx_paperport_tables_s {
    xx_paperport_code white[XX_PAPERPORT_RUN_SIZE];
    xx_paperport_code black[XX_PAPERPORT_RUN_SIZE];
    xx_paperport_code mode[XX_PAPERPORT_MODE_SIZE];
} xx_paperport_tables;

/* One tile payload.  Offsets in [size, limit) read as zero. */
typedef struct xx_paperport_input_s {
    const uint8_t *data;
    int32_t size;
    int32_t limit;
} xx_paperport_input;

/* The top-down 1-bpp page the tiles are painted into. */
typedef struct xx_paperport_canvas_s {
    uint8_t *data;
    int64_t size;
    int32_t stride;
} xx_paperport_canvas;

/* The tile grid of a 1-bpp page, from its tile header. */
typedef struct xx_paperport_grid_s {
    int32_t tile_width; /* pixels, a multiple of eight */
    int32_t tile_height;
    int32_t across;
    int32_t down;
} xx_paperport_grid;

/* How one tile is stored and which part of the page it covers, from its
 * directory entry and its record head. */
typedef struct xx_paperport_tile_s {
    int32_t compression; /* 1 stored rows, 2 line coded */
    int32_t width;       /* pixels the tile covers */
    int32_t height;
    int32_t record_size; /* the four-byte record head, then the payload */
    int64_t row_offset;  /* canvas offset of the tile's first row */
} xx_paperport_tile;

/* A bounded window over part of an image object, refilled from the file on
 * demand: parse checks the tile directory and the record heads through two of
 * these instead of reading the object whole. */
#define XX_PAPERPORT_WINDOW_SIZE 4096
typedef struct xx_paperport_window_s {
    int64_t start; /* object offset of data[0]; -1 while empty */
    int64_t length;
    uint8_t data[XX_PAPERPORT_WINDOW_SIZE];
} xx_paperport_window;

/* What one parse may still spend on checking tiles, over all its pages.  Each
 * distinct tile has a ten-byte directory entry in the file, and the windows
 * over pages that do not overlap read each object byte about twice, so files
 * whose pages are their own objects never come near these; pages that point
 * at the same or overlapping bytes again and again do, and once the work is
 * spent a page stays the raw object. */
typedef struct xx_paperport_work_s {
    int64_t tiles; /* tile checks left */
    int64_t bytes; /* window bytes left to read */
} xx_paperport_work;

typedef struct xx_paperport_stream_s {
    xx_paperport_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_paperport_stream;

static void xx_paperport_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_paperport_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_paperport_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static XXFC_MAYBE_UNUSED char *xx_paperport_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_paperport_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_paperport_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_paperport_add(xx_paperport_stream *stream, const xx_paperport_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_paperport_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_paperport_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* Read one "VZ" chunk header and report its payload size and type.  Every
 * read is bounded against the real file before it happens. */
static bool xx_paperport_chunk(Abstractformat *self, int64_t span, int64_t offset, int64_t *size, uint32_t *type)
{
    uint8_t head[XX_PAPERPORT_CHUNK_HEADER_SIZE];
    int64_t payload;

    if (offset < 0 || offset > span || span - offset < XX_PAPERPORT_CHUNK_HEADER_SIZE) {
        return false;
    }
    if (!xx_paperport_read_at(self, self->base_address + offset, head, sizeof(head))) {
        return false;
    }
    if (head[0] != 'V' || head[1] != 'Z') return false;
    payload = (int64_t)(int32_t)xx_data_get_u32(head + 2, 4, 0, false);
    if (payload < XX_PAPERPORT_CHUNK_HEADER_SIZE) return false;
    *size = payload;
    *type = xx_data_get_u16(head + 26, 2, 0, false);
    return true;
}

/* Pages are anonymous; they are filed under their one-based page number:
 * "<page>.bmp" for a rendered page, "<page>.ppobj" for a raw image object. */
static char *xx_paperport_page_name(uint32_t page, bool rendered)
{
    char text[32];
    size_t length = 0U;
    uint32_t scale = 1U;
    const char *suffix = rendered ? ".bmp" : ".ppobj";
    size_t at = 0U;

    while (page / scale >= 10U && scale <= 100000000U) scale *= 10U;
    for (; scale != 0U; scale /= 10U) {
        text[length++] = (char)('0' + ((page / scale) % 10U));
    }
    while (suffix[at]) text[length++] = suffix[at++];
    text[length] = 0;
    return xx_str_dup(text);
}

/* ------------------------------------------------------------ geometry -- */

/* The 0x88-byte image object header: page size, depth and where the tile
 * header and the tile records live.  `object` holds at least
 * XX_PAPERPORT_OBJECT_HEADER_SIZE bytes. */
static bool xx_paperport_object_geometry(const uint8_t *object, xx_paperport_geometry *geometry)
{
    const size_t size = XX_PAPERPORT_OBJECT_HEADER_SIZE;
    const int32_t width = (int32_t)xx_data_get_u16(object, size, 10, false);
    const int32_t height = (int32_t)xx_data_get_u16(object, size, 12, false);
    const int32_t bits = (int32_t)xx_data_get_u16(object, size, 20, false);
    const int32_t tag = (int32_t)xx_data_get_i16(object, size, 34, false);
    const int32_t tile_header = xx_data_get_i32(object, size, 60, false);
    const int32_t tile_data = xx_data_get_i32(object, size, 68, false);

    if (tag != 5) return false;
    if (width < 1 || height < 1) return false;
    if (bits != 1 && bits != 8 && bits != 24) return false;
    if (tile_header < XX_PAPERPORT_OBJECT_HEADER_SIZE || tile_data < XX_PAPERPORT_OBJECT_HEADER_SIZE) {
        return false;
    }
    xx_mem_zero(geometry, sizeof(*geometry));
    geometry->width = width;
    geometry->height = height;
    geometry->bits_per_pixel = bits;
    geometry->tile_header_offset = tile_header;
    geometry->tile_data_offset = tile_data;
    return true;
}

/* The 14-byte tile header: it has to open with 0x000e and describe a grid of
 * at least one tile.  Completes `geometry` with the BMP row size and the size
 * of the rendered file, and refuses a page bigger than the canvas ceiling. */
static bool xx_paperport_tile_geometry(const uint8_t *tile, xx_paperport_geometry *geometry)
{
    const size_t size = XX_PAPERPORT_TILE_HEADER_SIZE;
    int64_t stride;

    if (xx_data_get_u16(tile, size, 0, false) != 0x000eU) return false;
    if (xx_data_get_u16(tile, size, 4, false) < 1U || xx_data_get_u16(tile, size, 6, false) < 1U || xx_data_get_u16(tile, size, 8, false) < 1U ||
        xx_data_get_u16(tile, size, 10, false) < 1U) {
        return false;
    }
    stride = (((int64_t)geometry->width * geometry->bits_per_pixel + 31) / 32) * 4;
    if (stride * geometry->height > XX_PAPERPORT_MAX_CANVAS) return false;
    geometry->stride = (int32_t)stride;
    geometry->output_size = XX_PAPERPORT_BMP_HEADER_SIZE + stride * geometry->height;
    return true;
}

/* ------------------------------------------------------------ renderer -- */

/* The run-length and mode tables are the public CCITT T.4 / T.6 code tables,
 * written out as bit strings and expanded into flat lookup tables: each code
 * goes to index code << (table bits - code length), then every slot no code
 * claimed inherits the entry before it. */
static const char *const xx_paperport_white_term[64] = {
    "00110101", "000111",   "0111",     "1000",     "1011",     "1100",     "1110",     "1111",     "10011",    "10100",    "00111",
    "01000",    "001000",   "000011",   "110100",   "110101",   "101010",   "101011",   "0100111",  "0001100",  "0001000",  "0010111",
    "0000011",  "0000100",  "0101000",  "0101011",  "0010011",  "0100100",  "0011000",  "00000010", "00000011", "00011010", "00011011",
    "00010010", "00010011", "00010100", "00010101", "00010110", "00010111", "00101000", "00101001", "00101010", "00101011", "00101100",
    "00101101", "00000100", "00000101", "00001010", "00001011", "01010010", "01010011", "01010100", "01010101", "00100100", "00100101",
    "01011000", "01011001", "01011010", "01011011", "01001010", "01001011", "00110010", "00110011", "00110100"};

static const char *const xx_paperport_white_makeup[27] = {
    "11011",     "10010",     "010111",    "0110111",   "00110110",  "00110111",  "01100100",  "01100101",  "01101000",
    "01100111",  "011001100", "011001101", "011010010", "011010011", "011010100", "011010101", "011010110", "011010111",
    "011011000", "011011001", "011011010", "011011011", "010011000", "010011001", "010011010", "011000",    "010011011"};

static const char *const xx_paperport_black_term[64] = {
    "0000110111",   "010",          "11",           "10",           "011",          "0011",         "0010",         "00011",
    "000101",       "000100",       "0000100",      "0000101",      "0000111",      "00000100",     "00000111",     "000011000",
    "0000010111",   "0000011000",   "0000001000",   "00001100111",  "00001101000",  "00001101100",  "00000110111",  "00000101000",
    "00000010111",  "00000011000",  "000011001010", "000011001011", "000011001100", "000011001101", "000001101000", "000001101001",
    "000001101010", "000001101011", "000011010010", "000011010011", "000011010100", "000011010101", "000011010110", "000011010111",
    "000001101100", "000001101101", "000011011010", "000011011011", "000001010100", "000001010101", "000001010110", "000001010111",
    "000001100100", "000001100101", "000001010010", "000001010011", "000000100100", "000000110111", "000000111000", "000000100111",
    "000000101000", "000001011000", "000001011001", "000000101011", "000000101100", "000001011010", "000001100110", "000001100111"};

static const char *const xx_paperport_black_makeup[27] = {
    "0000001111",    "000011001000",  "000011001001",  "000001011011",  "000000110011",  "000000110100",  "000000110101",
    "0000001101100", "0000001101101", "0000001001010", "0000001001011", "0000001001100", "0000001001101", "0000001110010",
    "0000001110011", "0000001110100", "0000001110101", "0000001110110", "0000001110111", "0000001010010", "0000001010011",
    "0000001010100", "0000001010101", "0000001011010", "0000001011011", "0000001100100", "0000001100101"};

/* Extended make-up codes, shared by both colours: 1792, 1856, ... 2560. */
static const char *const xx_paperport_ext_makeup[13] = {
    "00000001000",  "00000001100",  "00000001101",  "000000010010", "000000010011", "000000010100", "000000010101",
    "000000010110", "000000010111", "000000011100", "000000011101", "000000011110", "000000011111"};

/* Vertical -3..+3, then horizontal, then pass: the table stores the index and
 * the decoder reads it as (index - 3). */
static const char *const xx_paperport_mode_codes[9] = {"0000010", "000010", "010", "1", "011", "000011", "0000011", "001", "0001"};

static void xx_paperport_place(xx_paperport_code *table, int32_t bits, const char *code, uint16_t value)
{
    int32_t length = 0;
    uint32_t pattern = 0U;

    while (code[length] != '\0') {
        pattern = (pattern << 1) | (code[length] == '1' ? 1U : 0U);
        ++length;
    }
    if (length < 1 || length > bits) return;
    pattern <<= (uint32_t)(bits - length);
    if (pattern >= ((uint32_t)1 << bits)) return;
    table[pattern].length = (uint8_t)length;
    table[pattern].value = value;
}

static void xx_paperport_expand(xx_paperport_code *table, int32_t count)
{
    int32_t index;

    for (index = 1; index < count; ++index) {
        if (table[index].length == 0U) table[index] = table[index - 1];
    }
}

static void xx_paperport_build_run_table(xx_paperport_code *table, const char *const *term, const char *const *makeup)
{
    int32_t index;

    for (index = 0; index < 64; ++index) xx_paperport_place(table, XX_PAPERPORT_RUN_BITS, term[index], (uint16_t)index);
    for (index = 0; index < 27; ++index) xx_paperport_place(table, XX_PAPERPORT_RUN_BITS, makeup[index], (uint16_t)((index + 1) << 6));
    for (index = 0; index < 13; ++index) {
        xx_paperport_place(table, XX_PAPERPORT_RUN_BITS, xx_paperport_ext_makeup[index], (uint16_t)((index + 28) << 6));
    }
    xx_paperport_expand(table, XX_PAPERPORT_RUN_SIZE);
}

/* `tables` arrives zeroed. */
static void xx_paperport_build_tables(xx_paperport_tables *tables)
{
    int32_t index;

    xx_paperport_build_run_table(tables->white, xx_paperport_white_term, xx_paperport_white_makeup);
    xx_paperport_build_run_table(tables->black, xx_paperport_black_term, xx_paperport_black_makeup);
    for (index = 0; index < 9; ++index) {
        xx_paperport_place(tables->mode, XX_PAPERPORT_MODE_BITS, xx_paperport_mode_codes[index], (uint16_t)index);
    }
    xx_paperport_expand(tables->mode, XX_PAPERPORT_MODE_SIZE);
}

/* Every read of a tile payload goes through these, so it is bounds checked in
 * one place.  The padding behind the payload reads as zero. */
static uint32_t xx_paperport_in_raw(const xx_paperport_input *input, int32_t offset)
{
    return offset < input->size ? (uint32_t)input->data[offset] : 0U;
}

static bool xx_paperport_in_u8(const xx_paperport_input *input, int32_t offset, uint32_t *value)
{
    if (offset < 0 || offset >= input->limit) return false;
    *value = xx_paperport_in_raw(input, offset);
    return true;
}

static bool xx_paperport_in_be16(const xx_paperport_input *input, int32_t offset, uint32_t *value)
{
    if (offset < 0 || offset > input->limit - 2) return false;
    *value = (xx_paperport_in_raw(input, offset) << 8) | xx_paperport_in_raw(input, offset + 1);
    return true;
}

static bool xx_paperport_in_be32(const xx_paperport_input *input, int32_t offset, uint32_t *value)
{
    if (offset < 0 || offset > input->limit - 4) return false;
    *value = (xx_paperport_in_raw(input, offset) << 24) | (xx_paperport_in_raw(input, offset + 1) << 16) | (xx_paperport_in_raw(input, offset + 2) << 8) |
             xx_paperport_in_raw(input, offset + 3);
    return true;
}

static bool xx_paperport_in_copy(const xx_paperport_input *input, int32_t offset, int32_t count, uint8_t *destination)
{
    int32_t index;

    if (offset < 0 || count < 0 || offset > input->limit - count) return false;
    for (index = 0; index < count; ++index) destination[index] = (uint8_t)xx_paperport_in_raw(input, offset + index);
    return true;
}

static bool xx_paperport_canvas_fill(xx_paperport_canvas *canvas, int64_t offset, uint8_t value)
{
    if (offset < 0 || offset >= canvas->size) return false;
    canvas->data[offset] = value;
    return true;
}

static bool xx_paperport_canvas_or(xx_paperport_canvas *canvas, int64_t offset, uint8_t value)
{
    if (offset < 0 || offset >= canvas->size) return false;
    canvas->data[offset] |= value;
    return true;
}

static bool xx_paperport_canvas_and(xx_paperport_canvas *canvas, int64_t offset, uint8_t value)
{
    if (offset < 0 || offset >= canvas->size) return false;
    canvas->data[offset] &= value;
    return true;
}

/* Changing elements of one raw 1-bpp row, white first, closed by three copies
 * of the width. */
static bool xx_paperport_row_elements(const xx_paperport_input *input, int32_t offset, int32_t width, int32_t *buffer, int32_t buffer_size, int32_t base)
{
    const int32_t row_bytes = (width + 7) >> 3;
    int32_t p = base;
    int32_t color = 0;
    int32_t position = 0;
    int32_t k;

    for (k = 0; k < row_bytes; ++k) {
        uint32_t byte = 0U;
        int32_t bit;

        if (!xx_paperport_in_u8(input, offset + k, &byte)) return false;
        for (bit = 0; bit < 8; ++bit) {
            const int32_t value = (int32_t)((byte >> (7 - bit)) & 1U);
            if (value != color) {
                if (p < 0 || p >= buffer_size) return false;
                buffer[p++] = position + bit;
                color = value;
            }
        }
        position += 8;
    }
    if (p < 0 || p + 2 >= buffer_size) return false;
    buffer[p] = width;
    buffer[p + 1] = width;
    buffer[p + 2] = width;
    return true;
}

/* Paint the black runs a changing-element list describes into one row.  A
 * run that a corrupt row carries past the row end is cut at the row end, so
 * it cannot spill into the rows below. */
static bool xx_paperport_render_row(const int32_t *buffer, int32_t buffer_size, int32_t base, xx_paperport_canvas *canvas, int64_t row_offset, int32_t width)
{
    int32_t p = base;
    int32_t a;

    if (p < 0 || p >= buffer_size) return false;
    a = buffer[p];
    if (a == width) return true;
    ++p;
    while (a < width) {
        int32_t b;
        int64_t at;

        if (p < 0 || p >= buffer_size) return false;
        b = buffer[p++];
        if (b > width) b = width;
        if (a < 0) return false;
        at = row_offset + (a >> 3);
        if (!xx_paperport_canvas_or(canvas, at, (uint8_t)(0xffU >> (a & 7)))) return false;
        a -= a & 7;
        for (;;) {
            a += 8;
            if (b <= a) break;
            if (!xx_paperport_canvas_fill(canvas, at + 1, 0xffU)) return false;
            ++at;
        }
        if (a != b) {
            const int32_t shift = (8 - (b & 7)) & 0x1f;
            const uint8_t mask = shift >= 8 ? (uint8_t)0U : (uint8_t)(0xffU << shift);
            if (!xx_paperport_canvas_and(canvas, at, mask)) return false;
        }
        if (b >= width) return true;
        if (p < 0 || p >= buffer_size) return false;
        a = buffer[p++];
    }
    return true;
}

/* Top up the bit accumulator with one big-endian word when fewer than 16 bits
 * are left in it. */
static bool xx_paperport_refill(const xx_paperport_input *input, uint32_t *accumulator, int32_t *pb, int32_t *bits)
{
    if (*bits < 16) {
        uint32_t word = 0U;

        if (!xx_paperport_in_be16(input, *pb, &word)) return false;
        *accumulator = (*accumulator << 16) | word;
        *pb += 2;
        *bits += 16;
    }
    return true;
}

/* One T.6 two-dimensional coded row.  `reference` and `current` are the
 * buffer positions of the previous and of this row's changing-element list;
 * `consumed` receives the number of bits used.  A horizontal-mode run at the
 * start of a row counts from a0 = -1: PaperPort's encoder does, and the rows
 * of the known files stay in step only that way. */
static bool xx_paperport_decode_2d(const xx_paperport_input *input, int32_t p, int32_t bit_offset, int32_t width, int32_t *buffer, int32_t buffer_size,
                                   int32_t reference, int32_t current, const xx_paperport_tables *tables, int32_t *consumed, xx_pd_struct *pd)
{
    uint32_t accumulator = 0U;
    uint32_t steps = 0U;
    int32_t p5;
    int32_t pb;
    int32_t color = 0;
    int32_t a0 = -1;
    int32_t j = reference + 1;
    int32_t bits = 16 - bit_offset;
    int32_t run;
    bool ended = false;
    bool passed_end = false;

    if (current < 0 || current >= buffer_size) return false;
    buffer[current] = -1;
    p5 = current + 1;
    if (!xx_paperport_in_be16(input, p, &accumulator)) return false;
    pb = p + 2;

    while (!ended) {
        for (;;) {
            const xx_paperport_code *code;
            int32_t k;

            for (;;) {
                if (j < 0 || j >= buffer_size) return false;
                if (buffer[j] > a0) break;
                j += 2;
            }
            /* A long corrupt row is still bounded by its input; this keeps it
             * cancellable. */
            if (pd && (++steps & 0x3ffU) == 0U && xx_pd_is_stopped(pd)) return false;
            if (!xx_paperport_refill(input, &accumulator, &pb, &bits)) return false;
            if (bits < XX_PAPERPORT_MODE_BITS || bits > 32) return false;
            code = &tables->mode[(accumulator >> (bits - XX_PAPERPORT_MODE_BITS)) & 0x7fU];
            if (code->length == 0U) return false;
            bits -= code->length;
            k = (int32_t)code->value - 3;
            if (k == 4) break; /* horizontal */
            if (k == 5) {      /* pass */
                if (j + 1 >= buffer_size) return false;
                a0 = buffer[j + 1];
                if (a0 >= width) {
                    passed_end = true;
                    ended = true;
                    break;
                }
            } else { /* vertical */
                a0 = buffer[j] + k;
                if (p5 < 0 || p5 >= buffer_size) return false;
                buffer[p5++] = a0;
                if (a0 >= width) {
                    ended = true;
                    break;
                }
                color = ~color;
                --j;
            }
        }
        if (ended) break;

        for (run = 0; run < 2; ++run) {
            for (;;) {
                const xx_paperport_code *code;

                if (!xx_paperport_refill(input, &accumulator, &pb, &bits)) return false;
                if (bits < XX_PAPERPORT_RUN_BITS || bits > 32) return false;
                code = &(color != 0 ? tables->black : tables->white)[(accumulator >> (bits - XX_PAPERPORT_RUN_BITS)) & 0x1fffU];
                if (code->length == 0U) return false;
                bits -= code->length;
                a0 += (int32_t)code->value;
                if (a0 > width + XX_PAPERPORT_MAX_DIMENSION) return false;
                if (code->value < 0x40U) break;
            }
            color = ~color;
            if (p5 < 0 || p5 >= buffer_size) return false;
            buffer[p5++] = a0;
        }
        if (a0 >= width) break;
    }

    if (passed_end) {
        /* Pass mode adds no changing element: the colour of a0 runs on to the
         * row end, and the last element stays.  Close the list behind it. */
        if (p5 < 0 || p5 + 2 >= buffer_size) return false;
        buffer[p5] = width;
        buffer[p5 + 1] = width;
        buffer[p5 + 2] = width;
    } else {
        /* The element that reached the row end becomes the width. */
        if (p5 - 1 < 0 || p5 + 1 >= buffer_size) return false;
        buffer[p5 + 1] = width;
        buffer[p5] = width;
        buffer[p5 - 1] = width;
    }
    *consumed = (pb - p) * 8 - bit_offset - bits;
    return true;
}

/* The rows of one line-coded (compression 2) tile.  `width` is already
 * rounded up to a multiple of eight; `buffer` holds two changing-element
 * lists of width + 4 slots each, which swap roles from row to row. */
static bool xx_paperport_decode_rows(const xx_paperport_input *input, int32_t available, int32_t width, int32_t height, xx_paperport_canvas *canvas,
                                     int64_t row_offset, const xx_paperport_tables *tables, int32_t *buffer, int32_t buffer_size, xx_pd_struct *pd)
{
    const int32_t row_bytes = (width + 7) >> 3;
    int32_t next = width + 4;
    int32_t reference = 0;
    int32_t p = 0;
    int32_t q = 0;
    int32_t avail = available;
    int64_t row = row_offset;
    int32_t rows_left = height;

    for (;;) {
        const int32_t current = next;
        uint32_t word = 0U;
        int32_t mode;
        int32_t bit_position;

        if (pd && xx_pd_is_stopped(pd)) return false;
        if (q > 15) {
            q -= 16;
            p += 2;
            avail -= 2;
        }
        if (avail < 4) return false;
        if (!xx_paperport_in_be32(input, p, &word)) return false;
        mode = (int32_t)((word >> (30 - q)) & 3U);
        bit_position = q + 2;

        if (mode == 0) {
            /* An uncompressed row, byte aligned. */
            const int32_t advance = (q + 9) >> 3;
            const int32_t lp = p + advance;

            avail -= advance;
            if (avail < row_bytes) return false;
            if (row < 0 || row > canvas->size - row_bytes) return false;
            if (!xx_paperport_in_copy(input, lp, row_bytes, canvas->data + row)) return false;
            if (!xx_paperport_row_elements(input, lp, width, buffer, buffer_size, current + 1)) return false;
            p = lp + row_bytes;
            avail -= row_bytes;
            q = 0;
        } else if (mode == 1) {
            /* An explicit list of changing elements, u16 BE each, closed by
             * the width. */
            const int32_t advance = (q + 9) >> 3;
            const int32_t lp = p + advance;
            uint32_t value = 0U;
            int32_t last;
            int32_t bytes;

            if (current < 0 || current + 1 >= buffer_size) return false;
            buffer[current] = -1;
            avail -= advance;
            if (avail < 2) return false;
            if (!xx_paperport_in_be16(input, lp, &value)) return false;
            if ((int32_t)value > width) return false;
            buffer[current + 1] = (int32_t)value;
            last = current + 1;
            if ((int32_t)value != width) {
                int32_t k = 0;

                for (;;) {
                    if (avail < k * 2 + 2) return false;
                    if (!xx_paperport_in_be16(input, lp + (k + 1) * 2, &value)) return false;
                    if ((int32_t)value > width) return false;
                    ++last;
                    ++k;
                    if (k > width) return false;
                    if (last < 0 || last >= buffer_size) return false;
                    buffer[last] = (int32_t)value;
                    if ((int32_t)value == width) break;
                }
            }
            if (last + 2 >= buffer_size) return false;
            buffer[last + 1] = width;
            buffer[last + 2] = width;
            if (!xx_paperport_render_row(buffer, buffer_size, current + 1, canvas, row, width)) return false;
            bytes = (last - current) * 2;
            p = lp + bytes;
            avail -= bytes;
            q = 0;
        } else if (mode == 2) {
            /* A T.6 coded row against the previous one; the next row starts
             * in the 16-bit word this one ends in. */
            int32_t used = 0;
            int32_t total;
            int32_t advance;

            if (!xx_paperport_decode_2d(input, p, bit_position, width, buffer, buffer_size, reference, current, tables, &used, pd)) return false;
            total = used + bit_position;
            if (total < 0) return false;
            advance = (total >> 3) & ~1;
            q = total & 0xf;
            p += advance;
            avail -= advance;
            if (!xx_paperport_render_row(buffer, buffer_size, current + 1, canvas, row, width)) return false;
        } else {
            /* A 6-bit count of blank rows. */
            int32_t skip;

            if (current + 3 >= buffer_size) return false;
            buffer[current + 1] = width;
            buffer[current + 2] = width;
            buffer[current + 3] = width;
            if (bit_position > 15) {
                bit_position = q - 14;
                p += 2;
                avail -= 2;
            }
            if (avail < 4) return false;
            if (!xx_paperport_in_be32(input, p, &word)) return false;
            if (bit_position < 0 || bit_position > 26) return false;
            skip = (int32_t)((word >> (26 - bit_position)) & 0x3fU);
            q = bit_position + 6;
            if (skip < 1) return false;
            row += (int64_t)canvas->stride * (skip - 1);
            rows_left = rows_left - skip + 1;
        }

        row += canvas->stride;
        --rows_left;
        next = reference;
        reference = current;
        if (rows_left <= 0) break;
        if (row < 0) return false;
    }
    return true;
}

static bool xx_paperport_decode_tile(const xx_paperport_input *input, int32_t available, int32_t width, int32_t height, xx_paperport_canvas *canvas,
                                     int64_t row_offset, const xx_paperport_tables *tables, xx_pd_struct *pd)
{
    int32_t *buffer;
    int32_t span;
    int32_t buffer_size;
    bool ok;

    if (width <= 0 || height <= 0 || width > XX_PAPERPORT_MAX_DIMENSION) return false;
    span = width + 4;
    buffer_size = 2 * span + 8;
    buffer = (int32_t *)xx_mem_calloc((size_t)buffer_size, sizeof(*buffer));
    if (!buffer) return false;
    /* Both lists start as an all-white row: the -1 sentinel, then the width. */
    buffer[span] = -1;
    buffer[0] = -1;
    buffer[1] = width;
    buffer[2] = width;
    buffer[3] = width;
    ok = xx_paperport_decode_rows(input, available, width, height, canvas, row_offset, tables, buffer, buffer_size, pd);
    xx_mem_free(buffer);
    return ok;
}

/* The tile header's grid, checked against the page and the object: whole
 * bytes per full tile, no tile column or row that starts outside the page,
 * and a directory entry for every tile inside the object. */
static bool xx_paperport_grid_of(const uint8_t *tile_header, const xx_paperport_geometry *geometry, int64_t object_size, xx_paperport_grid *grid)
{
    const int64_t directory = (int64_t)geometry->tile_header_offset + XX_PAPERPORT_TILE_HEADER_SIZE;

    grid->tile_width = (int32_t)xx_data_get_u16(tile_header, XX_PAPERPORT_TILE_HEADER_SIZE, 4, false) * 8;
    grid->tile_height = (int32_t)xx_data_get_u16(tile_header, XX_PAPERPORT_TILE_HEADER_SIZE, 6, false);
    grid->across = (int32_t)xx_data_get_u16(tile_header, XX_PAPERPORT_TILE_HEADER_SIZE, 8, false);
    grid->down = (int32_t)xx_data_get_u16(tile_header, XX_PAPERPORT_TILE_HEADER_SIZE, 10, false);
    if (grid->tile_width < 8 || grid->tile_width > XX_PAPERPORT_MAX_DIMENSION) return false;
    if (grid->tile_height < 1 || grid->across < 1 || grid->down < 1) return false;
    if ((int64_t)grid->tile_width * (grid->across - 1) >= geometry->width) return false;
    if ((int64_t)grid->tile_height * (grid->down - 1) >= geometry->height) return false;
    if (directory > object_size || (int64_t)grid->across * grid->down * XX_PAPERPORT_TILE_DIR_SIZE > object_size - directory) return false;
    return true;
}

/* The record that directory entry `entry` describes starts at object offset
 * `data`: it has to hold its four-byte head and lie inside the object.  This
 * is proved before the head is read. */
static bool xx_paperport_record_fits(const uint8_t *entry, int64_t data, int64_t object_size)
{
    const int32_t record_size = xx_data_get_i32(entry, XX_PAPERPORT_TILE_DIR_SIZE, 2, false);

    return record_size >= 4 && data >= 0 && data <= object_size - record_size;
}

/* Tile `index` at grid row `r`, column `c`: its directory entry and its record
 * head decide how it is stored and which part of the page it covers.  Every
 * structural check the painter relies on is made here, so parse and paint
 * agree on which pages render. */
static bool xx_paperport_tile_of(const xx_paperport_geometry *geometry, const xx_paperport_grid *grid, int32_t r, int32_t c, int32_t index,
                                 const uint8_t *entry, const uint8_t *head, xx_paperport_tile *tile)
{
    const int32_t raw_size = xx_data_get_i32(entry, XX_PAPERPORT_TILE_DIR_SIZE, 6, false);
    const int32_t tag = (int32_t)xx_data_get_u16(head, 4, 2, false);
    const int64_t x = (int64_t)c * grid->tile_width;

    tile->compression = (int32_t)xx_data_get_u16(entry, XX_PAPERPORT_TILE_DIR_SIZE, 0, false);
    tile->record_size = xx_data_get_i32(entry, XX_PAPERPORT_TILE_DIR_SIZE, 2, false);
    tile->width = c == grid->across - 1 ? geometry->width - grid->tile_width * (grid->across - 1) : grid->tile_width;
    tile->height = r == grid->down - 1 ? geometry->height - grid->tile_height * (grid->down - 1) : grid->tile_height;
    if (tile->width < 1 || tile->height < 1 || tile->record_size < 4) return false;
    if ((int32_t)xx_data_get_u16(head, 4, 0, false) != index) return false;
    if (tag != 0x43 && tag != 0x44) return false;
    if (tag == 0x44) {
        /* A stored tile, always as wide as a full tile. */
        if (tile->record_size != raw_size) return false;
        tile->compression = 1;
        tile->width = grid->tile_width;
    }
    tile->row_offset = (int64_t)r * grid->tile_height * geometry->stride + (x >> 3);
    if (tile->row_offset < 0 || tile->row_offset >= (int64_t)geometry->stride * geometry->height) return false;
    if (tile->compression == 1) {
        /* Stored rows of whole bytes: a row whose width is not a multiple of
         * eight ends in a partly used byte. */
        return (x & 7) == 0 && ((int64_t)tile->width + 7) / 8 * tile->height <= (int64_t)tile->record_size - 4;
    }
    if (tile->compression == 2) {
        /* The line codec works on the width rounded up to whole bytes, which
         * has to stay inside the codec's limit. */
        return tile->record_size - 4 <= INT32_MAX - XX_PAPERPORT_TILE_PADDING && ((tile->width + 7) & ~7) <= XX_PAPERPORT_MAX_DIMENSION;
    }
    /* Compression 4 is a JPEG tile; not rendered. */
    return false;
}

/* `size` bytes at object offset `offset` through `window`, which never reads
 * past object offset `end`; the caller has proved the bytes lie before it.  A
 * refill is charged to `work`.  NULL on a read error or when the work is
 * spent. */
static const uint8_t *xx_paperport_window_at(Abstractformat *self, xx_paperport_window *window, int64_t object_offset, int64_t end, int64_t offset,
                                             int64_t size, xx_paperport_work *work)
{
    if (window->start < 0 || offset < window->start || offset - window->start > window->length - size) {
        int64_t length = end - offset;

        if (length > XX_PAPERPORT_WINDOW_SIZE) length = XX_PAPERPORT_WINDOW_SIZE;
        if (offset < 0 || length < size || length > work->bytes) return NULL;
        work->bytes -= length;
        if (!xx_paperport_read_at(self, self->base_address + object_offset + offset, window->data, (size_t)length)) return NULL;
        window->start = offset;
        window->length = length;
    }
    return window->data + (offset - window->start);
}

/* Whether a 1-bpp page renders: its grid, and every tile's directory entry and
 * record head, pass the checks the painter makes.  A page that fails them is
 * published as the raw object, as before rendering existed.  The object is
 * read through two small windows, one over the directory and one over the
 * records, so the cost stays proportional to the object, and all of it is
 * charged to the parse's `work`: a page that needs more than is left stays
 * raw.  The checks are structural: a tile whose bitstream is corrupt passes
 * them, and its page then fails when it is unpacked (as in Qt) instead of
 * being published raw; decoding every page at parse time to find out would
 * double the cost of a listing. */
static bool xx_paperport_tiles_hold(Abstractformat *self, int64_t object_offset, int64_t object_size, const uint8_t *tile_header,
                                    const xx_paperport_geometry *geometry, xx_paperport_work *work, xx_pd_struct *pd)
{
    xx_paperport_grid grid;
    xx_paperport_window *windows;
    int64_t directory = (int64_t)geometry->tile_header_offset + XX_PAPERPORT_TILE_HEADER_SIZE;
    int64_t directory_end;
    int64_t data = geometry->tile_data_offset;
    int64_t tiles;
    int32_t index = 0;
    int32_t r;
    int32_t c;
    bool ok = true;

    if (!xx_paperport_grid_of(tile_header, geometry, object_size, &grid)) return false;
    tiles = (int64_t)grid.across * grid.down;
    if (tiles > work->tiles) return false;
    work->tiles -= tiles;
    directory_end = directory + tiles * XX_PAPERPORT_TILE_DIR_SIZE; /* inside the object: grid_of */
    windows = (xx_paperport_window *)xx_mem_alloc(2U * sizeof(*windows));
    if (!windows) return false;
    windows[0].start = -1;
    windows[0].length = 0;
    windows[1].start = -1;
    windows[1].length = 0;
    for (r = 0; ok && r < grid.down; ++r) {
        for (c = 0; ok && c < grid.across; ++c) {
            const uint8_t *entry;
            const uint8_t *head;
            xx_paperport_tile tile = {0, 0, 0, 0, 0};

            if (pd && (index & 0x3ff) == 0 && xx_pd_is_stopped(pd)) {
                ok = false;
                break;
            }
            entry = xx_paperport_window_at(self, &windows[0], object_offset, directory_end, directory, XX_PAPERPORT_TILE_DIR_SIZE, work);
            ok = entry && xx_paperport_record_fits(entry, data, object_size);
            if (!ok) break;
            head = xx_paperport_window_at(self, &windows[1], object_offset, object_size, data, 4, work);
            ok = head && xx_paperport_tile_of(geometry, &grid, r, c, index, entry, head, &tile);
            if (!ok) break;
            directory += XX_PAPERPORT_TILE_DIR_SIZE;
            data += tile.record_size;
            ++index;
        }
    }
    xx_mem_free(windows);
    return ok;
}

/* Paint every tile of a 1-bpp page into `canvas` (top-down rows of
 * geometry->stride bytes).  `object` is the whole image object payload; the
 * caller has already proved the tile header lies inside it. */
static bool xx_paperport_paint(const uint8_t *object, int64_t object_size, const xx_paperport_geometry *geometry, xx_paperport_canvas *canvas,
                               const xx_paperport_tables *tables, xx_pd_struct *pd)
{
    xx_paperport_grid grid;
    int64_t directory = (int64_t)geometry->tile_header_offset + XX_PAPERPORT_TILE_HEADER_SIZE;
    int64_t data = geometry->tile_data_offset;
    int32_t index = 0;
    int32_t r;
    int32_t c;

    if (!xx_paperport_grid_of(object + geometry->tile_header_offset, geometry, object_size, &grid)) return false;
    for (r = 0; r < grid.down; ++r) {
        for (c = 0; c < grid.across; ++c) {
            const uint8_t *entry = object + directory;
            xx_paperport_tile tile;

            if (pd && xx_pd_is_stopped(pd)) return false;
            if (directory > object_size - XX_PAPERPORT_TILE_DIR_SIZE) return false;
            directory += XX_PAPERPORT_TILE_DIR_SIZE;
            if (!xx_paperport_record_fits(entry, data, object_size)) return false;
            if (!xx_paperport_tile_of(geometry, &grid, r, c, index, entry, object + data, &tile)) return false;

            if (tile.compression == 1) {
                const int32_t bytes = (tile.width + 7) >> 3;
                /* A stored row never runs into the next canvas row: a full
                 * width stored tile in the last column is cut at the row. */
                const int64_t room = (int64_t)canvas->stride - (((int64_t)c * grid.tile_width) >> 3);
                const int32_t copy = room < bytes ? (int32_t)room : bytes;
                int32_t k;

                if (copy < 1) return false;
                for (k = 0; k < tile.height; ++k) {
                    const int64_t target = tile.row_offset + (int64_t)k * canvas->stride;

                    if (target < 0 || target > canvas->size - copy) return false;
                    xx_mem_copy(canvas->data + target, object + data + 4 + (int64_t)k * bytes, (size_t)copy);
                }
            } else {
                /* The codec counts the four-byte record head as available
                 * input and may look a few bytes past the payload, so the
                 * lookahead checks still pass on the last row. */
                xx_paperport_input input;

                input.data = object + data + 4;
                input.size = tile.record_size - 4;
                input.limit = input.size + XX_PAPERPORT_TILE_PADDING;
                if (!xx_paperport_decode_tile(&input, tile.record_size, (tile.width + 7) & ~7, tile.height, canvas, tile.row_offset, tables, pd)) {
                    return false;
                }
            }

            data += tile.record_size;
            ++index;
        }
    }
    return true;
}

/* Render a 1-bpp image object to a bottom-up Windows BMP of exactly
 * `expected` bytes (the size parse published). */
static bool xx_paperport_render(const uint8_t *object, size_t object_size, uint64_t expected, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    xx_paperport_geometry geometry;
    xx_paperport_canvas canvas;
    xx_paperport_tables *tables;
    uint8_t *output;
    size_t image_size;
    size_t total;
    int32_t y;
    bool ok;

    if (object_size < XX_PAPERPORT_OBJECT_HEADER_SIZE || object_size > (size_t)INT32_MAX) return false;
    if (!xx_paperport_object_geometry(object, &geometry)) return false;
    if ((int64_t)geometry.tile_header_offset > (int64_t)object_size - XX_PAPERPORT_TILE_HEADER_SIZE) return false;
    if (!xx_paperport_tile_geometry(object + geometry.tile_header_offset, &geometry)) return false;
    /* Only 1-bpp pages are renderable; 8- and 24-bpp pages carry JPEG tiles. */
    if (geometry.bits_per_pixel != 1) return false;
    if ((uint64_t)geometry.output_size != expected) return false;

    image_size = (size_t)((int64_t)geometry.stride * geometry.height);
    total = image_size + XX_PAPERPORT_BMP_HEADER_SIZE;
    tables = (xx_paperport_tables *)xx_mem_calloc(1U, sizeof(*tables));
    output = (uint8_t *)xx_mem_calloc(total, 1U);
    if (!tables || !output) {
        xx_mem_free(tables);
        xx_mem_free(output);
        return false;
    }
    xx_paperport_build_tables(tables);
    canvas.data = output + XX_PAPERPORT_BMP_HEADER_SIZE;
    canvas.size = (int64_t)image_size;
    canvas.stride = geometry.stride;
    ok = xx_paperport_paint(object, (int64_t)object_size, &geometry, &canvas, tables, pd);
    xx_mem_free(tables);
    if (!ok) {
        xx_mem_free(output);
        return false;
    }

    /* The canvas is top-down, a BMP is bottom-up: swap the rows in place. */
    for (y = 0; y < geometry.height / 2; ++y) {
        uint8_t *upper = canvas.data + (size_t)y * (size_t)geometry.stride;
        uint8_t *lower = canvas.data + (size_t)(geometry.height - 1 - y) * (size_t)geometry.stride;
        int32_t at;

        if (pd && (y & 0x3ff) == 0 && xx_pd_is_stopped(pd)) {
            xx_mem_free(output);
            return false;
        }

        for (at = 0; at < geometry.stride; ++at) {
            const uint8_t keep = upper[at];
            upper[at] = lower[at];
            lower[at] = keep;
        }
    }

    /* BITMAPFILEHEADER, BITMAPINFOHEADER, then white and black. */
    output[0] = 'B';
    output[1] = 'M';
    (void)xx_data_set_u32(output, total, 2, (uint32_t)total, false);
    (void)xx_data_set_u32(output, total, 10, XX_PAPERPORT_BMP_HEADER_SIZE, false);
    (void)xx_data_set_u32(output, total, 14, 40U, false);
    (void)xx_data_set_u32(output, total, 18, (uint32_t)geometry.width, false);
    (void)xx_data_set_u32(output, total, 22, (uint32_t)geometry.height, false);
    (void)xx_data_set_u16(output, total, 26, 1U, false);
    (void)xx_data_set_u16(output, total, 28, (uint16_t)geometry.bits_per_pixel, false);
    (void)xx_data_set_u32(output, total, 34, (uint32_t)image_size, false);
    (void)xx_data_set_u32(output, total, 46, 2U, false);
    (void)xx_data_set_u32(output, total, 50, 2U, false);
    (void)xx_data_set_u32(output, total, 54, 0x00ffffffU, false);
    (void)xx_data_set_u32(output, total, 58, 0x00000000U, false);

    *out = output;
    *out_size = total;
    return true;
}

/* --------------------------------------------------------------- parse -- */

static xx_paperport_stream *xx_paperport_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_paperport_stream *stream = NULL;
    uint8_t head[XX_PAPERPORT_FILE_HEADER_SIZE];
    uint8_t prefix[XX_PAPERPORT_ROOT_PREFIX_SIZE];
    uint8_t entry[XX_PAPERPORT_ROOT_ENTRY_SIZE];
    uint8_t item[XX_PAPERPORT_ITEM_RECORD_SIZE];
    uint8_t object_head[XX_PAPERPORT_OBJECT_HEADER_SIZE];
    uint8_t tile_head[XX_PAPERPORT_TILE_HEADER_SIZE];
    int64_t total;
    int64_t span;
    int64_t root_offset;
    int64_t root_size = 0;
    int64_t root_base;
    int64_t cursor;
    /* The tile check of the last 1-bpp page, reused when the next page has the
     * same object (the verdict depends only on the object's bytes). */
    int64_t checked_offset = -1;
    int64_t checked_size = -1;
    bool checked_rendered = false;
    xx_paperport_work work;
    uint32_t root_type = 0U;
    uint32_t count;
    uint32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_PAPERPORT_FILE_HEADER_SIZE + XX_PAPERPORT_CHUNK_HEADER_SIZE) {
        return NULL;
    }
    /* Tile checks: one per distinct ten-byte directory entry the file can
     * hold, plus one per page.  Window bytes: twice the file, plus 1 MiB. */
    work.tiles = span / XX_PAPERPORT_TILE_DIR_SIZE + (int64_t)XX_PAPERPORT_MAX_PAGES;
    work.bytes = span > (INT64_MAX - 1048576) / 2 ? INT64_MAX : span * 2 + 1048576;
    if (!xx_paperport_read_at(self, self->base_address, head, sizeof(head))) {
        return NULL;
    }
    if (head[0] != 'V' || head[1] != 'i' || head[2] != 'G' || (head[3] != 'C' && head[3] != 'D' && head[3] != 'E' && head[3] != 'F') || head[5] != 0x1aU) {
        return NULL;
    }

    root_offset = (int64_t)(int32_t)xx_data_get_u32(head + XX_PAPERPORT_ROOT_POINTER_OFFSET, 4, 0, false);
    if (!xx_paperport_chunk(self, span, root_offset, &root_size, &root_type) || root_type != XX_PAPERPORT_CHUNK_ROOT || root_size < XX_PAPERPORT_MIN_ROOT_PAYLOAD) {
        return NULL;
    }
    root_base = root_offset + XX_PAPERPORT_CHUNK_HEADER_SIZE;
    if (root_base > span || span - root_base < XX_PAPERPORT_ROOT_PREFIX_SIZE) {
        return NULL;
    }
    if (!xx_paperport_read_at(self, self->base_address + root_base, prefix, sizeof(prefix))) {
        return NULL;
    }
    /* The page count is stored twice; the two copies must agree.  That is
     * what makes a six-byte signature safe to detect on. */
    count = xx_data_get_u16(prefix, 2, 0, false);
    if (count < 1U || count > XX_PAPERPORT_MAX_PAGES || xx_data_get_u16(prefix + 10, 2, 0, false) != count) {
        return NULL;
    }

    stream = (xx_paperport_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    cursor = root_base + XX_PAPERPORT_ROOT_PREFIX_SIZE;
    for (index = 0U; index < count; ++index) {
        xx_paperport_member member;
        int64_t item_offset;
        int64_t item_size = 0;
        int64_t item_base;
        int64_t image_offset;
        int64_t image_size = 0;
        int64_t object_offset;
        uint32_t item_type = 0U;
        uint32_t image_type = 0U;
        xx_paperport_geometry geometry;
        bool rendered;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (cursor > span || span - cursor < XX_PAPERPORT_ROOT_ENTRY_SIZE) {
            goto fail;
        }
        if (!xx_paperport_read_at(self, self->base_address + cursor, entry, sizeof(entry))) {
            goto fail;
        }
        cursor += XX_PAPERPORT_ROOT_ENTRY_SIZE;

        item_offset = (int64_t)(int32_t)xx_data_get_u32(entry + 4, 4, 0, false);
        if (!xx_paperport_chunk(self, span, item_offset, &item_size, &item_type) || item_type != XX_PAPERPORT_CHUNK_ITEM) {
            goto fail;
        }
        item_base = item_offset + XX_PAPERPORT_CHUNK_HEADER_SIZE;
        if (item_base > span || span - item_base < XX_PAPERPORT_ITEM_RECORD_SIZE) {
            goto fail;
        }
        if (!xx_paperport_read_at(self, self->base_address + item_base, item, sizeof(item))) {
            goto fail;
        }

        image_offset = (int64_t)(int32_t)xx_data_get_u32(item + 34, 4, 0, false);
        if (!xx_paperport_chunk(self, span, image_offset, &image_size, &image_type) || image_type != XX_PAPERPORT_CHUNK_IMAGE ||
            image_size < XX_PAPERPORT_OBJECT_HEADER_SIZE) {
            goto fail;
        }
        object_offset = image_offset + XX_PAPERPORT_CHUNK_HEADER_SIZE;
        /* The object payload is bounded against the real file before it is
         * recorded. */
        if (object_offset > span || image_size > span - object_offset) {
            goto fail;
        }

        /* A 1-bpp page whose object header, tile header, tile directory and
         * record heads hold up is published as the rendered BMP; anything
         * else stays the raw object.  Everything is bounded against the
         * object. */
        rendered = false;
        xx_mem_zero(&geometry, sizeof(geometry));
        if (!xx_paperport_read_at(self, self->base_address + object_offset, object_head, sizeof(object_head))) {
            goto fail;
        }
        if (xx_paperport_object_geometry(object_head, &geometry) && geometry.bits_per_pixel == 1 &&
            (int64_t)geometry.tile_header_offset <= image_size - XX_PAPERPORT_TILE_HEADER_SIZE) {
            if (!xx_paperport_read_at(self, self->base_address + object_offset + geometry.tile_header_offset, tile_head, sizeof(tile_head))) {
                goto fail;
            }
            if (xx_paperport_tile_geometry(tile_head, &geometry)) {
                if (object_offset == checked_offset && image_size == checked_size) {
                    rendered = checked_rendered;
                } else {
                    rendered = xx_paperport_tiles_hold(self, object_offset, image_size, tile_head, &geometry, &work, pd);
                    /* A stop inside the check is not a raw page. */
                    if (pd && xx_pd_is_stopped(pd)) goto fail;
                    checked_offset = object_offset;
                    checked_size = image_size;
                    checked_rendered = rendered;
                }
            }
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_paperport_page_name(index + 1U, rendered);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + image_offset;
        member.header_size = XX_PAPERPORT_CHUNK_HEADER_SIZE;
        member.data_offset = self->base_address + object_offset;
        member.packed_size = image_size;
        member.unpacked_size = rendered ? (uint64_t)geometry.output_size : (uint64_t)image_size;
        member.method = rendered ? XX_PAPERPORT_METHOD_TILES : XX_PAPERPORT_METHOD_STORE;
        if (!xx_paperport_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
    }

    if (stream->count == 0U) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_paperport_stream_free(stream);
    return NULL;
}

/* A caller's memory limit, when one is set, covers everything a decode holds
 * at once: the object, and for a rendered page the BMP, the code tables and
 * the line buffer.  Without a limit the canvas ceiling above applies. */
static bool xx_paperport_within_budget(const xx_paperport_member *member)
{
    uint64_t charge = (uint64_t)member->packed_size;

    if (!member->has_memory_limit) return true;
    if (member->method == XX_PAPERPORT_METHOD_TILES) {
        if (member->unpacked_size > UINT64_MAX - charge - sizeof(xx_paperport_tables) - XX_PAPERPORT_LINE_BUFFER_BYTES) return false;
        charge += member->unpacked_size + sizeof(xx_paperport_tables) + XX_PAPERPORT_LINE_BUFFER_BYTES;
    }
    return charge <= member->memory_limit;
}

/* The image object is read whole with a bounded read; its length comes from
 * offsets parse already proved lie inside the file.  A raw member is that
 * object verbatim, a rendered member is the BMP painted from its tiles. */
static bool xx_paperport_decode(Abstractformat *self, const xx_paperport_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    {
        uint8_t *output;
        bool ok;

        *out = NULL;
        *out_size = 0U;
        if (!self || !member || member->packed_size < 0) return false;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (member->packed_size == 0) return member->method == XX_PAPERPORT_METHOD_STORE;
        if ((uint64_t)member->packed_size > (uint64_t)SIZE_MAX) return false;
        if (!xx_paperport_within_budget(member)) return false;
        output = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
        if (!output) return false;
        if (!xx_paperport_read_at(self, member->data_offset, output, (size_t)member->packed_size)) {
            {
                xx_mem_free(output);
                return false;
            }
        }
        if (member->method != XX_PAPERPORT_METHOD_TILES) {
            *out = output;
            *out_size = (size_t)member->packed_size;
            return true;
        }
        ok = xx_paperport_render(output, (size_t)member->packed_size, member->unpacked_size, out, out_size, pd);
        xx_mem_free(output);
        return ok;
    }
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_paperport_init(xx_paperport *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_PAPERPORT_FILE_TYPE,
    "application/x-paperport", "max", xx_paperport, archive->format.destroy = xx_paperport_vtable_destroy;)

xx_paperport *xx_paperport_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_paperport, archive, xx_paperport_init, device, base_address)

void xx_paperport_destroy(xx_paperport *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_paperport_free(xx_paperport *archive)
{
    if (!archive) return;
    xx_paperport_destroy(archive);
    xx_mem_free(archive);
}

static void xx_paperport_vtable_destroy(Abstractformat *self)
{
    xx_paperport_destroy((xx_paperport *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_paperport_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_paperport_stream, xx_paperport_parse, xx_paperport_stream_free)
}

bool xx_paperport_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_paperport, xx_paperport_stream, xx_paperport_parse, xx_paperport_stream_free)
}

int64_t xx_paperport_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_paperport_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_paperport *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_paperport_set_record(xx_archive_record *record, const xx_paperport_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->packed_size,
        member->unpacked_size,
        member->method,
        0U, member->crc32, member->is_folder, member->has_crc
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_CRC);
}

xx_archive_record_state *xx_paperport_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_paperport_stream, xx_paperport_parse, xx_paperport_stream_free, xx_paperport_set_record)
}

const xx_archive_record *xx_paperport_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_paperport_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_paperport_stream, xx_paperport_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_paperport_unpack, xx_paperport_stream, xx_paperport_member, xx_paperport_decode, xx_paperport_path_safe)
bool xx_paperport_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    /* The memory limit of this operation (the options of the record state),
     * else the format's, travels with the member the decoder is handed. */
    if (self && state && state->format == self && state->has_record) {
        xx_paperport_stream *stream = (xx_paperport_stream *)state->internal_state;

        if (stream && stream->index < stream->count) {
            const xx_var *limit = xx_format_resolve_extra_parameter(self, &state->options, XX_META_ID_OPT_MEMORY_LIMIT);
            xx_paperport_member *member = &stream->items[stream->index];

            member->has_memory_limit = limit != NULL;
            member->memory_limit = limit ? xx_var_get_u64(limit) : 0U;
        }
    }
    return xx_archive_unpack_decoded_legacy(self, state, &xx_paperport_unpack_ops, pd);
}

void xx_paperport_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
