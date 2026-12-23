/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Wise Installation System installers (Wise16 NE and Wise32 PE stubs).
 * xx_wise_installation_system.h has the overview.
 *
 * Locating the payload.  The stub is recognised by the NUL-delimited
 * "WiseMain" import name inside its image; the image end (PE: furthest
 * section raw data; NE: segments with their relocations, resources and
 * the non-resident name table) is where the Wise header starts.  Header
 * sizes measured on the corpus, relative to the image end:
 *
 *   0x1E  NE images ending at 0x3C20/0x3E10/0x3E50 (oldest Wise16)
 *   0x22  NE 0x3C30, PK mode
 *   0x40  NE 0x3660, PK mode
 *   0x51  NE 0x3780..0x37D0, PE 0x3000/0x6E00
 *   0x5C + byte[0x5B]  NE 0x3BD0, PE 0x3800/0x3A00: a length-prefixed block
 *         of dialog font strings ("MS Sans Serif") closes the header
 *
 * Those offsets are tried first; a bounded scan of the next 16 KiB covers
 * any other revision.  A native chain is accepted only when its first
 * raw-DEFLATE stream is followed by the CRC-32 of what it decodes to; a PK
 * chain only when its local headers run back to back into a central
 * directory whose entries all point at them (absolute offsets) and whose
 * end record is consistent.
 *
 * The walk itself (CRC after each stream, up to three zero bytes before
 * it, the unindexed first member of the PK mode) follows XArchive's
 * installers/xwisesfxarchive.cpp (MIT, hors); the header table, the NE
 * image end and the recovery of names from the script are written here
 * from the layouts measured on the corpus.
 *
 * Names.  The script (the first or second member) holds, for every
 * installed file, a record with its (start, end) byte range relative to
 * the first installed stream - the range covers the stream and its CRC -
 * followed at a version-dependent distance (40 bytes in Wise32, 16 in the
 * oldest Wise16) by the destination path "%VAR%\\dir\\file".  The base is
 * found by voting over every (start, end) pair whose length equals some
 * member's length; the distance to the path by voting over the matched
 * records.  "%MAINDIR%\\a\\b.txt" becomes "MAINDIR/a/b.txt"; a path that
 * would escape the output directory is not used.  A Wise patch stream
 * (0x01, then the record's DOS date and time) gets ".Patch" appended, as
 * E_WISE does.  Members without a record are named "WiseColors.dib",
 * "WiseScript.bin" or "entry_<index>.<ext>"; PK-mode members keep their
 * local-header names.
 *
 * Damage.  A stream that does not decode, or whose CRC-32 does not match,
 * stays in the list as a member that cannot be extracted, and the walk goes
 * on behind it.  Three things tell where (in every intact installer of the
 * corpus they agree with the walk):
 *
 *   - the Wise header: the sizes of the installer's own streams in chain
 *     order and, in the 0x51 and 0x5C forms (+0x4D), the file size, which
 *     is where the chain ends;
 *   - the script: +5 holds the size of all installed streams (so the base
 *     of its offsets is the chain end less that), and every file record
 *     the exact range of its stream;
 *   - the decoder: a changed literal or CRC leaves the framing intact.
 *
 * Whatever those do not describe is found by a bounded search for a stream
 * followed by its own CRC-32.  If nothing is found before the chain end,
 * one last record stands for the rest.  Data behind a known chain end (a
 * signature, appended files, padding) is never looked at.  When nothing
 * gives the end, a damaged stream there counts only with evidence (an
 * earlier gap, one of the header's own streams, or enough data decoded),
 * else only if two streams with their CRC follow in a row.
 */

#include "../../xx_archive_reader_templates.h"
#include "../../xx_extract_names.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/global/xx_global.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/installer/wise_installation_system/xx_wise_installation_system.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "../../../algo/deflate/xx_deflate_internal.h"

#include <limits.h>
#include "xxfclib/data/xx_data.h"

/* Registration placeholder: picks up the real file type as soon as the
 * enumerator is registered in xxfc_defs.h. */
#ifdef WISE_INSTALLATION_SYSTEM
#define XX_WISE_INSTALLATION_SYSTEM_FILE_TYPE XX_FILE_TYPE_WISE_INSTALLATION_SYSTEM
#else
#define XX_WISE_INSTALLATION_SYSTEM_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define WISE_DOS_HEADER 64U
#define WISE_MIN_FILE 0x400
/* The stub images measured end at 0x3000..0x6E00, or at 0x5C000 when the
 * author put large icons into .rsrc; anything past this is not a Wise
 * stub (the WiseMain marker is still searched over the whole image). */
#define WISE_MAX_IMAGE 0x200000
#define WISE_MAX_SECTIONS 96U
#define WISE_MAX_SEGMENTS 1024U
#define WISE_SCAN 0x4000U
#define WISE_HEAD (WISE_SCAN + 0x1000U)
/* The first member is the colour DIB or the script: the corpus peaks at
 * 16824 bytes.  Candidates are decoded up to WISE_FIRST_QUICK, and at most
 * WISE_MAX_BIG_ATTEMPTS of them again up to WISE_FIRST_RAW_MAX. */
#define WISE_FIRST_QUICK (64U * 1024U)
#define WISE_FIRST_RAW_MAX (1024U * 1024U)
#define WISE_MAX_ATTEMPTS 64U
#define WISE_MAX_BIG_ATTEMPTS 4U
/* Input a first-member decode may consume: its output limit plus a
 * quarter (stored blocks, Huffman tables) and some slack.  Without it a
 * stream of empty non-final blocks would be read to the end of the file on
 * every attempt. */
#define WISE_FIRST_INPUT(limit) ((int64_t)(limit) + (int64_t)(limit) / 4 + 4096)
/* PK candidates per locate: walks tried, local headers and central
 * directory bytes read over all of them.  A crafted overlay of back-to-back
 * empty local headers offers a candidate every 30 bytes, each of which
 * would otherwise walk the whole chain again. */
#define WISE_PLAUSIBLE_INPUT 1024U
#define WISE_MAX_PK_WALKS 4U
#define WISE_PK_HEADER_BUDGET (WISE_MAX_MEMBERS + 4096U)
#define WISE_PK_CD_BUDGET (16 * 1024 * 1024)
/* Directory copies compared for headers that reach over other entries. */
#define WISE_PK_COMPARE_BUDGET (16U * WISE_MAX_MEMBERS)
/* Members wise_pk_mend may decode to overrule a directory that disagrees. */
#define WISE_PK_VERIFY_BUDGET 4U
#define WISE_PK_VERIFY_MAX (16U * 1024U * 1024U)
/* Sizes in the script and in the local headers are u32. */
#define WISE_MEMBER_RAW_MAX UINT64_C(0xFFFFFFFF)
/* Decoded bytes the walk may spend per file byte (DEFLATE itself stops at
 * about 1032).  An installer of zero-filled database volumes measured 205:1
 * over the whole file (two 250 MiB members in 2.6 MB). */
#define WISE_WALK_RATIO 256U
#define WISE_WALK_EXTRA (UINT64_C(64) * 1024U * 1024U)
#define WISE_MAX_MEMBERS 65536U
#define WISE_SCRIPT_MAX (4U * 1024U * 1024U)
#define WISE_SCRIPT_CANDIDATES 3U
#define WISE_MAX_MATCHES 262144U
#define WISE_VOTE_SLOTS 4096U
/* Voting work: members sharing one span that a single (start, end) pair
 * may vote for, and pair/member checks per script in total.  Real scripts
 * need a few thousand checks; a crafted one (thousands of identical
 * members, a script full of pairs of that span) would need billions. */
#define WISE_VOTE_SAME_SPAN 64U
#define WISE_VOTE_WORK (8U * 1024U * 1024U)
#define WISE_NAME_DISTANCE_MIN 8U
#define WISE_NAME_DISTANCE_MAX 64U
#define WISE_PATH_MAX 260U
#define WISE_RENAME_PASSES 3U
/* Duplicate check: distinct names compared one by one within a run of
 * equal hashes before the run is sorted by name instead. */
#define WISE_DEDUPE_REPS 16U
#define WISE_DEDUPE_DROPPED 0xFFU
#define WISE_EOCD_SCAN (65535 + 22)
/* Largest stub image in front of a carved installer whose ZIP offsets still count from the stub. */
#define WISE_PK_MAX_SHIFT 0x40000
#define WISE_CD_MAX (16 * 1024 * 1024)
#define WISE_PEEK 4096U
/* Wise header fields, relative to the image end. */
#define WISE_LAYOUT_HEAD 0x5CU
#define WISE_LAYOUT_SPANS 12U
#define WISE_LAYOUT_END 0x4DU
/* The script: u32 size of all installed streams; the distance from a file
 * record's range to its path in Wise32 and behind the 0x1E header. */
#define WISE_SCRIPT_INSTALLED 5U
#define WISE_PATH_FAR 40U
#define WISE_PATH_NEAR 16U
#define WISE_MAX_EXTENTS 131072U
/* Looking for the stream behind a damaged one: bytes read and decoded
 * (taken from the walk's budget as well), start positions tested, and the
 * charge for one attempt. */
#define WISE_SEARCH_RATIO 16U
#define WISE_SEARCH_EXTRA (UINT64_C(32) * 1024U * 1024U)
#define WISE_SEARCH_POSITIONS (32U * 1024U * 1024U)
#define WISE_ATTEMPT_COST 4096U
#define WISE_PROBE_SYMBOLS 64U
#define WISE_PROBE_BYTES 288
/* Without a word from the header or the script, a stream that decodes to
 * this much but misses its CRC, gives this much before it breaks, or runs
 * this far into the end of the file, is no accident of data behind the
 * chain. */
#define WISE_EVIDENCE_RAW 64U
#define WISE_EVIDENCE_BROKEN 1024U
#define WISE_EVIDENCE_CUT 1024
/* The first volume of a floppy set (two in the corpus: 0x1E header, whole
 * sectors, a few KiB less than a disk holds, and by the script's record the
 * last stream goes on behind the end of the file) is listed without a
 * record for the part on the next volume.  0 adds that record, so that
 * extracting such a volume alone reports a failure. */
#define WISE_OPEN_VOLUME_QUIET 0
#define WISE_SECTOR 512
#define WISE_VOLUME_SLACK (32 * 1024)

typedef struct wise_member_s {
    char *name;            /* UTF-8, '/' separated */
    uint16_t name_size;    /* PK mode: length of the stored name */
    int64_t header_offset; /* relative to base */
    int64_t header_size;
    int64_t data_offset; /* relative to base */
    int64_t packed_size; /* DEFLATE (or stored) bytes */
    int64_t span;        /* data_offset to the next member */
    uint64_t raw_size;
    uint32_t crc32;
    uint16_t method; /* 0 stored, 8 deflate */
    uint16_t dos_time;
    uint16_t dos_date;
    bool has_time;
    bool extractable;
    uint8_t head[8]; /* first decoded bytes, for naming */
    uint8_t head_size;
} wise_member;

typedef struct wise_table_s {
    unsigned refs;
    wise_member *items;
    size_t count;
    size_t capacity;
    int64_t overlay;
    int64_t payload;
    int64_t chain_end;
    uint64_t named;
    bool is_ne;
    bool pk_mode;
    bool truncated;
    bool budget_stop; /* the last record is the unwalked rest of the chain */
    bool damaged;          /* a native stream is a record that cannot be extracted */
    bool dib_first;        /* the Wise header puts the colour DIB before the script */
    int64_t script_offset; /* where the header (or the vote) has the script, -1 unknown */
} wise_table;

typedef struct wise_cursor_s {
    wise_table *table;
    size_t index;
} wise_cursor;

typedef struct wise_found_s {
    int64_t total;   /* bytes from base to the end of the device */
    int64_t overlay; /* image end, relative */
    int64_t first;   /* first member (stream or local header), relative */
    bool is_ne;
    bool pk_mode;
} wise_found;

typedef struct wise_inflated_s {
    int64_t consumed;
    uint64_t raw_size;
    uint32_t crc32;
    uint8_t head[8];
    uint8_t head_size;
    bool over_limit; /* the output limit stopped the decode */
    bool cut;        /* the input ended before the stream did */
} wise_inflated;

typedef struct wise_sink_s {
    xx_io_device device;
    xx_io_device *target;
    uint64_t written;
    uint64_t limit;
    uint32_t crc32;
    uint8_t head[8];
    uint8_t head_size;
    bool failed;
    bool over_limit;
} wise_sink;

typedef struct wise_effort_s {
    unsigned attempts;     /* first-member decodes tried */
    unsigned big_attempts; /* of those, retried at the full limit */
    unsigned pk_walks;     /* PK chains walked */
    uint32_t pk_headers;   /* local headers read over all PK walks */
    uint32_t pk_prewalk;   /* of those, read to find a directory behind the chain */
    int64_t pk_cd_bytes;   /* central directory bytes read over all walks */
} wise_effort;

typedef struct wise_window_s {
    xx_io_device *device;
    int64_t base;
    int64_t limit; /* relative end of the data */
    uint8_t *buffer;
    size_t capacity;
    int64_t start; /* relative */
    size_t size;
} wise_window;

/* What the Wise header says about the chain. */
typedef struct wise_layout_s {
    int64_t spans[WISE_LAYOUT_SPANS]; /* the installer's own streams with their CRC; unused fields may hold anything */
    size_t count;
    size_t script; /* index of the script in spans and in the chain */
    int64_t end;   /* size of the file as built, 0 when the header has no such field */
    size_t path;   /* distance of the paths in the script, 0 unknown */
    bool exact;    /* the first stream is where this form puts it (0x5C: by +0x5B) */
} wise_layout;

/* A (start, end) range of the script, relative to the first installed
 * stream: the stream and its CRC. */
typedef struct wise_extent_s {
    int64_t start;
    int64_t end;
    uint32_t raw_size;
    bool path; /* a whole file record: size and destination path in place */
} wise_extent;

/* One native walk.  Everything from mapped on is filled at the first
 * damaged stream (and again later if that came too early to tell). */
typedef struct wise_walk_s {
    wise_window window;
    uint64_t budget;      /* bytes the walk may decode */
    uint64_t decoded;     /* bytes decoded so far */
    uint64_t search_left; /* of the budget, what looking for streams may still use */
    uint32_t scan_left;   /* start positions it may still test */
    bool mapped;
    size_t mapped_count; /* members read by then */
    bool gaps; /* a damaged stream is in the list already */
    wise_layout layout;
    int64_t leading[4]; /* starts of the installer's first streams */
    size_t leading_count;
    int64_t install;      /* where the script's offsets count from, -1 unknown */
    int64_t end;          /* where the chain ends, 0 unknown */
    bool end_proved;      /* by the file size, a stream there or the script */
    bool end_met;         /* a record ends there by its own size or the decoder */
    wise_extent *extents; /* by (start, path first, end) */
    size_t extent_count;
    size_t extent_capacity;
    size_t path_from; /* no file record between the walk and this range */
} wise_walk;

/* Where the walk goes on behind a damaged stream. */
typedef struct wise_gap_s {
    int64_t next;      /* 0: the chain has ended */
    int64_t span;      /* size the script gives a stream cut off by the end of the file, else 0 */
    uint64_t raw_size; /* decoded size, 0 unknown */
    bool rest;         /* no stream follows: this is the unread rest */
} wise_gap;

/* ---------------------------------------------------------------------- */
/* Small helpers                                                           */

static bool wise_range(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

static bool wise_read_at(xx_io_device *device, int64_t offset, void *buffer, size_t size)
{
    size_t done = 0U;
    const size_t io_capacity = xx_get_file_buffer_size();
    if (!device || offset < 0 || (size != 0U && !buffer)) return false;
    if (size == 0U) return true;
    if (xx_io_seek64(device, offset, SEEK_SET) != 0) return false;
    while (done < size) {
        size_t request = size - done;
        if (request > io_capacity) request = io_capacity;
        ssize_t got = xx_io_read(device, (uint8_t *)buffer + done, request);
        if (got <= 0) return false;
        done += (size_t)got;
    }
    return true;
}

/* ---------------------------------------------------------------------- */
/* Inflate through the library's RFC 1951 engine, keeping the exact number */
/* of source bytes consumed (the CRC follows the last one).                */

static ssize_t wise_sink_write(xx_io_device *device, const void *data, size_t size)
{
    wise_sink *sink = device ? (wise_sink *)device->priv : NULL;
    size_t copied = 0U;
    if (!sink || sink->failed || (size != 0U && !data)) {
        if (sink) sink->failed = true;
        return -1;
    }
    if ((uint64_t)size > sink->limit - sink->written) {
        sink->failed = true;
        sink->over_limit = true;
        return -1;
    }
    if (sink->target && size != 0U && xx_io_write(sink->target, data, size) != (ssize_t)size) {
        sink->failed = true;
        return -1;
    }
    while (sink->head_size < sizeof(sink->head) && copied < size) sink->head[sink->head_size++] = ((const uint8_t *)data)[copied++];
    sink->crc32 = xx_crc32_calc(sink->crc32, data, size);
    sink->written += (uint64_t)size;
    return (ssize_t)size;
}

static int64_t wise_sink_size(xx_io_device *device)
{
    const wise_sink *sink = device ? (const wise_sink *)device->priv : NULL;
    return sink && sink->written <= (uint64_t)INT64_MAX ? (int64_t)sink->written : -1;
}

static void wise_sink_init(wise_sink *sink, xx_io_device *target, uint64_t limit)
{
    xx_mem_zero(sink, sizeof(*sink));
    sink->target = target;
    sink->limit = limit;
    sink->device.write = wise_sink_write;
    sink->device.total_size = wise_sink_size;
    sink->device.get_total_size = wise_sink_size;
    sink->device.size = wise_sink_size;
    sink->device.priv = sink;
}

static void wise_sink_result(const wise_sink *sink, int64_t consumed, wise_inflated *result)
{
    result->consumed = consumed;
    result->raw_size = sink->written;
    result->crc32 = sink->crc32;
    xx_rt_memcpy(result->head, sink->head, sizeof(result->head));
    result->head_size = sink->head_size;
}

/* Inflates from memory.  *exhausted is set when the decoder asked for
 * bytes past @p size: the outcome is then only final if nothing follows
 * the buffer in the file.  A failed decode still reports the input it read
 * and the output it delivered. */
static bool wise_inflate_memory(const uint8_t *data, size_t size, xx_io_device *target, uint64_t limit, wise_inflated *result, bool *exhausted, xx_pd_struct *pd)
{
    xx_bit_reader reader;
    wise_sink sink;
    uint64_t bits;
    bool ok;
    *exhausted = false;
    xx_mem_zero(result, sizeof(*result));
    if (!data || size == 0U || size > (size_t)INT64_MAX / 8U || !xx_br_init(&reader, NULL, data, size, (int64_t)size)) return false;
    wise_sink_init(&sink, target, limit);
    ok = xx_deflate_decompress_stream(&reader, &sink.device, NULL, 0U, NULL, false, pd);
    *exhausted = reader.eof;
    if (reader.bit_count < 0 || reader.mem_pos > size || (uint64_t)reader.bit_count > (uint64_t)reader.mem_pos * 8U) ok = false;
    if (ok) {
        bits = (uint64_t)reader.mem_pos * 8U - (uint64_t)reader.bit_count;
        if (bits == 0U || (bits + 7U) / 8U > (uint64_t)size) ok = false;
        else wise_sink_result(&sink, (int64_t)((bits + 7U) / 8U), result);
    }
    if (sink.failed) ok = false;
    if (!ok) wise_sink_result(&sink, (int64_t)(reader.mem_pos < size ? reader.mem_pos : size), result);
    result->over_limit = sink.over_limit;
    result->cut = !ok && !sink.failed && reader.eof;
    xx_br_free(&reader);
    return ok;
}

static bool wise_inflate_device(xx_io_device *device, int64_t offset, int64_t available, xx_io_device *target, uint64_t limit, wise_inflated *result, xx_pd_struct *pd)
{
    xx_bit_reader reader;
    wise_sink sink;
    uint64_t loaded, unread;
    bool ok;
    xx_mem_zero(result, sizeof(*result));
    if (!device || offset < 0 || available <= 0 || xx_io_seek64(device, offset, SEEK_SET) != 0 || !xx_br_init(&reader, device, NULL, 0U, available)) return false;
    wise_sink_init(&sink, target, limit);
    ok = xx_deflate_decompress_stream(&reader, &sink.device, NULL, 0U, NULL, false, pd);
    if (reader.remaining_input < 0 || reader.remaining_input > available || reader.buffer_pos > reader.buffer_len || reader.bit_count < 0) {
        ok = false;
    } else if (ok) {
        loaded = (uint64_t)(available - reader.remaining_input);
        unread = (uint64_t)(reader.buffer_len - reader.buffer_pos) + (uint64_t)(reader.bit_count / 8);
        if (sink.failed || unread >= loaded || loaded - unread > (uint64_t)available) ok = false;
        else wise_sink_result(&sink, (int64_t)(loaded - unread), result);
    }
    if (!ok) wise_sink_result(&sink, reader.remaining_input >= 0 && reader.remaining_input <= available ? available - reader.remaining_input : available, result);
    result->over_limit = sink.over_limit;
    result->cut = !ok && !sink.failed && reader.eof;
    xx_br_free(&reader);
    return ok;
}

/* Up to eight decoded bytes of the stream at @p data, from memory: true
 * when the stream is well formed that far (or ends earlier, intact). */
static bool wise_quick_peek(const uint8_t *data, size_t size, uint8_t *out, size_t *produced)
{
    /* Room for one more longest match behind the 8 bytes: a match that
     * crosses the end of a too small buffer is not delivered at all, and a
     * script opening with a run of zeros then looked like no stream. */
    uint8_t buffer[8U + 258U];
    xx_bit_reader reader;
    size_t written = 0U;
    bool ok;
    *produced = 0U;
    if (!data || size == 0U || !xx_br_init(&reader, NULL, data, size, (int64_t)size)) return false;
    ok = xx_deflate_decompress_stream(&reader, NULL, buffer, sizeof(buffer), &written, false, NULL);
    xx_br_free(&reader);
    if (written > sizeof(buffer)) written = sizeof(buffer);
    xx_rt_memcpy(out, buffer, written < 8U ? written : 8U);
    *produced = written < 8U ? written : 8U;
    return ok || written >= 8U;
}

static bool wise_window_load(wise_window *window, int64_t position)
{
    int64_t left = window->limit - position;
    size_t want;
    if (position < 0 || left <= 0) return false;
    want = left < (int64_t)window->capacity ? (size_t)left : window->capacity;
    if (!wise_read_at(window->device, window->base + position, window->buffer, want)) {
        window->size = 0U;
        return false;
    }
    window->start = position;
    window->size = want;
    return true;
}

/* Inflates the stream at @p position (output measured, not kept) from the
 * window, reloading it when the stream starts outside or too close to its
 * end, and falling back to a streaming decode for a stream longer than
 * the window. */
static bool wise_window_inflate(wise_window *window, int64_t position, int64_t input_cap, uint64_t limit, wise_inflated *result, xx_pd_struct *pd)
{
    int64_t window_end = window->start + (int64_t)window->size;
    int64_t end = window->limit;
    size_t slack = window->capacity / 8U;
    size_t offset, available;
    bool exhausted = false;
    bool ok;
    xx_mem_zero(result, sizeof(*result));
    if (position < 0 || position >= window->limit || input_cap <= 0) return false;
    if (input_cap < end - position) end = position + input_cap;
    if (window->size == 0U || position < window->start || position >= window_end || (window_end - position < (int64_t)slack && window_end < window->limit)) {
        if (!wise_window_load(window, position)) return false;
        window_end = window->start + (int64_t)window->size;
    }
    offset = (size_t)(position - window->start);
    available = window->size - offset;
    if (window_end > end) available = (size_t)(end - position);
    ok = wise_inflate_memory(window->buffer + offset, available, NULL, limit, result, &exhausted, pd);
    if (!exhausted || position + (int64_t)available >= end) return ok;
    return wise_inflate_device(window->device, window->base + position, end - position, NULL, limit, result, pd);
}

/* The CRC-32 after a stream, possibly behind up to three zero bytes.
 * Returns the padding, or -1. */
static int wise_find_crc(xx_io_device *device, int64_t base, int64_t limit, int64_t at, uint32_t crc32, const wise_window *window)
{
    uint8_t bytes[7];
    size_t available;
    size_t pad;
    if (at < 0 || at > limit || limit - at < 4) return -1;
    available = limit - at < 7 ? (size_t)(limit - at) : 7U;
    if (window && window->buffer && at >= window->start && at - window->start <= (int64_t)window->size && (size_t)(at - window->start) + available <= window->size) {
        xx_rt_memcpy(bytes, window->buffer + (size_t)(at - window->start), available);
    } else if (!wise_read_at(device, base + at, bytes, available)) {
        return -1;
    }
    for (pad = 0U; pad <= 3U && pad + 4U <= available; ++pad) {
        if (pad > 0U && bytes[pad - 1U] != 0U) break;
        if (xx_data_get_u32(bytes + pad, 4, 0, false) == crc32) return (int)pad;
    }
    return -1;
}

/* ---------------------------------------------------------------------- */
/* The stub                                                                */

static bool wise_pe_image_end(xx_io_device *device, int64_t base, int64_t total, int64_t nt, int64_t *end)
{
    uint8_t header[24];
    uint8_t optional[64];
    uint8_t *sections;
    uint16_t count, optional_size, magic;
    int64_t table, image_end;
    uint16_t index;
    if (!wise_range(total, nt, 24 + 64) || !wise_read_at(device, base + nt, header, sizeof(header)) || !wise_read_at(device, base + nt + 24, optional, sizeof(optional)))
        return false;
    count = xx_data_get_u16(header + 6U, 2, 0, false);
    optional_size = xx_data_get_u16(header + 20U, 2, 0, false);
    magic = xx_data_get_u16(optional, 2, 0, false);
    if (count == 0U || count > WISE_MAX_SECTIONS || optional_size < 64U || (magic != 0x010BU && magic != 0x020BU)) return false;
    image_end = (int64_t)xx_data_get_u32(optional + 60U, 4, 0, false); /* SizeOfHeaders */
    table = nt + 24 + optional_size;
    if (!wise_range(total, table, (int64_t)count * 40)) return false;
    sections = (uint8_t *)xx_mem_alloc((size_t)count * 40U);
    if (!sections) return false;
    if (!wise_read_at(device, base + table, sections, (size_t)count * 40U)) {
        xx_mem_free(sections);
        return false;
    }
    for (index = 0U; index < count; ++index) {
        const uint8_t *section = sections + (size_t)index * 40U;
        int64_t raw_size = (int64_t)xx_data_get_u32(section + 16U, 4, 0, false);
        int64_t raw_offset = (int64_t)xx_data_get_u32(section + 20U, 4, 0, false);
        if (raw_size == 0) continue;
        if (!wise_range(total, raw_offset, raw_size)) {
            xx_mem_free(sections);
            return false;
        }
        if (raw_offset + raw_size > image_end) image_end = raw_offset + raw_size;
    }
    xx_mem_free(sections);
    *end = image_end;
    return true;
}

static bool wise_ne_image_end(xx_io_device *device, int64_t base, int64_t total, int64_t ne, int64_t *end)
{
    uint8_t header[64];
    uint8_t *table = NULL;
    uint16_t segment_count, nonresident_size, shift;
    uint32_t segment_table, resource_table, resident_names;
    int64_t nonresident_offset, image_end;
    bool ok = false;
    uint32_t index;
    if (!wise_range(total, ne, 64) || !wise_read_at(device, base + ne, header, sizeof(header)) || header[0] != 'N' || header[1] != 'E') return false;
    segment_count = xx_data_get_u16(header + 0x1CU, 2, 0, false);
    nonresident_size = xx_data_get_u16(header + 0x20U, 2, 0, false);
    segment_table = (uint32_t)ne + xx_data_get_u16(header + 0x22U, 2, 0, false);
    resource_table = (uint32_t)ne + xx_data_get_u16(header + 0x24U, 2, 0, false);
    resident_names = (uint32_t)ne + xx_data_get_u16(header + 0x26U, 2, 0, false);
    nonresident_offset = (int64_t)xx_data_get_u32(header + 0x2CU, 4, 0, false);
    shift = xx_data_get_u16(header + 0x32U, 2, 0, false);
    if (shift == 0U) shift = 9U;
    if (shift > 15U || segment_count > WISE_MAX_SEGMENTS) return false;
    image_end = ne + 64;
    if (nonresident_size != 0U) {
        if (!wise_range(total, nonresident_offset, nonresident_size)) return false;
        if (nonresident_offset + nonresident_size > image_end) image_end = nonresident_offset + nonresident_size;
    }
    if (segment_count != 0U) {
        if (!wise_range(total, segment_table, (int64_t)segment_count * 8)) return false;
        table = (uint8_t *)xx_mem_alloc((size_t)segment_count * 8U);
        if (!table || !wise_read_at(device, base + segment_table, table, (size_t)segment_count * 8U)) goto done;
        for (index = 0U; index < segment_count; ++index) {
            const uint8_t *segment = table + (size_t)index * 8U;
            int64_t start = (int64_t)xx_data_get_u16(segment, 2, 0, false) << shift;
            int64_t length = xx_data_get_u16(segment + 2U, 2, 0, false);
            uint16_t flags = xx_data_get_u16(segment + 4U, 2, 0, false);
            int64_t stop;
            if (xx_data_get_u16(segment, 2, 0, false) == 0U) continue;
            if (length == 0) length = 0x10000;
            if (!wise_range(total, start, length)) goto done;
            stop = start + length;
            if (flags & 0x0100U) {
                uint8_t count_bytes[2];
                int64_t relocations;
                if (!wise_range(total, stop, 2) || !wise_read_at(device, base + stop, count_bytes, 2U)) goto done;
                relocations = (int64_t)xx_data_get_u16(count_bytes, 2, 0, false) * 8;
                if (!wise_range(total, stop, 2 + relocations)) goto done;
                stop += 2 + relocations;
            }
            if (stop > image_end) image_end = stop;
        }
        xx_mem_free(table);
        table = NULL;
    }
    if (resident_names > resource_table) {
        uint32_t size = resident_names - resource_table;
        uint16_t resource_shift;
        size_t at = 2U;
        if (!wise_range(total, resource_table, size) || size < 2U) goto done;
        table = (uint8_t *)xx_mem_alloc(size);
        if (!table || !wise_read_at(device, base + resource_table, table, size)) goto done;
        resource_shift = xx_data_get_u16(table, 2, 0, false);
        if (resource_shift > 15U) goto done;
        while (at + 2U <= size && xx_data_get_u16(table + at, 2, 0, false) != 0U) {
            uint16_t count;
            uint16_t item;
            if (at + 8U > size) goto done;
            count = xx_data_get_u16(table + at + 2U, 2, 0, false);
            at += 8U;
            for (item = 0U; item < count; ++item) {
                int64_t start, length;
                if (at + 12U > size) goto done;
                start = (int64_t)xx_data_get_u16(table + at, 2, 0, false) << resource_shift;
                length = (int64_t)xx_data_get_u16(table + at + 2U, 2, 0, false) << resource_shift;
                if (!wise_range(total, start, length)) goto done;
                if (start + length > image_end) image_end = start + length;
                at += 12U;
            }
        }
    }
    *end = image_end;
    ok = true;
done:
    if (table) xx_mem_free(table);
    return ok;
}

/* The stub imports WiseMain from WISE0001.DLL by name: "\0WiseMain\0". */
static bool wise_has_marker(xx_io_device *device, int64_t base, int64_t image_end)
{
    static const uint8_t marker[10] = {0, 'W', 'i', 's', 'e', 'M', 'a', 'i', 'n', 0};
    const size_t capacity = xx_get_file_buffer_size();
    uint8_t frame[sizeof(marker)], *buffer;
    int64_t position = 0;
    size_t have = 0U;
    bool found = false;
    buffer = (uint8_t *)xx_mem_alloc(capacity);
    if (!buffer) return false;
    while (!found && position < image_end) {
        size_t chunk = (uint64_t)(image_end - position) < capacity ? (size_t)(image_end - position) : capacity, at;
        if (!wise_read_at(device, base + position, buffer, chunk)) break;
        for (at = 0U; at < chunk; ++at) {
            if (have == sizeof(frame)) {
                xx_rt_memmove(frame, frame + 1U, sizeof(frame) - 1U);
                --have;
            }
            frame[have++] = buffer[at];
            if (have == sizeof(frame) && xx_rt_memcmp(frame, marker, sizeof(marker)) == 0) {
                found = true;
                break;
            }
        }
        position += (int64_t)chunk;
    }
    xx_mem_free(buffer);
    return found;
}

/* ---------------------------------------------------------------------- */
/* Member table                                                            */

static void wise_table_release(wise_table *table)
{
    size_t index;
    if (!table || --table->refs != 0U) return;
    for (index = 0U; index < table->count; ++index)
        if (table->items[index].name) xx_mem_free(table->items[index].name);
    if (table->items) xx_mem_free(table->items);
    xx_mem_free(table);
}

static wise_member *wise_table_add(wise_table *table)
{
    wise_member *member;
    if (table->count >= WISE_MAX_MEMBERS) return NULL;
    if (table->count == table->capacity) {
        size_t capacity = table->capacity ? table->capacity * 2U : 32U;
        wise_member *grown;
        if (capacity > WISE_MAX_MEMBERS) capacity = WISE_MAX_MEMBERS;
        grown = (wise_member *)xx_mem_realloc(table->items, capacity * sizeof(*grown));
        if (!grown) return NULL;
        table->items = grown;
        table->capacity = capacity;
    }
    member = &table->items[table->count++];
    xx_mem_zero(member, sizeof(*member));
    member->extractable = true;
    return member;
}

/* ---------------------------------------------------------------------- */
/* PK mode                                                                 */

#include "xx_sort_wise_installation_system_wise_offset_compare.inc"

static void wise_pk_check_names(wise_table *table, const uint8_t *directory, size_t size, int64_t shift);

static bool wise_offset_known(const int64_t *offsets, size_t count, int64_t value)
{
    size_t low = 0U, high = count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        if (offsets[middle] == value) return true;
        if (offsets[middle] < value) low = middle + 1U;
        else high = middle;
    }
    return false;
}

/* The last end record in the last 64 KiB + 22 bytes of the file, not before
 * @p lower (it may be followed by other data, e.g. a signature).  Returns
 * its offset and first 22 bytes, or -1. */
static int64_t wise_pk_end_record(xx_io_device *device, int64_t base, int64_t total, int64_t lower, uint8_t *record)
{
    const int64_t scan_start = total - WISE_EOCD_SCAN > lower ? total - WISE_EOCD_SCAN : lower;
    int64_t eocd = -1;
    size_t tail_size, at;
    uint8_t *tail;
    if (total - scan_start < 22) return -1;
    tail_size = (size_t)(total - scan_start);
    tail = (uint8_t *)xx_mem_alloc(tail_size);
    if (!tail) return -1;
    if (wise_read_at(device, base + scan_start, tail, tail_size)) {
        for (at = tail_size - 22U + 1U; at-- > 0U;) {
            if (xx_data_get_u32(tail + at, 4, 0, false) == 0x06054B50U && at + 22U + xx_data_get_u16(tail + at + 20U, 2, 0, false) <= tail_size) {
                eocd = scan_start + (int64_t)at;
                xx_rt_memcpy(record, tail + at, 22U);
                break;
            }
        }
    }
    xx_mem_free(tail);
    return eocd;
}

/* Walks the local headers from @p first, then checks the central
 * directory and its end record.  Fills @p table when given. */
static bool wise_pk_walk(xx_io_device *device, int64_t base, int64_t total, int64_t first, wise_table *table, int64_t *chain_end, wise_effort *effort)
{
    int64_t *offsets = NULL;
    size_t count = 0U, capacity = 0U;
    uint8_t tail[22];
    uint8_t *directory = NULL;
    int64_t position = first, eocd, cd_offset, cd_size, shift;
    uint16_t entries;
    uint16_t comment;
    bool ok = false;
    while (count < WISE_MAX_MEMBERS && wise_range(total, position, 30)) {
        uint8_t header[30];
        uint16_t flags, method, name_size, extra_size;
        int64_t packed, raw, header_size;
        if (effort) {
            if (effort->pk_headers >= WISE_PK_HEADER_BUDGET) goto done;
            ++effort->pk_headers;
        }
        if (!wise_read_at(device, base + position, header, sizeof(header))) goto done;
        if (xx_data_get_u32(header, 4, 0, false) != 0x04034B50U) break;
        flags = xx_data_get_u16(header + 6U, 2, 0, false);
        method = xx_data_get_u16(header + 8U, 2, 0, false);
        packed = (int64_t)xx_data_get_u32(header + 18U, 4, 0, false);
        raw = (int64_t)xx_data_get_u32(header + 22U, 4, 0, false);
        name_size = xx_data_get_u16(header + 26U, 2, 0, false);
        extra_size = xx_data_get_u16(header + 28U, 2, 0, false);
        header_size = 30 + (int64_t)name_size + extra_size;
        if ((flags & 0x0009U) != 0U || (method != 0U && method != 8U) || (method == 0U && packed != raw) || !wise_range(total, position, header_size) ||
            !wise_range(total, position + header_size, packed))
            goto done;
        if (count == capacity) {
            size_t grown_capacity = capacity ? capacity * 2U : 64U;
            int64_t *grown = (int64_t *)xx_mem_realloc(offsets, grown_capacity * sizeof(*grown));
            if (!grown) goto done;
            offsets = grown;
            capacity = grown_capacity;
        }
        offsets[count++] = position;
        if (table) {
            wise_member *member = wise_table_add(table);
            if (!member) goto done;
            member->header_offset = position;
            member->header_size = header_size;
            member->data_offset = position + header_size;
            member->packed_size = packed;
            member->span = packed;
            member->raw_size = (uint64_t)raw;
            member->crc32 = xx_data_get_u32(header + 14U, 4, 0, false);
            member->method = method;
            member->dos_time = xx_data_get_u16(header + 10U, 2, 0, false);
            member->dos_date = xx_data_get_u16(header + 12U, 2, 0, false);
            member->has_time = true;
            if (name_size != 0U) {
                member->name = (char *)xx_mem_alloc((size_t)name_size + 1U);
                if (!member->name || !wise_read_at(device, base + position + 30, member->name, name_size)) goto done;
                member->name[name_size] = 0;
                member->name_size = name_size;
            }
        }
        position += header_size + packed;
    }
    if (count < 2U) goto done;

    eocd = wise_pk_end_record(device, base, total, position, tail);
    if (eocd < 0) goto done;
    entries = xx_data_get_u16(tail + 10U, 2, 0, false);
    cd_size = (int64_t)xx_data_get_u32(tail + 12U, 4, 0, false);
    cd_offset = (int64_t)xx_data_get_u32(tail + 16U, 4, 0, false);
    comment = xx_data_get_u16(tail + 20U, 2, 0, false);
    /* Absolute offsets; the unindexed first member(s) are not counted.
     * An installer carved out of a stub's resource (the "Wise Installer Stub
     * Application" keeps it at 0x1280 or 0x1800) still counts its offsets
     * from the start of that stub: every offset is then larger by the same
     * shift, which the directory itself must confirm. */
    shift = cd_offset - position;
    if (xx_data_get_u16(tail + 4U, 2, 0, false) != 0U || xx_data_get_u16(tail + 6U, 2, 0, false) != 0U ||
        xx_data_get_u16(tail + 8U, 2, 0, false) != entries || entries == 0U || entries > count || count - entries > 4U || shift < 0 || shift > WISE_PK_MAX_SHIFT ||
        cd_size != eocd - position || cd_size > WISE_CD_MAX || cd_size < (int64_t)entries * 46)
        goto done;
    cd_offset = position;
    if (effort) {
        if (cd_size > WISE_PK_CD_BUDGET - effort->pk_cd_bytes) goto done;
        effort->pk_cd_bytes += cd_size;
    }
    directory = (uint8_t *)xx_mem_alloc((size_t)cd_size);
    if (!directory || !wise_read_at(device, base + cd_offset, directory, (size_t)cd_size)) goto done;
    xx_sort_context(offsets, count, sizeof(*offsets), wise_offset_compare, NULL);
    {
        size_t cursor = 0U;
        uint32_t seen = 0U;
        while (cursor < (size_t)cd_size) {
            size_t record;
            if ((size_t)cd_size - cursor < 46U || xx_data_get_u32(directory + cursor, 4, 0, false) != 0x02014B50U) goto done;
            record = 46U + (size_t)xx_data_get_u16(directory + cursor + 28U, 2, 0, false) + xx_data_get_u16(directory + cursor + 30U, 2, 0, false) +
                     xx_data_get_u16(directory + cursor + 32U, 2, 0, false);
            if (record > (size_t)cd_size - cursor || !wise_offset_known(offsets, count, (int64_t)xx_data_get_u32(directory + cursor + 42U, 4, 0, false) - shift)) goto done;
            cursor += record;
            if (++seen > entries) goto done;
        }
        if (seen != entries) goto done;
    }
    if (table) wise_pk_check_names(table, directory, (size_t)cd_size, shift);
    *chain_end = eocd + 22 + comment;
    ok = true;
done:
    if (offsets) xx_mem_free(offsets);
    if (directory) xx_mem_free(directory);
    return ok;
}

typedef struct wise_pk_entry_s {
    int64_t offset; /* of the local header */
    size_t at;      /* of the record in the directory */
} wise_pk_entry;

static int wise_pk_entry_compare(const void *left, const void *right, void *context)
{
    const wise_pk_entry *a = (const wise_pk_entry *)left;
    const wise_pk_entry *b = (const wise_pk_entry *)right;
    (void)context;
    if (a->offset != b->offset) return a->offset < b->offset ? -1 : 1;
    return a->at < b->at ? -1 : (a->at > b->at ? 1 : 0);
}

/* A local header signature, or one with a single damaged byte. */
static bool wise_pk_like(const uint8_t *bytes)
{
    return (bytes[0] == 'P') + (bytes[1] == 'K') + (bytes[2] == 3U) + (bytes[3] == 4U) >= 3;
}

/* The local header at @p position, if it is one wise_pk_walk would take;
 * @p next receives the end of its data. */
static bool wise_pk_header(xx_io_device *device, int64_t base, int64_t limit, int64_t position, uint8_t *header, int64_t *next)
{
    uint16_t flags, method;
    int64_t packed, size;
    if (!wise_range(limit, position, 30) || !wise_read_at(device, base + position, header, 30U) || xx_data_get_u32(header, 4, 0, false) != 0x04034B50U) return false;
    flags = xx_data_get_u16(header + 6U, 2, 0, false);
    method = xx_data_get_u16(header + 8U, 2, 0, false);
    packed = (int64_t)xx_data_get_u32(header + 18U, 4, 0, false);
    size = 30 + (int64_t)xx_data_get_u16(header + 26U, 2, 0, false) + xx_data_get_u16(header + 28U, 2, 0, false);
    if ((flags & 0x0009U) != 0U || (method != 0U && method != 8U) || (method == 0U && packed != (int64_t)xx_data_get_u32(header + 22U, 4, 0, false)) ||
        !wise_range(limit, position, size + packed))
        return false;
    *next = position + size + packed;
    return true;
}

/* The same path, but for the kind of slash (as wise_clean_path writes it).
 * Letter case counts: one flipped bit makes a letter the other case. */
static bool wise_same_name(const uint8_t *left, const uint8_t *right, size_t size)
{
    size_t index;
    for (index = 0U; index < size; ++index) {
        uint8_t a = left[index], b = right[index];
        if (a == '\\') a = '/';
        if (b == '\\') b = '/';
        if (a != b) return false;
    }
    return true;
}

/* The name is the only field of a PK member without any check, but it is
 * there twice.  If the two differ while length, CRC and sizes agree, one of
 * them is damaged and nobody knows which: such a member is not written
 * under a wrong name.  (They are equal in the whole corpus.  Only when more
 * than one and more than a quarter of the compared members differ is the
 * installer taken to be built that way.)  Damaged records are stepped over
 * as in wise_pk_mend. */
static void wise_pk_check_names(wise_table *table, const uint8_t *directory, size_t size, int64_t shift)
{
    size_t seen = 0U, differ = 0U, at;
    unsigned pass;
    for (pass = 0U; pass < 2U; ++pass) {
        if (pass == 1U && (differ == 0U || (differ > 1U && differ * 4U > seen))) return;
        for (at = 0U; size - at >= 46U;) {
            size_t name_size, length;
            if (xx_data_get_u32(directory + at, 4, 0, false) != 0x02014B50U) {
                ++at;
                continue;
            }
            name_size = xx_data_get_u16(directory + at + 28U, 2, 0, false);
            length = 46U + name_size + xx_data_get_u16(directory + at + 30U, 2, 0, false) + xx_data_get_u16(directory + at + 32U, 2, 0, false);
            if (46U + name_size <= size - at) {
                const int64_t offset = (int64_t)xx_data_get_u32(directory + at + 42U, 4, 0, false) - shift;
                size_t low = 0U, high = table->count;
                wise_member *member;
                while (low < high) {
                    size_t middle = low + (high - low) / 2U;
                    if (table->items[middle].header_offset < offset) low = middle + 1U;
                    else high = middle;
                }
                member = low < table->count && table->items[low].header_offset == offset ? &table->items[low] : NULL;
                if (member && member->name && member->name_size == name_size && member->crc32 == xx_data_get_u32(directory + at + 16U, 4, 0, false) &&
                    (uint64_t)member->packed_size == xx_data_get_u32(directory + at + 20U, 4, 0, false) &&
                    member->raw_size == xx_data_get_u32(directory + at + 24U, 4, 0, false)) {
                    if (pass == 0U) ++seen;
                    if (!wise_same_name((const uint8_t *)member->name, directory + at + 46U, name_size)) {
                        if (pass == 0U) ++differ;
                        else member->extractable = false;
                    }
                }
            }
            if (length == size - at || (length + 4U <= size - at && xx_data_get_u32(directory + at + length, 4, 0, false) == 0x02014B50U)) at += length;
            else at += 46U;
        }
    }
}

/* Behind a member with a broken header that the directory does not list:
 * the next local header before @p limit (the colour table and the script
 * may both be unlisted).  0 when there is none. */
static int64_t wise_pk_next_header(xx_io_device *device, int64_t base, int64_t position, int64_t limit)
{
    size_t size = limit - position < (int64_t)WISE_FIRST_QUICK ? (size_t)(limit - position) : WISE_FIRST_QUICK, at;
    uint8_t *bytes = (uint8_t *)xx_mem_alloc(size ? size : 1U);
    int64_t found = 0;
    if (!bytes) return 0;
    if (wise_read_at(device, base + position, bytes, size)) {
        for (at = 30U; at + 30U <= size && found == 0; ++at) {
            uint8_t header[30];
            int64_t next;
            if (xx_data_get_u32(bytes + at, 4, 0, false) != 0x04034B50U) continue;
            next = position + (int64_t)at + 30 + (int64_t)xx_data_get_u32(bytes + at + 18U, 4, 0, false) + xx_data_get_u16(bytes + at + 26U, 2, 0, false) +
                   xx_data_get_u16(bytes + at + 28U, 2, 0, false);
            if (next == limit && wise_pk_header(device, base, limit, position + (int64_t)at, header, &next)) found = position + (int64_t)at;
        }
    }
    xx_mem_free(bytes);
    return found;
}

static bool wise_pk_add(wise_table *table, int64_t position, int64_t data_offset, int64_t next, const uint8_t *fields, const uint8_t *name, size_t name_size)
{
    wise_member *member = wise_table_add(table);
    if (!member) return false;
    member->header_offset = position;
    member->header_size = data_offset - position;
    member->data_offset = data_offset;
    member->packed_size = next - data_offset;
    member->span = next - data_offset;
    if (!fields) {
        member->method = 8U;
        member->extractable = false;
        return true;
    }
    /* Method, time, date, CRC and sizes are in this order in both records. */
    member->method = xx_data_get_u16(fields, 2, 0, false);
    member->dos_time = xx_data_get_u16(fields + 2U, 2, 0, false);
    member->dos_date = xx_data_get_u16(fields + 4U, 2, 0, false);
    member->crc32 = xx_data_get_u32(fields + 6U, 4, 0, false);
    member->raw_size = (uint64_t)xx_data_get_u32(fields + 14U, 4, 0, false);
    member->has_time = true;
    if (name_size != 0U) {
        member->name = (char *)xx_mem_alloc(name_size + 1U);
        if (!member->name) return false;
        xx_rt_memcpy(member->name, name, name_size);
        member->name[name_size] = 0;
        member->name_size = (uint16_t)name_size;
    }
    return true;
}

/* Does a member start at @p position, or the directory (at @p start)? */
static bool wise_pk_joint(xx_io_device *device, int64_t base, const wise_pk_entry *entries, size_t count, int64_t start, int64_t position)
{
    uint8_t mark[4];
    size_t low = 0U, high = count;
    if (position == start) return true;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        if (entries[middle].offset < position) low = middle + 1U;
        else high = middle;
    }
    if (low < count && entries[low].offset == position) return true;
    return wise_range(start, position, 4) && wise_read_at(device, base + position, mark, sizeof(mark)) && wise_pk_like(mark);
}

/* With the first local header overwritten the Wise header still has the
 * size of the first member, name and local header included: true when the
 * second member is where that puts it. */
static bool wise_pk_announced(xx_io_device *device, int64_t base, int64_t total, int64_t overlay, const uint8_t *head, size_t head_size, size_t first)
{
    const size_t field = first >= WISE_LAYOUT_HEAD ? 0x51U : (first == 0x1EU || first == 0x22U) ? 0x12U : first == 0x40U ? 0x1CU : 0x1DU;
    uint8_t header[30];
    int64_t size, next;
    if (first < field + 4U || head_size < field + 4U) return false;
    size = (int64_t)xx_data_get_u32(head + field, 4, 0, false);
    return size > 30 && wise_pk_header(device, base, total, overlay + (int64_t)first + size, header, &next);
}

/* For every directory entry the next one, itself included, that has a valid
 * local header at its offset; count when there is none.  Worked out once per
 * walk: asking entry by entry for every header that reaches over others
 * would be quadratic on a forged file.  NULL when stopped or out of memory. */
static size_t *wise_pk_starts(xx_io_device *device, int64_t base, int64_t start, const wise_pk_entry *entries, size_t count, xx_pd_struct *pd)
{
    size_t next = count, index;
    size_t *starts = (size_t *)xx_mem_alloc((count ? count : 1U) * sizeof(*starts));
    if (!starts) return NULL;
    for (index = count; index-- > 0U;) {
        uint8_t probe[30];
        int64_t probe_next;
        if ((index & 0xFFU) == 0U && pd && xx_pd_is_stopped(pd)) {
            xx_mem_free(starts);
            return NULL;
        }
        if (wise_pk_header(device, base, start, entries[index].offset, probe, &probe_next)) next = index;
        starts[index] = next;
    }
    return starts;
}

/* A chain wise_pk_walk turns down because a header in it is damaged.  The
 * local headers and the central directory describe the same members, so one
 * fills in for the other: a broken local header takes its sizes, CRC and
 * name from the directory, a broken directory record is not needed.  The
 * first member is not indexed; with a broken header it stays in the list as
 * one that cannot be extracted.  (The generic ZIP reader would open such a
 * file and not show that member at all.)  Without a directory (cut off or
 * overwritten) the good members in front are listed and the rest of the
 * file becomes one more record of that kind. */
static bool wise_pk_mend(xx_io_device *device, int64_t base, int64_t total, int64_t first, wise_table *table, int64_t *chain_end, wise_effort *effort,
                         xx_pd_struct *pd)
{
    size_t *starts = NULL; /* see wise_pk_starts */
    uint32_t compared = 0U, verified = 0U;
    uint8_t record[22], header[30];
    uint8_t *directory = NULL;
    wise_pk_entry *entries = NULL;
    size_t count = 0U, capacity = 0U, members = 0U, agreed = 0U, index, size, at;
    int64_t eocd = wise_pk_end_record(device, base, total, first, record);
    int64_t start = -1, end = total, position, next;
    uint32_t headers = 0U;
    bool bare = false, ok = false;
    if (eocd >= 0) {
        int64_t offset = (int64_t)xx_data_get_u32(record + 16U, 4, 0, false);
        if (offset <= first || offset > eocd - 46) offset = eocd - (int64_t)xx_data_get_u32(record + 12U, 4, 0, false);
        if (offset > first && offset <= eocd - 46 && wise_read_at(device, base + offset, header, 4U) && xx_data_get_u32(header, 4, 0, false) == 0x02014B50U)
            start = offset;
        end = eocd;
        *chain_end = eocd + 22 + xx_data_get_u16(record + 20U, 2, 0, false);
    }
    if (start < 0) {
        /* The end record is broken, or not the one of this chain: the
         * directory follows the last member. */
        for (position = first; headers < WISE_PK_HEADER_BUDGET && (!effort || effort->pk_prewalk < WISE_PK_HEADER_BUDGET) && position < total &&
                               wise_pk_header(device, base, total, position, header, &next);
             position = next) {
            ++headers;
            if (effort) ++effort->pk_prewalk;
        }
        if (wise_range(total, position, 46) && wise_read_at(device, base + position, header, 4U) && xx_data_get_u32(header, 4, 0, false) == 0x02014B50U) {
            start = position;
            end = eocd > position ? eocd : total;
        } else {
            if (headers < 2U) return false;
            bare = true;
            start = end = total;
        }
        if (end == total) *chain_end = total;
    }
    if (end - start > WISE_CD_MAX) end = start + WISE_CD_MAX;
    if (bare) end = start;
    size = (size_t)(end - start);
    if (effort) {
        if (end - start > WISE_PK_CD_BUDGET - effort->pk_cd_bytes) return false;
        effort->pk_cd_bytes += end - start;
    }
    directory = (uint8_t *)xx_mem_alloc(size ? size : 1U);
    if (!directory || (size != 0U && !wise_read_at(device, base + start, directory, size))) goto done;
    for (at = 0U; size - at >= 46U && count < WISE_MAX_MEMBERS;) {
        int64_t offset;
        size_t length;
        if (xx_data_get_u32(directory + at, 4, 0, false) != 0x02014B50U) {
            ++at;
            continue;
        }
        offset = (int64_t)xx_data_get_u32(directory + at + 42U, 4, 0, false);
        if (offset >= first && offset <= start - 30 && (size_t)46U + xx_data_get_u16(directory + at + 28U, 2, 0, false) <= size - at) {
            if (count == capacity) {
                size_t grown_capacity = capacity ? capacity * 2U : 64U;
                wise_pk_entry *grown = (wise_pk_entry *)xx_mem_realloc(entries, grown_capacity * sizeof(*grown));
                if (!grown) goto done;
                entries = grown;
                capacity = grown_capacity;
            }
            entries[count].offset = offset;
            entries[count++].at = at;
        }
        length = 46U + (size_t)xx_data_get_u16(directory + at + 28U, 2, 0, false) + xx_data_get_u16(directory + at + 30U, 2, 0, false) +
                 xx_data_get_u16(directory + at + 32U, 2, 0, false);
        /* A broken length: look for the next signature instead. */
        if (length == size - at || (length + 4U <= size - at && xx_data_get_u32(directory + at + length, 4, 0, false) == 0x02014B50U)) at += length;
        else at += 46U;
    }
    if (count == 0U && !bare) goto done;
    if (count != 0U) {
        xx_sort_context(entries, count, sizeof(*entries), wise_pk_entry_compare, NULL);
        if (entries[0].offset == first) goto done; /* Wise does not index its first member */
    }
    for (position = first, index = 0U; position < start; position = next) {
        const uint8_t *entry = NULL;
        int64_t following;
        bool whole;
        if (++members > WISE_MAX_MEMBERS || (effort && effort->pk_headers >= WISE_PK_HEADER_BUDGET)) goto done;
        if ((members & 0xFFU) == 0U && pd && xx_pd_is_stopped(pd)) goto done;
        if (effort) ++effort->pk_headers;
        while (index < count && entries[index].offset < position) ++index;
        if (index < count && entries[index].offset == position) entry = directory + entries[index].at;
        for (at = index; at < count && entries[at].offset == position;) ++at;
        following = at < count ? entries[at].offset : start;
        whole = wise_pk_header(device, base, start, position, header, &next);
        /* A whole header ends where another member or the directory starts,
         * and never covers a member the directory lists: past another
         * offset only if no member starts at the offsets it covers (those
         * are damaged) and a directory copy of its own agrees with it, at
         * this offset or at one of the damaged ones. */
        if (whole && !bare && next > following) {
            size_t covered;
            bool own = entry && xx_rt_memcmp(entry + 16U, header + 14U, 12U) == 0;
            if (!starts && !(starts = wise_pk_starts(device, base, start, entries, count, pd))) goto done;
            if (at < count && starts[at] < count && entries[starts[at]].offset < next) whole = false;
            for (covered = at; whole && !own && covered < count && entries[covered].offset < next; ++covered) {
                /* Only a forged file gets here: not whole, so it fails. */
                if (compared >= WISE_PK_COMPARE_BUDGET) break;
                ++compared;
                own = xx_rt_memcmp(directory + entries[covered].at + 16U, header + 14U, 12U) == 0;
            }
            /* A stale directory (one record of another build, pointing
             * into this member's data) loses against a member whose own
             * header and data agree: it is decoded, a few times per file. */
            if (whole && !own && verified < WISE_PK_VERIFY_BUDGET && (uint64_t)xx_data_get_u32(header + 18U, 4, 0, false) <= WISE_PK_VERIFY_MAX) {
                wise_inflated check;
                const int64_t packed = (int64_t)xx_data_get_u32(header + 18U, 4, 0, false);
                ++verified;
                if (xx_data_get_u16(header + 8U, 2, 0, false) == 8U && packed > 0 &&
                    wise_inflate_device(device, base + next - packed, packed, NULL, (uint64_t)xx_data_get_u32(header + 22U, 4, 0, false), &check, pd) &&
                    check.raw_size == xx_data_get_u32(header + 22U, 4, 0, false) && check.crc32 == xx_data_get_u32(header + 14U, 4, 0, false) && check.consumed <= packed)
                    own = true;
            }
            whole = whole && own;
        }
        if (whole && !bare) whole = wise_pk_joint(device, base, entries, count, start, next);
        if (whole) {
            const size_t name_size = xx_data_get_u16(header + 26U, 2, 0, false);
            if (entry && xx_rt_memcmp(entry + 16U, header + 14U, 12U) == 0) ++agreed;
            if (table) {
                uint8_t *name = (uint8_t *)xx_mem_alloc(name_size + 1U);
                bool added = name && (name_size == 0U || wise_read_at(device, base + position + 30, name, name_size)) &&
                             wise_pk_add(table, position, next - (int64_t)xx_data_get_u32(header + 18U, 4, 0, false), next, header + 8U, name, name_size);
                if (name) xx_mem_free(name);
                if (!added) goto done;
            }
            continue;
        }
        next = following;
        if (entry) {
            /* Wise writes no extra fields.  Should the directory be wrong
             * here as well, the CRC shows it at the extraction. */
            const uint16_t method = xx_data_get_u16(entry + 10U, 2, 0, false);
            const int64_t data = position + 30 + xx_data_get_u16(entry + 28U, 2, 0, false);
            const int64_t behind = data + (int64_t)xx_data_get_u32(entry + 20U, 4, 0, false);
            if ((method == 8U || (method == 0U && xx_data_get_u32(entry + 20U, 4, 0, false) == xx_data_get_u32(entry + 24U, 4, 0, false))) && behind <= following) {
                if (table && !wise_pk_add(table, position, data, behind, entry + 10U, entry + 46U, xx_data_get_u16(entry + 28U, 2, 0, false))) goto done;
                if (behind == following || wise_pk_joint(device, base, entries, count, start, behind)) next = behind;
                else if (table && !wise_pk_add(table, behind, behind, following, NULL, NULL, 0U)) goto done; /* bytes nothing describes */
                continue;
            }
        }
        if (!entry) {
            const int64_t header_at = wise_pk_next_header(device, base, position, following);
            if (header_at != 0) next = header_at;
        }
        if (table && !wise_pk_add(table, position, position, next, NULL, NULL, 0U)) goto done;
    }
    if (bare && table && table->count != 0U && table->items[table->count - 1U].extractable && !wise_pk_add(table, start, start, start, NULL, NULL, 0U)) goto done;
    ok = members >= 2U && (agreed != 0U || bare);
    if (ok && table) wise_pk_check_names(table, directory, size, 0);
done:
    if (starts) xx_mem_free(starts);
    if (entries) xx_mem_free(entries);
    if (directory) xx_mem_free(directory);
    return ok;
}

/* ---------------------------------------------------------------------- */
/* Locating the payload                                                    */

/* The first native stream at @p position: decodes (at most @p limit
 * bytes), is followed by its CRC-32, and a second well-formed stream
 * follows. */
static bool wise_native_first(wise_window *window, int64_t position, uint64_t limit, bool *over_limit, xx_pd_struct *pd)
{
    wise_inflated first;
    uint8_t peek[WISE_PEEK];
    uint8_t out[8];
    size_t produced, available;
    int64_t next;
    int pad;
    bool ok = wise_window_inflate(window, position, WISE_FIRST_INPUT(limit), limit, &first, pd);
    *over_limit = !ok && first.over_limit;
    if (!ok || first.raw_size == 0U) return false;
    pad = wise_find_crc(window->device, window->base, window->limit, position + first.consumed, first.crc32, window);
    if (pad < 0) return false;
    next = position + first.consumed + pad + 4;
    if (next >= window->limit) return false;
    available = window->limit - next < (int64_t)sizeof(peek) ? (size_t)(window->limit - next) : sizeof(peek);
    if (!wise_read_at(window->device, window->base + next, peek, available)) return false;
    return wise_quick_peek(peek, available, out, &produced);
}

/* Every colour table and script seen starts with a small, even u16
 * record/header size; used only to thin out the fallback scan. */
static bool wise_plausible_first(const uint8_t *head, size_t size)
{
    uint8_t out[8];
    size_t produced;
    /* The first bytes of a real stream follow at most a dynamic-Huffman
     * header (under 300 bytes); empty blocks in front of them are not
     * worth parsing at every offset of the scan. */
    if (size > WISE_PLAUSIBLE_INPUT) size = WISE_PLAUSIBLE_INPUT;
    if (!wise_quick_peek(head, size, out, &produced) || produced < 4U) return false;
    return out[1] == 0U && out[0] >= 4U && out[0] <= 0xA0U && (out[0] & 1U) == 0U;
}

static bool wise_try_candidate(xx_io_device *device, int64_t base, int64_t total, wise_window *window, const uint8_t *head, size_t head_size, size_t offset,
                               bool scanning, wise_effort *effort, wise_found *found, xx_pd_struct *pd)
{
    int64_t position = found->overlay + (int64_t)offset;
    int64_t chain_end;
    bool over_limit = false;
    bool ok;
    if (offset + 8U > head_size) return false;
    if (head[offset] == 'P' && head[offset + 1U] == 'K' && head[offset + 2U] == 3U && head[offset + 3U] == 4U) {
        /* A few chains per locate, and a shared header budget. */
        if (effort->pk_walks >= WISE_MAX_PK_WALKS) return false;
        ++effort->pk_walks;
        if (!wise_pk_walk(device, base, total, position, NULL, &chain_end, effort)) return false;
        found->first = position;
        found->pk_mode = true;
        return true;
    }
    /* A raw-DEFLATE stream never opens with the reserved block type. */
    if (((head[offset] >> 1U) & 3U) == 3U) return false;
    /* Bounded effort: every colour table and script measured decodes to
     * less than WISE_FIRST_QUICK bytes; only a few candidates may use the
     * full limit, and each decode may consume only WISE_FIRST_INPUT of its
     * limit, so a crafted header costs a few MiB of decoding at most. */
    if (effort->attempts >= WISE_MAX_ATTEMPTS) return false;
    if (scanning && !wise_plausible_first(head + offset, head_size - offset)) return false;
    ++effort->attempts;
    ok = wise_native_first(window, position, WISE_FIRST_QUICK, &over_limit, pd);
    if (!ok && over_limit && effort->big_attempts < WISE_MAX_BIG_ATTEMPTS) {
        ++effort->big_attempts;
        ok = wise_native_first(window, position, WISE_FIRST_RAW_MAX, &over_limit, pd);
    }
    if (!ok) return false;
    found->first = position;
    found->pk_mode = false;
    return true;
}

/* The sizes in a Wise header whose first stream starts @p first bytes
 * behind the image end.  Only the three forms seen with a native chain. */
static bool wise_layout_read(const uint8_t *head, size_t size, int64_t first, wise_layout *layout)
{
    size_t from, to, at;
    xx_mem_zero(layout, sizeof(*layout));
    if (first == 0x1E) {
        from = 0x12U;
        to = 0x1EU;
        layout->path = WISE_PATH_NEAR;
        layout->exact = true;
    } else if (first == 0x51 || (size >= WISE_LAYOUT_HEAD && first >= 0x5C && first <= 0x5C + 255)) {
        /* 0x5C + head[0x5B]; another distance in that range (a damaged
         * +0x5B, or a form not seen yet) is read the same way, but only a
         * stream where the sizes say proves it then. */
        from = 0x1DU;
        to = 0x49U;
        if (size < WISE_LAYOUT_END + 4U) return false;
        layout->exact = first == 0x51 || first == 0x5C + (int64_t)head[0x5BU];
        layout->path = WISE_PATH_FAR;
        layout->end = (int64_t)xx_data_get_u32(head + WISE_LAYOUT_END, 4, 0, false);
        if (first != 0x51) { /* the colour DIB comes before the script */
            layout->spans[layout->count++] = (int64_t)xx_data_get_u32(head + 0x51U, 4, 0, false);
            layout->script = 1U;
        }
    } else {
        return false;
    }
    if (size < to) return false;
    for (at = from; at < to && layout->count < WISE_LAYOUT_SPANS; at += 4U) layout->spans[layout->count++] = (int64_t)xx_data_get_u32(head + at, 4, 0, false);
    return true;
}

/* True when one of the streams up to WISE0001.DLL (the one behind the
 * script) is where the header puts it, with the size the header gives, or
 * when a stream starts where those sizes add up to.  Each decode reads at
 * most WISE_FIRST_INPUT(WISE_FIRST_RAW_MAX); what they used is added to
 * @p spent when given. */
static bool wise_layout_proved(wise_window *window, const wise_layout *layout, int64_t first, uint64_t *spent, xx_pd_struct *pd)
{
    const int64_t cap = WISE_FIRST_INPUT(WISE_FIRST_RAW_MAX);
    int64_t position = first;
    size_t index;
    for (index = 0U; index < layout->count && index <= layout->script + 1U; ++index) {
        int64_t span = layout->spans[index];
        wise_inflated result;
        bool ok;
        if (span < 6 || !wise_range(window->limit, position, span) || (pd && xx_pd_is_stopped(pd))) return false;
        ok = wise_window_inflate(window, position, span < cap ? span : cap, WISE_FIRST_RAW_MAX, &result, pd);
        if (spent) *spent += (uint64_t)result.consumed + result.raw_size + WISE_ATTEMPT_COST;
        if (ok) {
            int pad = wise_find_crc(window->device, window->base, window->limit, position + result.consumed, result.crc32, window);
            if (pad >= 0 && result.consumed + pad + 4 == span) return true;
        }
        position += span;
    }
    if (index == layout->script + 2U && position < window->limit) {
        wise_inflated result;
        const bool ok = wise_window_inflate(window, position, window->limit - position < cap ? window->limit - position : cap, WISE_FIRST_RAW_MAX, &result, pd);
        if (spent) *spent += (uint64_t)result.consumed + result.raw_size + WISE_ATTEMPT_COST;
        if (ok && result.raw_size != 0U && wise_find_crc(window->device, window->base, window->limit, position + result.consumed, result.crc32, window) >= 0)
            return true;
    }
    return false;
}

/* The first stream, or the start of the second, is damaged: the header
 * still places them. */
static bool wise_layout_first(wise_window *window, const uint8_t *head, size_t head_size, wise_found *found, xx_pd_struct *pd)
{
    int64_t first[3];
    size_t count = 0U, index;
    first[count++] = 0x51;
    if (head_size >= WISE_LAYOUT_HEAD) first[count++] = 0x5C + (int64_t)head[0x5BU];
    first[count++] = 0x1E;
    for (index = 0U; index < count; ++index) {
        wise_layout layout;
        if (!wise_layout_read(head, head_size, first[index], &layout) || !wise_layout_proved(window, &layout, found->overlay + first[index], NULL, pd)) continue;
        found->first = found->overlay + first[index];
        found->pk_mode = false;
        return true;
    }
    return false;
}


/* Do the header's sizes of its own streams, from the first stream of form
 * @p form on, add up to @p distance? */
static bool wise_front_placed(const uint8_t *head, size_t head_size, size_t form, int64_t distance)
{
    wise_layout layout;
    int64_t sum = 0;
    size_t index;
    if (!wise_layout_read(head, head_size, (int64_t)form, &layout)) return false;
    for (index = 0U; index < layout.count && index <= layout.script + 1U; ++index) {
        if (layout.spans[index] < 6 || layout.spans[index] > distance - sum) return false;
        sum += layout.spans[index];
        if (sum == distance) return true;
    }
    return false;
}

/* The scan found the chain behind the place where one of the known headers
 * puts its first stream.  If the stream there starts as the colour DIB
 * would, or as the script would where the header's sizes lead from it to
 * the stream found, it is that one, damaged further on: the walk begins
 * there, so that it shows up as a member that cannot be extracted.  The
 * longest form first: the shorter ones point into its header. */
static void wise_front_damaged(wise_window *window, const uint8_t *head, size_t head_size, int64_t image_end, wise_found *found)
{
    size_t forms[3], count = 0U, index;
    if (head_size >= WISE_LAYOUT_HEAD) forms[count++] = 0x5CU + head[0x5BU];
    forms[count++] = 0x51U;
    forms[count++] = 0x1EU;
    for (index = 0U; index < count; ++index) {
        const int64_t at = image_end + (int64_t)forms[index];
        uint8_t bytes[WISE_PEEK], out[8];
        size_t size, produced = 0U;
        if (at >= found->first) continue;
        if (forms[index] < WISE_LAYOUT_HEAD && !wise_front_placed(head, head_size, forms[index], found->first - at)) continue;
        size = found->first - at < (int64_t)sizeof(bytes) ? (size_t)(found->first - at) : sizeof(bytes);
        if (!wise_read_at(window->device, window->base + at, bytes, size) || !wise_quick_peek(bytes, size, out, &produced) || produced < 4U) continue;
        if (forms[index] >= WISE_LAYOUT_HEAD ? xx_data_get_u32(out, 4, 0, false) == 40U : (out[1] == 0U && (out[0] & 0x04U) != 0U && (out[0] & 0x01U) == 0U)) {
            found->first = at;
            return;
        }
    }
}

/* The "Wise Installer Stub Application" (a 4-section PE that only extracts
 * and runs its payload) carries the real installer as an RCDATA resource:
 * an MZ image (PE, or NE for 16-bit setups), with the usual Wise overlay behind it, placed near the start
 * of .rsrc and running to the end of that section (its resource entry
 * declares a size of 32 bytes, or a placeholder entry sits in front of it).
 * Returns the offset of that image relative to @p base, or 0. */
#define WISE_STUB_SCAN 0x10000U
static int64_t wise_stub_inner(xx_io_device *device, int64_t base, int64_t total)
{
    uint8_t dos[WISE_DOS_HEADER], header[24], *sections = NULL, *window = NULL;
    uint16_t count, optional_size, index;
    int64_t nt, table, found = 0;
    if (!wise_read_at(device, base, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') return 0;
    nt = (int64_t)xx_data_get_u32(dos + 0x3CU, 4, 0, false);
    if (nt < (int64_t)WISE_DOS_HEADER || nt >= 0x40000 || !wise_range(total, nt, 24) || !wise_read_at(device, base + nt, header, sizeof(header)) ||
        xx_data_get_u32(header, 4, 0, false) != 0x00004550U)
        return 0;
    count = xx_data_get_u16(header + 6U, 2, 0, false);
    optional_size = xx_data_get_u16(header + 20U, 2, 0, false);
    table = nt + 24 + optional_size;
    if (count == 0U || count > WISE_MAX_SECTIONS || !wise_range(total, table, (int64_t)count * 40)) return 0;
    sections = (uint8_t *)xx_mem_alloc((size_t)count * 40U);
    window = (uint8_t *)xx_mem_alloc(WISE_STUB_SCAN);
    if (!sections || !window || !wise_read_at(device, base + table, sections, (size_t)count * 40U)) goto done;
    for (index = 0U; index < count && !found; ++index) {
        const uint8_t *section = sections + (size_t)index * 40U;
        int64_t raw_size = (int64_t)xx_data_get_u32(section + 16U, 4, 0, false);
        int64_t raw_offset = (int64_t)xx_data_get_u32(section + 20U, 4, 0, false);
        size_t size, at;
        if (xx_rt_memcmp(section, ".rsrc\0\0\0", 8) != 0 || raw_size < WISE_MIN_FILE || !wise_range(total, raw_offset, raw_size)) continue;
        size = raw_size < (int64_t)WISE_STUB_SCAN ? (size_t)raw_size : WISE_STUB_SCAN;
        if (!wise_read_at(device, base + raw_offset, window, size)) break;
        for (at = 4U; at + WISE_DOS_HEADER <= size; at += 4U) {
            uint32_t lfanew;
            uint8_t signature[4];
            if (window[at] != 'M' || window[at + 1U] != 'Z') continue;
            lfanew = xx_data_get_u32(window + at + 0x3CU, 4, 0, false);
            if (lfanew < WISE_DOS_HEADER || lfanew > 0x1000U || !wise_range(raw_size, (int64_t)at + lfanew, 4) ||
                !wise_read_at(device, base + raw_offset + (int64_t)at + lfanew, signature, sizeof(signature)) ||
                (xx_data_get_u32(signature, 4, 0, false) != 0x00004550U && (signature[0] != 'N' || signature[1] != 'E')))
                continue;
            found = raw_offset + (int64_t)at;
            break;
        }
    }
done:
    xx_mem_free(sections);
    xx_mem_free(window);
    return found;
}

static bool wise_locate_image(Abstractformat *format, wise_found *found, int64_t inner, xx_pd_struct *pd);

static bool wise_locate(Abstractformat *format, wise_found *found, xx_pd_struct *pd)
{
    int64_t total, inner;
    if (wise_locate_image(format, found, 0, pd)) return true;
    if (!format || !format->device || format->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return false;
    total = xx_io_total_size(format->device) - format->base_address;
    /* Only a stub that is itself a Wise executable. */
    inner = wise_stub_inner(format->device, format->base_address, total);
    if (inner <= 0 || total - inner < WISE_MIN_FILE) return false;
    return wise_locate_image(format, found, inner, pd);
}

/* Find the payload behind the image at @p inner (relative to the base).
 * The found offsets stay relative to the base: a stub-embedded installer
 * counts its ZIP offsets from the start of the stub as well. */
static bool wise_locate_image(Abstractformat *format, wise_found *found, int64_t inner, xx_pd_struct *pd)
{
    uint8_t dos[WISE_DOS_HEADER];
    uint8_t signature[4];
    uint8_t *head = NULL;
    size_t head_size;
    xx_io_device *device;
    int64_t base, total, nt, image_end = 0;
    wise_window window;
    size_t candidates[11];
    size_t candidate_count = 0U, index;
    wise_effort effort;
    bool ok = false, scanned = false;
    if (!format || !format->device || format->base_address < 0) return false;
    xx_mem_zero(&effort, sizeof(effort));
    device = format->device;
    base = format->base_address;
    total = xx_io_total_size(device);
    if (total < base) return false;
    total -= base;
    if (inner < 0 || inner > total - WISE_MIN_FILE || total < WISE_MIN_FILE || !wise_read_at(device, base + inner, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z')
        return false;
    nt = (int64_t)xx_data_get_u32(dos + 0x3CU, 4, 0, false);
    if (nt < (int64_t)WISE_DOS_HEADER || nt >= 0x40000 || !wise_range(total - inner, nt, 64) || !wise_read_at(device, base + inner + nt, signature, sizeof(signature)))
        return false;
    xx_mem_zero(found, sizeof(*found));
    found->total = total;
    if (signature[0] == 'P' && signature[1] == 'E' && signature[2] == 0U && signature[3] == 0U) {
        if (!wise_pe_image_end(device, base + inner, total - inner, nt, &image_end)) return false;
    } else if (signature[0] == 'N' && signature[1] == 'E') {
        if (!wise_ne_image_end(device, base + inner, total - inner, nt, &image_end)) return false;
        found->is_ne = true;
    } else {
        return false;
    }
    if (image_end < (int64_t)WISE_DOS_HEADER || image_end > WISE_MAX_IMAGE || total - inner - image_end < 16 || !wise_has_marker(device, base + inner, image_end)) return false;
    image_end += inner;
    found->overlay = image_end;

    head_size = total - image_end < (int64_t)WISE_HEAD ? (size_t)(total - image_end) : WISE_HEAD;
    head = (uint8_t *)xx_mem_alloc(head_size);
    xx_mem_zero(&window, sizeof(window));
    window.capacity = xx_get_file_buffer_size();
    window.buffer = (uint8_t *)xx_mem_alloc(window.capacity);
    if (!head || !window.buffer || !wise_read_at(device, base + image_end, head, head_size)) goto done;
    window.device = device;
    window.base = base;
    window.limit = total;

    candidates[candidate_count++] = 0x51U;
    if (head_size > 0x5BU) candidates[candidate_count++] = 0x5CU + head[0x5BU];
    /* Wise 9 headers with one more u32 in front of the font size (8) and
     * the length of the font-name/caption strings. */
    if (head_size > 0x63U && head[0x62U] == 8U) candidates[candidate_count++] = 0x64U + head[0x63U];
    candidates[candidate_count++] = 0x1EU;
    candidates[candidate_count++] = 0x22U;
    candidates[candidate_count++] = 0x40U;
    candidates[candidate_count++] = 0x41U;
    candidates[candidate_count++] = 0x49U;
    candidates[candidate_count++] = 0x11U;
    candidates[candidate_count++] = 0x12U;
    for (index = 0U; index < candidate_count && !ok; ++index)
        ok = wise_try_candidate(device, base, total, &window, head, head_size, candidates[index], false, &effort, found, pd);
    /* Before the scan, which would take a later stream for the first one. */
    if (!ok) ok = wise_layout_first(&window, head, head_size, found, pd);
    for (index = 0U; index < candidate_count && !ok && effort.pk_walks < WISE_MAX_PK_WALKS + 2U; ++index) {
        int64_t chain_end;
        if (candidates[index] + 30U > head_size ||
            (!wise_pk_like(head + candidates[index]) && !wise_pk_announced(device, base, total, image_end, head, head_size, candidates[index])))
            continue;
        ++effort.pk_walks;
        ok = wise_pk_mend(device, base, total, image_end + (int64_t)candidates[index], NULL, &chain_end, &effort, pd);
        if (ok) {
            found->first = image_end + (int64_t)candidates[index];
            found->pk_mode = true;
        }
    }
    scanned = !ok;
    for (index = 0U; !ok && index + 8U <= head_size && index < WISE_SCAN && (effort.attempts < WISE_MAX_ATTEMPTS || effort.pk_walks < WISE_MAX_PK_WALKS); ++index) {
        if (pd && xx_pd_is_stopped(pd)) break;
        ok = wise_try_candidate(device, base, total, &window, head, head_size, index, true, &effort, found, pd);
    }
    /* Only the scan can have passed over a damaged first stream. */
    if (ok && scanned && !found->pk_mode) wise_front_damaged(&window, head, head_size, image_end, found);
done:
    if (head) xx_mem_free(head);
    if (window.buffer) xx_mem_free(window.buffer);
    return ok;
}

/* ---------------------------------------------------------------------- */
/* Names                                                                   */

static bool wise_stem_is(const char *segment, size_t stem, const char *word)
{
    size_t index;
    for (index = 0U; index < stem; ++index) {
        char c = segment[index];
        if (c >= 'a' && c <= 'z') c = (char)(c - 0x20);
        if (!word[index] || c != word[index]) return false;
    }
    return word[stem] == 0;
}

/* Refuses a component Windows would resolve to something else: "." and
 * "..", only dots and spaces, a trailing dot or space, reserved
 * punctuation, control bytes, and the device names with or without an
 * extension (CON, AUX, NUL, PRN, COM0-9, LPT0-9, COM/LPT with a
 * superscript digit, CONIN$, CONOUT$, CLOCK$). */
static bool wise_safe_segment(const char *segment, size_t length)
{
    static const char *const devices[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", "CLOCK$"};
    size_t index, stem = 0U;
    bool meaningful = false;
    if (length == 0U) return false;
    for (index = 0U; index < length; ++index) {
        unsigned char c = (unsigned char)segment[index];
        if (c == 0 || c == 0x7FU || c == '\\' || c == '/' || (!xx_extract_maps_names() && (c < 0x20U || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|'))) return false;
        if (c != '.' && c != ' ') meaningful = true;
    }
    if (!meaningful || segment[length - 1U] == '.' || segment[length - 1U] == ' ') return false;
    while (stem < length && segment[stem] != '.') ++stem;
    while (stem > 0U && segment[stem - 1U] == ' ') --stem;
    for (index = 0U; index < sizeof(devices) / sizeof(devices[0]); ++index)
        if (wise_stem_is(segment, stem, devices[index])) return false;
    if (stem >= 3U && (wise_stem_is(segment, 3U, "COM") || wise_stem_is(segment, 3U, "LPT"))) {
        if (stem == 4U && segment[3] >= '0' && segment[3] <= '9') return false;
        if (stem == 5U && (unsigned char)segment[3] == 0xC2U &&
            ((unsigned char)segment[4] == 0xB9U || (unsigned char)segment[4] == 0xB2U || (unsigned char)segment[4] == 0xB3U))
            return false;
    }
    return true;
}

static bool wise_safe_output_name(const char *name)
{
    size_t start = 0U, at;
    if (!name || !name[0] || name[0] == '/') return false;
    for (at = 0U;; ++at) {
        if (name[at] == '/' || name[at] == 0) {
            if (!wise_safe_segment(name + start, at - start)) return false;
            if (name[at] == 0) return true;
            start = at + 1U;
        }
    }
}

/* Windows-1252 0x80..0x9F; 0 marks the five unassigned bytes. */

static size_t wise_put_utf8(char *out, uint8_t byte)
{
    uint32_t code = byte;
    if (byte >= 0x80U && byte < 0xA0U) {
        code = xx_codepage_decode_byte(xx_codepage_by_number(1252), (unsigned char)(byte), 0x0);
        if (code == 0U) code = '_';
    }
    if (code < 0x80U) {
        out[0] = (char)code;
        return 1U;
    }
    if (code < 0x800U) {
        out[0] = (char)(0xC0U | (code >> 6U));
        out[1] = (char)(0x80U | (code & 0x3FU));
        return 2U;
    }
    out[0] = (char)(0xE0U | (code >> 12U));
    out[1] = (char)(0x80U | ((code >> 6U) & 0x3FU));
    out[2] = (char)(0x80U | (code & 0x3FU));
    return 3U;
}

/* "%MAINDIR%\\a\\\\b.txt" -> "MAINDIR/a/b.txt": the '%' of the
 * variables go, both separators split, empty components collapse.  NULL
 * when a component is unsafe or nothing is left. */
static char *wise_clean_path(const uint8_t *source, size_t length)
{
    char *out;
    size_t used = 0U, component = 0U, index;
    if (!source || length == 0U || length > WISE_PATH_MAX * 4U) return NULL;
    out = (char *)xx_mem_alloc(length * 3U + 1U);
    if (!out) return NULL;
    for (index = 0U; index <= length; ++index) {
        uint8_t byte = index < length ? source[index] : (uint8_t)'/';
        if (byte == '%') continue;
        if (byte == '\\' || byte == '/') {
            if (used > component) {
                if (!wise_safe_segment(out + component, used - component)) {
                    xx_mem_free(out);
                    return NULL;
                }
                out[used++] = '/';
                component = used;
            }
            continue;
        }
        used += wise_put_utf8(out + used, byte);
    }
    if (used == 0U) {
        xx_mem_free(out);
        return NULL;
    }
    out[used - 1U] = 0; /* the separator added after the last component */
    return out;
}

/* A destination path in the script: "%VAR%..." NUL-terminated, printable. */
static size_t wise_script_path(const uint8_t *script, size_t size, size_t at)
{
    size_t index, variable = 0U;
    if (at >= size || script[at] != '%') return 0U;
    for (index = at + 1U; index < size; ++index) {
        uint8_t c = script[index];
        if (c == '%') break;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return 0U;
        ++variable;
    }
    if (variable == 0U || index >= size) return 0U;
    for (; index < size && index - at <= WISE_PATH_MAX; ++index) {
        uint8_t c = script[index];
        if (c == 0U) return index - at >= 3U ? index - at : 0U;
        if (c < 0x20U || c == 0x7FU) return 0U;
    }
    return 0U;
}

/* "%TEMP%\\%EULAFILE%": the last component is only a variable. */
static bool wise_path_ends_in_variable(const uint8_t *path, size_t length)
{
    size_t start = 0U, index;
    for (index = 0U; index < length; ++index)
        if (path[index] == '\\' || path[index] == '/') start = index + 1U;
    if (length - start < 3U || path[start] != '%' || path[length - 1U] != '%') return false;
    for (index = start + 1U; index + 1U < length; ++index)
        if (path[index] == '%') return false;
    return true;
}

static const char *wise_extension(const uint8_t *head, size_t size)
{
    if (size >= 2U && head[0] == 'M' && head[1] == 'Z') return "exe";
    if (size >= 2U && head[0] == 'B' && head[1] == 'M') return "bmp";
    if (size >= 4U && xx_rt_memcmp(head, "RIFF", 4U) == 0) return "riff";
    if (size >= 4U && xx_rt_memcmp(head, "PK\x03\x04", 4U) == 0) return "zip";
    if (size >= 8U && xx_rt_memcmp(head, "\x89PNG\r\n\x1a\n", 8U) == 0) return "png";
    if (size >= 6U && (xx_rt_memcmp(head, "GIF87a", 6U) == 0 || xx_rt_memcmp(head, "GIF89a", 6U) == 0)) return "gif";
    if (size >= 4U && xx_rt_memcmp(head, "?_\x03\x00", 4U) == 0) return "hlp";
    if (size >= 4U && xx_rt_memcmp(head, "MSCF", 4U) == 0) return "cab";
    return "bin";
}

static bool wise_is_dib(const wise_member *member)
{
    return member->head_size >= 4U && xx_data_get_u32(member->head, 4, 0, false) == 40U;
}

static char *wise_dup(const char *text)
{
    size_t length = xx_rt_strlen(text);
    char *copy = (char *)xx_mem_alloc(length + 1U);
    if (copy) xx_rt_memcpy(copy, text, length + 1U);
    return copy;
}

static bool wise_generic_name(wise_member *member, size_t index)
{
    char name[32];
    (void)xx_rt_snprintf(name, sizeof(name), "entry_%05u.%s", (unsigned)index, wise_extension(member->head, member->head_size));
    member->name = wise_dup(name);
    return member->name != NULL;
}

typedef struct wise_vote_s {
    int64_t key;
    uint32_t count;
    bool used;
} wise_vote;

typedef struct wise_span_s {
    int64_t span;
    size_t index;
} wise_span;

#include "xx_sort_wise_installation_system_wise_span_compare.inc"

/* First entry in @p spans (sorted) with this span, or count. */
static size_t wise_span_find(const wise_span *spans, size_t count, int64_t span)
{
    size_t low = 0U, high = count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        if (spans[middle].span < span) low = middle + 1U;
        else high = middle;
    }
    return low < count && spans[low].span == span ? low : count;
}

/* The member whose stream starts at @p position, or count. */
static size_t wise_member_at(const wise_table *table, int64_t position)
{
    size_t low = 0U, high = table->count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        if (table->items[middle].data_offset == position) return middle;
        if (table->items[middle].data_offset < position) low = middle + 1U;
        else high = middle;
    }
    return table->count;
}

static uint8_t *wise_load_member(xx_io_device *device, int64_t base, const wise_member *member, xx_pd_struct *pd)
{
    uint8_t *data;
    size_t written = 0U;
    if (member->method != 8U || member->raw_size == 0U || member->raw_size > WISE_SCRIPT_MAX) return NULL;
    data = (uint8_t *)xx_mem_alloc((size_t)member->raw_size);
    if (!data) return NULL;
    if (!xx_deflate_unpack_device_to_memory(device, base + member->data_offset, member->packed_size, data, (size_t)member->raw_size, &written, false, pd) ||
        written != member->raw_size || xx_crc32_calc(0U, data, written) != member->crc32) {
        xx_mem_free(data);
        return NULL;
    }
    return data;
}

/* Finds the base that most (start, end) pairs in @p script agree on. */
static bool wise_vote_base(const wise_table *table, const wise_span *spans, const uint8_t *script, size_t size, size_t script_index, int64_t *base_out,
                           uint32_t *votes_out)
{
    wise_vote *votes;
    size_t used_slots = 0U, at, slot, work = 0U;
    uint32_t best = 0U;
    int64_t best_key = 0;
    votes = (wise_vote *)xx_mem_calloc(WISE_VOTE_SLOTS, sizeof(*votes));
    if (!votes) return false;
    for (at = 0U; at + 8U <= size && work < WISE_VOTE_WORK; ++at) {
        uint32_t start = xx_data_get_u32(script + at, 4, 0, false);
        uint32_t stop = xx_data_get_u32(script + at + 4U, 4, 0, false);
        size_t hit, same = 0U;
        if (stop <= start) continue;
        hit = wise_span_find(spans, table->count, (int64_t)(stop - start));
        for (; hit < table->count && spans[hit].span == (int64_t)(stop - start) && same < WISE_VOTE_SAME_SPAN; ++hit, ++same) {
            int64_t key;
            uint64_t hash;
            size_t probes = 0U;
            ++work;
            if (spans[hit].index <= script_index) continue;
            key = table->items[spans[hit].index].data_offset - (int64_t)start;
            if (key <= table->items[script_index].data_offset) continue;
            hash = (uint64_t)key * UINT64_C(0x9E3779B97F4A7C15);
            slot = (size_t)(hash >> 52U) & (WISE_VOTE_SLOTS - 1U);
            while (votes[slot].used && votes[slot].key != key && probes++ < WISE_VOTE_SLOTS) slot = (slot + 1U) & (WISE_VOTE_SLOTS - 1U);
            if (!votes[slot].used) {
                if (used_slots >= WISE_VOTE_SLOTS * 3U / 4U) continue;
                votes[slot].used = true;
                votes[slot].key = key;
                ++used_slots;
            }
            if (++votes[slot].count > best || (votes[slot].count == best && key < best_key)) {
                best = votes[slot].count;
                best_key = key;
            }
        }
    }
    xx_mem_free(votes);
    *base_out = best_key;
    *votes_out = best;
    return best != 0U;
}

/* The members ordered by span, for wise_span_find; NULL without memory. */
static wise_span *wise_table_spans(const wise_table *table)
{
    wise_span *spans = (wise_span *)xx_mem_alloc((table->count ? table->count : 1U) * sizeof(*spans));
    size_t index;
    if (!spans) return NULL;
    for (index = 0U; index < table->count; ++index) {
        spans[index].span = table->items[index].span;
        spans[index].index = index;
    }
    xx_sort_context(spans, table->count, sizeof(*spans), wise_span_compare, NULL);
    return spans;
}

typedef struct wise_match_s {
    size_t at;
    size_t member;
} wise_match;

static void wise_names_from_script(xx_io_device *device, int64_t base, wise_table *table, size_t *script_out, xx_pd_struct *pd)
{
    wise_span *spans = NULL;
    uint8_t *best_script = NULL;
    size_t best_size = 0U, best_index = 0U, index, candidates;
    int64_t best_base = 0;
    uint32_t best_votes = 0U;
    wise_match *matches = NULL;
    size_t match_count = 0U, match_capacity;
    uint32_t distance_votes[WISE_NAME_DISTANCE_MAX];
    size_t distance = 0U;
    unsigned pass;

    *script_out = table->count;
    if (table->count < 3U) return;
    spans = wise_table_spans(table);
    if (!spans) return;

    candidates = table->count < WISE_SCRIPT_CANDIDATES ? table->count : WISE_SCRIPT_CANDIDATES;
    for (index = 0U; index < candidates; ++index) {
        uint8_t *script;
        int64_t vote_base;
        uint32_t votes;
        if (pd && xx_pd_is_stopped(pd)) break;
        if (table->items[index].raw_size < 16U) continue;
        script = wise_load_member(device, base, &table->items[index], pd);
        if (!script) continue;
        if (wise_vote_base(table, spans, script, (size_t)table->items[index].raw_size, index, &vote_base, &votes) && votes > best_votes) {
            if (best_script) xx_mem_free(best_script);
            best_script = script;
            best_size = (size_t)table->items[index].raw_size;
            best_index = index;
            best_base = vote_base;
            best_votes = votes;
        } else {
            xx_mem_free(script);
        }
    }
    xx_mem_free(spans);
    if (!best_script) return;
    *script_out = best_index;

    /* Every (start, end) pair naming a member under that base. */
    match_capacity = best_size < WISE_MAX_MATCHES ? best_size : WISE_MAX_MATCHES;
    matches = (wise_match *)xx_mem_alloc(match_capacity * sizeof(*matches));
    if (!matches) {
        xx_mem_free(best_script);
        return;
    }
    for (index = 0U; index + 8U <= best_size && match_count < match_capacity; ++index) {
        uint32_t start = xx_data_get_u32(best_script + index, 4, 0, false);
        uint32_t stop = xx_data_get_u32(best_script + index + 4U, 4, 0, false);
        size_t member;
        if (stop <= start) continue;
        member = wise_member_at(table, best_base + (int64_t)start);
        if (member >= table->count || member <= best_index || table->items[member].span != (int64_t)(stop - start)) continue;
        matches[match_count].at = index;
        matches[match_count].member = member;
        ++match_count;
    }

    /* The distance from the pair to the destination path. */
    xx_mem_zero(distance_votes, sizeof(distance_votes));
    for (index = 0U; index < match_count; ++index) {
        size_t step;
        for (step = WISE_NAME_DISTANCE_MIN; step < WISE_NAME_DISTANCE_MAX; ++step)
            if (wise_script_path(best_script, best_size, matches[index].at + step) != 0U) ++distance_votes[step];
    }
    {
        size_t step;
        uint32_t top = 0U;
        for (step = WISE_NAME_DISTANCE_MIN; step < WISE_NAME_DISTANCE_MAX; ++step) {
            uint32_t count = distance_votes[step];
            bool better = count > top;
            /* Ties: the Wise32 layout, then the Wise16 one. */
            if (count != 0U && count == top && (step == 40U || (step == 16U && distance != 40U))) better = true;
            if (better) {
                top = count;
                distance = step;
            }
        }
    }
    /* A stream installed twice ("%TEMP%\\%EULAFILE%" and
     * "%MAINDIR%\\Docs\\License.rtf") takes the name that ends in a real
     * file name; the first record wins otherwise. */
    /* A single vote (an installer with one file) is trusted only with the
     * path at one of the two measured distances. */
    if (best_votes < 2U && distance != 40U && distance != 16U) distance = 0U;
    for (pass = 0U; distance != 0U && pass < 2U; ++pass) {
        for (index = 0U; index < match_count; ++index) {
            wise_member *member = &table->items[matches[index].member];
            size_t at = matches[index].at + distance;
            size_t length;
            char *name;
            if (member->name) continue;
            length = wise_script_path(best_script, best_size, at);
            if (length == 0U || (pass == 0U && wise_path_ends_in_variable(best_script + at, length))) continue;
            name = wise_clean_path(best_script + at, length);
            if (!name) continue;
            /* A Wise patch stream (rebuilds the file from its installed
             * version) opens with 0x01 and the record's DOS date/time. */
            if (member->head_size >= 5U && member->head[0] == 1U && matches[index].at + 12U <= best_size &&
                xx_rt_memcmp(member->head + 1U, best_script + matches[index].at + 8U, 4U) == 0) {
                char *patch = xx_str_concat(name, ".Patch");
                xx_mem_free(name);
                if (!patch) continue;
                name = patch;
            }
            member->name = name;
            ++table->named;
        }
    }
    xx_mem_free(matches);
    xx_mem_free(best_script);
}

/* ---------------------------------------------------------------------- */
/* Behind a damaged stream                                                 */

static int wise_extent_compare(const void *left, const void *right, void *context)
{
    const wise_extent *a = (const wise_extent *)left;
    const wise_extent *b = (const wise_extent *)right;
    (void)context;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    if (a->path != b->path) return a->path ? -1 : 1;
    return a->end < b->end ? -1 : (a->end > b->end ? 1 : 0);
}

/* Could @p raw bytes come out of a stream of @p span bytes with its CRC? */
static bool wise_plausible_sizes(uint32_t span, uint32_t raw)
{
    return span >= 6U && (uint64_t)span <= (uint64_t)raw + raw / 64U + 68U && raw / 1040U <= span;
}

/* Every range in the script.  A file record has the decoded size 12 bytes
 * and the path 40 (Wise32) or 16 (0x1E header) bytes behind the range; the
 * other records have the size at 8 and nothing else to check, so a range
 * from them needs proof before it is used. */
static void wise_extents_read(wise_walk *walk, const uint8_t *script, size_t size, uint32_t installed)
{
    const size_t distance = walk->layout.path;
    size_t at, paths = 0U;
    for (at = 0U; at + 16U <= size && walk->extent_count < WISE_MAX_EXTENTS && paths < WISE_MAX_MATCHES; ++at) {
        uint32_t start = xx_data_get_u32(script + at, 4, 0, false);
        uint32_t end = xx_data_get_u32(script + at + 4U, 4, 0, false);
        uint32_t raw;
        wise_extent *extent;
        bool path = false;
        if (end <= start || end > installed) continue;
        raw = xx_data_get_u32(script + at + 12U, 4, 0, false);
        if (wise_plausible_sizes(end - start, raw)) {
            if (distance != WISE_PATH_NEAR) path = wise_script_path(script, size, at + WISE_PATH_FAR) != 0U;
            if (!path && distance != WISE_PATH_FAR) path = wise_script_path(script, size, at + WISE_PATH_NEAR) != 0U;
            ++paths;
        }
        if (!path) {
            raw = xx_data_get_u32(script + at + 8U, 4, 0, false);
            if (!wise_plausible_sizes(end - start, raw)) continue;
        }
        if (walk->extent_count == walk->extent_capacity) {
            size_t grown_capacity = walk->extent_capacity ? walk->extent_capacity * 2U : 256U;
            wise_extent *grown = (wise_extent *)xx_mem_realloc(walk->extents, grown_capacity * sizeof(*grown));
            if (!grown) break;
            walk->extents = grown;
            walk->extent_capacity = grown_capacity;
        }
        extent = &walk->extents[walk->extent_count++];
        extent->start = (int64_t)start;
        extent->end = (int64_t)end;
        extent->raw_size = raw;
        extent->path = path;
    }
    if (walk->extent_count != 0U) xx_sort_context(walk->extents, walk->extent_count, sizeof(*walk->extents), wise_extent_compare, NULL);
}

/* First range starting at or behind @p start (relative to the base). */
static size_t wise_extent_from(const wise_walk *walk, int64_t start)
{
    size_t low = 0U, high = walk->extent_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        if (walk->extents[middle].start < start) low = middle + 1U;
        else high = middle;
    }
    return low;
}

/* True when the header or a file record puts a stream at @p position. */
static bool wise_known_start(const wise_walk *walk, int64_t position)
{
    size_t index;
    for (index = 0U; index < walk->leading_count; ++index)
        if (walk->leading[index] == position) return true;
    if (walk->install < 0 || position < walk->install) return false;
    if (position == walk->install) return true;
    index = wise_extent_from(walk, position - walk->install);
    return index < walk->extent_count && walk->extents[index].start == position - walk->install && walk->extents[index].path;
}

/* Takes @p spent from what the walk may still decode. */
static void wise_walk_charge(wise_walk *walk, uint64_t spent)
{
    const uint64_t left = walk->budget - walk->decoded;
    walk->decoded += spent < left ? spent : left;
}

/* The stream at @p position, decoded and verified against its own CRC. */
static uint8_t *wise_load_stream(wise_walk *walk, int64_t position, size_t *size, xx_pd_struct *pd)
{
    wise_inflated result;
    wise_member member;
    bool ok;
    int pad;
    if (walk->decoded >= walk->budget) return NULL;
    ok = wise_window_inflate(&walk->window, position, WISE_FIRST_INPUT(WISE_SCRIPT_MAX), WISE_SCRIPT_MAX, &result, pd);
    wise_walk_charge(walk, (uint64_t)result.consumed + result.raw_size + WISE_ATTEMPT_COST);
    if (!ok) return NULL;
    pad = wise_find_crc(walk->window.device, walk->window.base, walk->window.limit, position + result.consumed, result.crc32, &walk->window);
    if (pad < 0) return NULL;
    xx_mem_zero(&member, sizeof(member));
    member.data_offset = position;
    member.packed_size = result.consumed;
    member.raw_size = result.raw_size;
    member.crc32 = result.crc32;
    member.method = 8U;
    *size = (size_t)result.raw_size;
    wise_walk_charge(walk, (uint64_t)result.consumed + result.raw_size);
    return wise_load_member(walk->window.device, walk->window.base, &member, pd);
}

/* Where the script's offsets count from, by the members read so far: the
 * base most ranges agree on, if one of its records has the member's decoded
 * size too.  -1 when there is none. */
static int64_t wise_install_by_vote(const wise_table *table, const uint8_t *script, size_t size, size_t script_index, uint32_t *votes)
{
    wise_span *spans = wise_table_spans(table);
    int64_t install = -1;
    size_t at;
    bool proved = false;
    *votes = 0U;
    if (!spans) return -1;
    if (wise_vote_base(table, spans, script, size, script_index, &install, votes)) {
        for (at = 0U; at + 16U <= size && !proved; ++at) {
            uint32_t start = xx_data_get_u32(script + at, 4, 0, false);
            uint32_t end = xx_data_get_u32(script + at + 4U, 4, 0, false);
            size_t member;
            if (end <= start) continue;
            member = wise_member_at(table, install + (int64_t)start);
            proved = member < table->count && table->items[member].span == (int64_t)(end - start) &&
                     (table->items[member].raw_size == xx_data_get_u32(script + at + 8U, 4, 0, false) ||
                      table->items[member].raw_size == xx_data_get_u32(script + at + 12U, 4, 0, false));
        }
    }
    xx_mem_free(spans);
    return proved ? install : -1;
}

/* With few members read the votes for the install base may be missing. */
static bool wise_map_wanted(const wise_walk *walk, const wise_table *table)
{
    return !walk->mapped || (walk->install < 0 && walk->end == 0 && table->count / 2U > walk->mapped_count);
}

static bool wise_stream_ok(wise_walk *walk, int64_t position, int64_t limit, int64_t *after, xx_pd_struct *pd);

/* Reads what the header and the script say about the chain.  @p position is
 * where the walk stands; every member before it is intact. */
static void wise_walk_map(wise_walk *walk, const wise_found *found, wise_table *table, int64_t position, xx_pd_struct *pd)
{
    xx_io_device *device = walk->window.device;
    const int64_t base = walk->window.base, total = walk->window.limit;
    uint8_t head[WISE_LAYOUT_HEAD];
    size_t head_size = total - found->overlay < (int64_t)sizeof(head) ? (size_t)(total - found->overlay) : sizeof(head);
    uint8_t *script = NULL;
    size_t script_size = 0U, index;
    uint32_t installed;
    uint64_t spent = 0U;
    bool known;
    walk->mapped = true;
    walk->mapped_count = table->count;
    walk->install = -1;
    walk->leading_count = 0U;
    walk->extent_count = 0U;
    walk->path_from = 0U;
    /* A header whose file size is this one belongs to it, even if one of
     * its stream sizes is damaged. */
    known = wise_read_at(device, base + found->overlay, head, head_size) && wise_layout_read(head, head_size, found->first - found->overlay, &walk->layout) &&
            ((walk->layout.exact && walk->layout.end == total) ||
             (walk->decoded < walk->budget && wise_layout_proved(&walk->window, &walk->layout, found->first, &spent, pd)));
    wise_walk_charge(walk, spent);
    if (!known) xx_mem_zero(&walk->layout, sizeof(walk->layout));
    table->dib_first = known && walk->layout.script == 1U;
    table->script_offset = -1;
    if (known) {
        int64_t at = found->first;
        walk->leading[walk->leading_count++] = at;
        for (index = 0U; index <= walk->layout.script + 1U && wise_range(total, at, walk->layout.spans[index]); ++index) {
            at += walk->layout.spans[index];
            walk->leading[walk->leading_count++] = at;
        }
        if (walk->layout.end <= found->first) walk->layout.end = 0;
        if (walk->leading_count > walk->layout.script) {
            table->script_offset = walk->leading[walk->layout.script];
            script = wise_load_stream(walk, walk->leading[walk->layout.script], &script_size, pd);
        }
        if (script && script_size < 16U) {
            xx_mem_free(script);
            script = NULL;
        }
        if (walk->layout.end != 0 && !script) {
            /* Without a word from the script the header's end counts only
             * as the file size, or where the walk stands. */
            walk->end = walk->layout.end;
            walk->end_proved = walk->layout.end == total || walk->layout.end == position;
        } else if (walk->layout.end != 0) {
            /* Both fields are right only if they meet at a stream. */
            int64_t install = walk->layout.end - (int64_t)xx_data_get_u32(script + WISE_SCRIPT_INSTALLED, 4, 0, false);
            if (install > walk->leading[walk->layout.script] && (install >= position || wise_member_at(table, install) < table->count)) {
                walk->install = install;
                walk->end = walk->layout.end;
                walk->end_proved = walk->layout.end == total || wise_member_at(table, install) < table->count ||
                                   (install > position && wise_stream_ok(walk, install, total, NULL, pd));
            } else if (walk->layout.end == total) {
                walk->end = total; /* that is no accident either */
                walk->end_proved = true;
            }
        }
    }
    if (walk->install < 0 && (walk->end == 0 || script || (known && table->count > walk->layout.script))) {
        /* No file size in the header, or the script has another idea of it:
         * let the members read so far vote. */
        size_t from = known ? walk->layout.script : 0U, to = known ? from + 1U : WISE_SCRIPT_CANDIDATES;
        uint32_t best = 0U;
        for (index = from; index < to && index < table->count && walk->decoded < walk->budget; ++index) {
            const wise_member *member = &table->items[index];
            uint8_t *data = member->raw_size >= 16U && member->extractable ? wise_load_member(device, base, member, pd) : NULL;
            int64_t install;
            uint32_t votes;
            if (!data) continue;
            wise_walk_charge(walk, (uint64_t)member->packed_size + member->raw_size + WISE_ATTEMPT_COST);
            install = wise_install_by_vote(table, data, (size_t)member->raw_size, index, &votes);
            if (install < 0 && known) {
                /* No installed stream read yet: perhaps the chain ends with
                 * the file. */
                int64_t guess = total - (int64_t)xx_data_get_u32(data + WISE_SCRIPT_INSTALLED, 4, 0, false);
                if (guess > member->data_offset && guess < total && (guess == position || wise_known_start(walk, guess) || wise_member_at(table, guess) < table->count))
                    install = guess;
            }
            if (install < 0 || (walk->install >= 0 && votes <= best)) {
                xx_mem_free(data);
                continue;
            }
            if (script) xx_mem_free(script);
            script = data;
            script_size = (size_t)member->raw_size;
            walk->install = install;
            best = votes;
            if (!known) table->script_offset = member->data_offset;
        }
    }
    if (walk->install >= 0 && script) {
        installed = xx_data_get_u32(script + WISE_SCRIPT_INSTALLED, 4, 0, false);
        wise_extents_read(walk, script, script_size, installed);
        /* The script's total counts if one of its ranges ends there, or a
         * file record lies beyond the walk. */
        for (index = 0U; index < walk->extent_count && walk->end == 0; ++index)
            if (walk->extents[index].end == (int64_t)installed || (walk->extents[index].path && walk->install + walk->extents[index].end > position)) {
                walk->end = walk->install + (int64_t)installed;
                walk->end_proved = true; /* a base the members voted for, and a script with its CRC */
            }
    }
    if (walk->end == 0 && script && walk->leading_count != 0U) {
        /* More installed data than there is room for: the file is cut, if
         * the field is the installed size, which one of the script's own
         * ranges shows by ending there.  (With an install base the loop
         * above has asked that already.) */
        installed = xx_data_get_u32(script + WISE_SCRIPT_INSTALLED, 4, 0, false);
        if (walk->install < 0 && walk->leading[walk->leading_count - 1U] + (int64_t)installed > total) {
            wise_extents_read(walk, script, script_size, installed);
            for (index = 0U; index < walk->extent_count && walk->end == 0; ++index)
                if (walk->extents[index].end == (int64_t)installed) walk->end = walk->leading[walk->leading_count - 1U] + (int64_t)installed;
            walk->extent_count = 0U; /* they count from a base nobody knows */
        }
    }
    if (script) xx_mem_free(script);
}

#if WISE_OPEN_VOLUME_QUIET
/* Is the stream at @p position, cut off by the end of the file, the one the
 * first floppy of a set ends with? */
static bool wise_open_volume(const wise_walk *walk, int64_t position)
{
    static const int32_t disks[] = {362496, 730112, 1213952, 1457664}; /* the space on an empty DOS floppy */
    const int64_t total = walk->window.limit;
    size_t index;
    bool disk = false;
    if (walk->layout.path != WISE_PATH_NEAR || walk->install < 0 || position < walk->install || total % WISE_SECTOR != 0) return false;
    for (index = 0U; index < sizeof(disks) / sizeof(disks[0]); ++index)
        if (total <= disks[index] && total > disks[index] - WISE_VOLUME_SLACK) disk = true;
    if (!disk) return false;
    index = wise_extent_from(walk, position - walk->install);
    return index < walk->extent_count && walk->extents[index].path && walk->extents[index].start == position - walk->install &&
           walk->extents[index].end > total - walk->install;
}
#endif

/* True when a whole stream starts at @p position: it decodes and its CRC-32
 * follows before @p limit.  An empty stream ("03 00" and four zero bytes) is
 * no proof by itself, so the one behind it has to be good too. */
static bool wise_stream_ok(wise_walk *walk, int64_t position, int64_t limit, int64_t *after, xx_pd_struct *pd)
{
    unsigned step;
    for (step = 0U; step < 4U; ++step) {
        const uint64_t budget = walk->budget - walk->decoded;
        uint64_t left = budget < walk->search_left ? budget : walk->search_left, spent;
        wise_inflated result;
        bool ok;
        int pad;
        if (left == 0U || position >= limit || (pd && xx_pd_is_stopped(pd))) return false;
        ok = wise_window_inflate(&walk->window, position, limit - position, left < WISE_MEMBER_RAW_MAX ? left : WISE_MEMBER_RAW_MAX, &result, pd);
        spent = (uint64_t)result.consumed + result.raw_size + WISE_ATTEMPT_COST;
        walk->search_left -= spent < walk->search_left ? spent : walk->search_left;
        walk->decoded += spent < budget ? spent : budget;
        if (!ok) return false;
        pad = wise_find_crc(walk->window.device, walk->window.base, limit, position + result.consumed, result.crc32, &walk->window);
        if (pad < 0) return false;
        position += result.consumed + pad + 4;
        if (after) *after = position;
        if (result.raw_size != 0U || position == limit) return true;
    }
    return false;
}

/* Cheap test of the bytes where a stream might start; it turns down nearly
 * every position inside other data.  Stored: the length and its complement.
 * Dynamic: a complete code length code.  Fixed: the first symbols decode and
 * no match reaches back too far.  Whatever runs past @p size passes. */
static bool wise_plausible_stream(const uint8_t *data, size_t size, bool strict)
{
    const unsigned type = (data[0] >> 1U) & 3U;
    size_t bit, produced = 0U;
    unsigned step;
    if (type == 3U) return false;
    if (size >= 6U && data[0] == 3U && data[1] == 0U) return xx_data_get_u32(data + 2U, 4, 0, false) == 0U; /* an empty file */
    if (type == 0U) return size < 5U || (xx_data_get_u16(data + 1U, 2, 0, false) ^ xx_data_get_u16(data + 3U, 2, 0, false)) == 0xFFFFU;
    if (type == 2U) {
        uint32_t first, lengths, sum = 0U;
        if (size < 12U) return true;
        first = xx_data_get_u32(data, 4, 0, false);
        if (((first >> 3U) & 31U) > 29U || ((first >> 8U) & 31U) > 29U) return false;
        lengths = ((first >> 13U) & 15U) + 4U;
        for (bit = 17U; lengths != 0U; --lengths, bit += 3U) {
            unsigned length = ((unsigned)xx_data_get_u16(data + bit / 8U, 2, 0, false) >> (bit % 8U)) & 7U;
            if (length != 0U) sum += 128U >> length;
        }
        return sum == 128U;
    }
    bit = 3U;
    for (step = 0U; step < WISE_PROBE_SYMBOLS; ++step) {
        uint32_t next, code, length, distance, extra;
        if (bit / 8U + 8U > size) return true;
        next = xx_data_get_u32(data + bit / 8U, 4, 0, false) >> (bit % 8U);
        /* Huffman codes come with their first bit on top. */
        code = ((next & 0x55U) << 1U) | ((next >> 1U) & 0x55U);
        code = ((code & 0x33U) << 2U) | ((code >> 2U) & 0x33U);
        code = ((code & 0x0FU) << 4U) | ((code >> 4U) & 0x0FU);
        if (code >= 0xC8U || (code >= 0x30U && code < 0xC0U)) { /* a literal */
            bit += code >= 0xC8U ? 9U : 8U;
            ++produced;
            continue;
        }
        bit += code < 0x30U ? 7U : 8U;
        code = code < 0x30U ? code >> 1U : code - 0xC0U + 24U; /* the symbol less 256 */
        /* The end of the block: a whole stream of less than four bytes, or
         * a block followed by others, is rare at random positions but no
         * proof of anything; only a search inside known bounds takes it. */
        if (code == 0U) return !strict || (produced >= 4U && (data[0] & 1U) != 0U);
        if (code > 29U) return false;
        --code;
        next = xx_data_get_u32(data + bit / 8U, 4, 0, false) >> (bit % 8U);
        if (code < 8U || code == 28U) {
            extra = 0U;
            length = code < 8U ? 3U + code : 258U;
        } else {
            extra = code / 4U - 1U;
            length = 3U + ((4U + code % 4U) << extra) + (next & ((1U << extra) - 1U));
        }
        bit += extra + 5U;
        next >>= extra;
        code = ((next & 1U) << 4U) | ((next & 2U) << 2U) | (next & 4U) | ((next & 8U) >> 2U) | ((next & 16U) >> 4U);
        if (code > 29U) return false;
        next = xx_data_get_u32(data + bit / 8U, 4, 0, false) >> (bit % 8U);
        if (code < 4U) {
            extra = 0U;
            distance = 1U + code;
        } else {
            extra = code / 2U - 1U;
            distance = 1U + ((2U + (code & 1U)) << extra) + (next & ((1U << extra) - 1U));
        }
        if (distance > produced) return false;
        bit += extra;
        produced += length;
    }
    return true;
}

static bool wise_looks_like_stream(wise_walk *walk, int64_t position)
{
    uint8_t bytes[WISE_PEEK], out[8];
    const int64_t room = walk->window.limit - position;
    const size_t available = room < (int64_t)sizeof(bytes) ? (size_t)room : sizeof(bytes);
    size_t produced = 0U;
    return room > 4 && wise_read_at(walk->window.device, walk->window.base + position, bytes, available) && wise_plausible_stream(bytes, available, true) &&
           wise_quick_peek(bytes, available, out, &produced) && produced != 0U;
}

/* What wise_walk_scan wants behind the verified stream it looks for. */
#define WISE_SCAN_ANY 0U   /* another stream, or one that opens well, or @p to, or the chain end */
#define WISE_SCAN_WHOLE 1U /* only verified streams, up to @p to exactly */
#define WISE_SCAN_PAIR 2U  /* a verified stream, or the end of the file */

/* Tests every position of [from, to) for a verified stream followed by what
 * @p mode asks.  Returns its start, 0 when there is none or the effort is
 * used up. */
static int64_t wise_walk_scan(wise_walk *walk, int64_t from, int64_t to, int64_t limit, unsigned mode, xx_pd_struct *pd)
{
    wise_window *window = &walk->window;
    int64_t position;
    for (position = from; position < to && walk->scan_left != 0U && walk->search_left != 0U; ++position) {
        int64_t window_end = window->start + (int64_t)window->size, after = 0;
        --walk->scan_left;
        if ((position & 0xFFFF) == 0 && pd && xx_pd_is_stopped(pd)) return 0;
        if (position < window->start || position >= window_end || (window_end - position < WISE_PROBE_BYTES && window_end < window->limit)) {
            if (!wise_window_load(window, position)) return 0;
            window_end = window->start + (int64_t)window->size;
        }
        if (!wise_plausible_stream(window->buffer + (size_t)(position - window->start), (size_t)(window_end - position), mode != WISE_SCAN_WHOLE)) continue;
        if (!wise_stream_ok(walk, position, limit, &after, pd)) continue;
        if (mode == WISE_SCAN_WHOLE) {
            while (after < to && wise_stream_ok(walk, after, limit, &after, pd)) {}
            if (after == to) return position;
            continue;
        }
        if (mode == WISE_SCAN_PAIR) {
            if (after == walk->window.limit || wise_stream_ok(walk, after, limit, NULL, pd)) return position;
            continue;
        }
        if (after == to || after == limit || wise_known_start(walk, after) || wise_stream_ok(walk, after, limit, NULL, pd)) return position;
        if (wise_looks_like_stream(walk, after)) return position; /* damaged too, but it opens well */
    }
    return 0;
}

/* Does the header or a record of the script give the stream at @p position
 * exactly this end?  (0, x) turns up in scripts as something else than a
 * range, so there only a file record counts. */
static bool wise_described(const wise_walk *walk, int64_t position, int64_t next)
{
    size_t index;
    if (walk->install >= 0 && position >= walk->install) {
        const int64_t start = position - walk->install;
        for (index = wise_extent_from(walk, start); index < walk->extent_count && walk->extents[index].start == start; ++index)
            if (walk->extents[index].end == next - walk->install && (walk->extents[index].path || start != 0)) return true;
        return false;
    }
    for (index = 0U; index < walk->layout.count; ++index)
        if (walk->layout.spans[index] == next - position) return true;
    return false;
}

/* The damaged stream at @p position ends at @p next by its own decode.  The
 * decoder may have run over the real end and through the streams behind it;
 * then those are intact up to @p next, and the first of them is taken. */
static void wise_gap_to(wise_walk *walk, int64_t position, int64_t next, uint64_t raw_size, wise_gap *gap, xx_pd_struct *pd)
{
    int64_t split = wise_described(walk, position, next) ? 0 : wise_walk_scan(walk, position + 1, next, next, WISE_SCAN_WHOLE, pd);
    gap->next = split != 0 ? split : next;
    gap->raw_size = split != 0 ? 0U : raw_size;
}

/* Finds where the chain goes on behind the damaged stream at @p position.
 * @p result is its decode, @p decoded whether that came to an end. */
static void wise_resume(wise_walk *walk, const wise_found *found, wise_table *table, int64_t position, const wise_inflated *result, bool decoded, wise_gap *gap,
                        xx_pd_struct *pd)
{
    const int64_t total = walk->window.limit;
    int64_t end, limit, start, bound, unproved = 0, likely = 0;
    uint64_t unproved_raw = 0U;
    size_t index;
    xx_mem_zero(gap, sizeof(*gap));
    if (wise_map_wanted(walk, table)) wise_walk_map(walk, found, table, position, pd);
    end = walk->end;
    if (end != 0 && position >= end) {
        /* Proved by the map, or since then by the walk: a member at the
         * script's install base, or a verified member that ends exactly
         * there.  Members read behind it would contradict it. */
        const wise_member *last = table->count != 0U ? &table->items[table->count - 1U] : NULL;
        const bool proved = walk->end_proved || (walk->install >= 0 && wise_member_at(table, walk->install) < table->count) ||
                            (position == end && last && (last->extractable || walk->end_met) && last->data_offset + last->span == end);
        if (proved && (!last || last->data_offset < end)) return;
        end = 0; /* the chain goes on behind a word nothing proves: as if nothing told */
    }
#if WISE_OPEN_VOLUME_QUIET
    if (result->cut && wise_open_volume(walk, position)) return;
#endif
    limit = end != 0 && end < total ? end : total;
    start = walk->install >= 0 ? position - walk->install : -1; /* negative: one of the installer's own streams, or unknown */

    /* The file record of this very stream. */
    for (index = start >= 0 ? wise_extent_from(walk, start) : walk->extent_count;
         index < walk->extent_count && walk->extents[index].start == start && walk->extents[index].path; ++index) {
        const wise_extent *extent = &walk->extents[index];
        int64_t next = walk->install + extent->end;
        if (next > total) { /* cut off by the end of the file */
            if (unproved != 0) continue;
            gap->next = total;
            gap->span = extent->end - extent->start;
            gap->raw_size = extent->raw_size;
            gap->rest = true;
            return;
        }
        if (next > limit) continue;
        if (next == limit || wise_known_start(walk, next) || wise_stream_ok(walk, next, limit, NULL, pd)) {
            gap->next = next;
            gap->raw_size = extent->raw_size;
            if (next == end) walk->end_met = true;
            return;
        }
        if (unproved == 0) {
            unproved = next;
            unproved_raw = extent->raw_size;
        }
    }
    /* The end the decoder reached. */
    if (decoded) {
        uint8_t zero[3] = {1U, 1U, 1U};
        const int64_t at = position + result->consumed;
        int pad;
        if (limit - at >= 3 && !wise_read_at(walk->window.device, walk->window.base + at, zero, sizeof(zero))) zero[0] = 1U;
        for (pad = 0; pad <= 3 && at + pad + 4 <= limit; ++pad) {
            const int64_t next = at + pad + 4;
            if (pad != 0 && zero[pad - 1] != 0U) break;
            if (next == limit || wise_known_start(walk, next) || wise_stream_ok(walk, next, limit, NULL, pd)) {
                wise_gap_to(walk, position, next, result->raw_size, gap, pd);
                if (next == end) walk->end_met = true;
                return;
            }
            /* Damaged as well, perhaps, but it looks like a stream. */
            if (likely == 0 && wise_looks_like_stream(walk, next)) likely = next;
        }
    }
    if (unproved != 0) {
        gap->next = unproved;
        gap->raw_size = unproved_raw;
        return;
    }
    /* The installer's own streams, by the header. */
    if (walk->install < 0 ? table->count < WISE_LAYOUT_SPANS : start < 0) {
        for (index = 0U; index + 1U < walk->leading_count; ++index)
            if (walk->leading[index] == position && walk->leading[index + 1U] > position && walk->leading[index + 1U] <= limit) {
                gap->next = walk->leading[index + 1U];
                if (gap->next == end) walk->end_met = true;
                return;
            }
        for (index = 0U; index < walk->layout.count; ++index) {
            const int64_t next = position + walk->layout.spans[index];
            if (walk->layout.spans[index] < 6 || next > limit) continue;
            if (next == limit || next == walk->install || wise_stream_ok(walk, next, limit, NULL, pd)) {
                gap->next = next;
                if (next == end) walk->end_met = true;
                return;
            }
        }
    }
    if (end == 0) {
        /* Nothing tells how long the chain is. */
        bool evidence = walk->gaps || table->count == 0U || result->raw_size >= WISE_EVIDENCE_BROKEN || (decoded && result->raw_size >= WISE_EVIDENCE_RAW) ||
                        (result->cut && result->consumed >= WISE_EVIDENCE_CUT);
        for (index = 0U; index < walk->leading_count && index < walk->layout.script + 2U; ++index)
            if (walk->leading[index] == position) evidence = true; /* the header has this one */
        if (evidence && likely != 0) {
            wise_gap_to(walk, position, likely, result->raw_size, gap, pd);
        } else if (evidence) {
            gap->next = wise_walk_scan(walk, position + 1, total, total, WISE_SCAN_ANY, pd);
            if (gap->next == 0) {
                gap->next = total;
                gap->rest = true;
            }
        } else {
            /* Data behind the chain holds no two streams with their CRC in
             * a row; a damaged member followed by more of the chain does. */
            gap->next = wise_walk_scan(walk, position + 1, total, total, WISE_SCAN_PAIR, pd);
        }
        return;
    }
    /* The next start that is described; streams that are not may lie before
     * it. */
    bound = limit;
    if (walk->install > position) {
        if (walk->install < bound) bound = walk->install;
    } else if (start >= 0) {
        index = wise_extent_from(walk, start + 1);
        if (index < walk->path_from) index = walk->path_from; /* the walk only goes forward */
        while (index < walk->extent_count && !walk->extents[index].path) ++index;
        walk->path_from = index;
        if (index < walk->extent_count && walk->install + walk->extents[index].start < bound) bound = walk->install + walk->extents[index].start;
        /* The ranges of the other records, the nearest end first. */
        for (index = wise_extent_from(walk, start); index < walk->extent_count && walk->extents[index].start == start; ++index) {
            const int64_t next = walk->install + walk->extents[index].end;
            if (walk->extents[index].path || next > bound) continue;
            if (next == bound || wise_stream_ok(walk, next, limit, NULL, pd)) {
                wise_gap_to(walk, position, next, walk->extents[index].raw_size, gap, pd);
                return;
            }
        }
    }
    if (likely != 0 && likely <= bound) {
        wise_gap_to(walk, position, likely, result->raw_size, gap, pd);
        return;
    }
    gap->next = wise_walk_scan(walk, position + 1, bound, limit, WISE_SCAN_ANY, pd);
    if (gap->next != 0) return;
    gap->next = bound;
    gap->rest = bound == limit;
}

/* Lists the bytes from @p position to the gap's end as one member that
 * cannot be extracted. */
static bool wise_add_damaged(const wise_walk *walk, wise_table *table, int64_t position, const wise_gap *gap, const wise_inflated *result)
{
    const int64_t stored = gap->next - position;
    wise_member *member = wise_table_add(table);
    uint8_t bytes[WISE_PEEK];
    if (!member) return false;
    member->header_offset = position;
    member->data_offset = position;
    member->packed_size = stored > 4 && !gap->rest ? stored - 4 : stored;
    member->span = gap->span != 0 ? gap->span : stored;
    member->raw_size = gap->raw_size;
    member->method = 8U;
    member->extractable = false;
    table->damaged = true;
    if (stored > 4 && !gap->rest && wise_read_at(walk->window.device, walk->window.base + gap->next - 4, bytes, 4U)) member->crc32 = xx_data_get_u32(bytes, 4, 0, false);
    xx_rt_memcpy(member->head, result->head, sizeof(member->head));
    member->head_size = result->head_size;
    if (member->head_size == 0U && stored > 0) {
        size_t available = stored < (int64_t)sizeof(bytes) ? (size_t)stored : sizeof(bytes), produced = 0U;
        if (wise_read_at(walk->window.device, walk->window.base + position, bytes, available) && wise_quick_peek(bytes, available, member->head, &produced))
            member->head_size = (uint8_t)produced;
    }
    table->truncated = true;
    return true;
}

/* The walk came to the end of the file.  If the chain is longer than that,
 * one more record says so. */
static bool wise_chain_cut(wise_walk *walk, const wise_found *found, wise_table *table, xx_pd_struct *pd)
{
    const int64_t total = walk->window.limit;
    wise_gap gap;
    wise_inflated none;
    if (!walk->mapped) {
        uint8_t head[WISE_LAYOUT_HEAD];
        wise_layout layout;
        size_t size = total - found->overlay < (int64_t)sizeof(head) ? (size_t)(total - found->overlay) : sizeof(head);
        if (wise_read_at(walk->window.device, walk->window.base + found->overlay, head, size) &&
            wise_layout_read(head, size, found->first - found->overlay, &layout) && layout.exact && layout.end != 0 && layout.end <= total)
            return true;
    }
    if (wise_map_wanted(walk, table)) wise_walk_map(walk, found, table, total, pd);
    /* A known end decides alone; without one, fewer streams than the
     * installer's own ones mean the file is cut. */
    if ((walk->end != 0 ? walk->end <= total : (walk->layout.count == 0U || table->count >= walk->layout.script + 2U)) || table->count >= WISE_MAX_MEMBERS) return true;
    xx_mem_zero(&none, sizeof(none));
    xx_mem_zero(&gap, sizeof(gap));
    gap.next = total;
    gap.rest = true;
    if (walk->install >= 0 && walk->install <= total) {
        size_t index = wise_extent_from(walk, total - walk->install);
        if (index < walk->extent_count && walk->extents[index].start == total - walk->install && walk->extents[index].path) {
            gap.span = walk->extents[index].end - walk->extents[index].start;
            gap.raw_size = walk->extents[index].raw_size;
        }
    }
    return wise_add_damaged(walk, table, total, &gap, &none);
}

/* ---------------------------------------------------------------------- */
/* Native walk                                                             */

static bool wise_native_walk(xx_io_device *device, int64_t base, const wise_found *found, wise_table *table, xx_pd_struct *pd)
{
    wise_walk walk;
    const int64_t total = found->total;
    int64_t position = found->first;
    bool ok = true, ended = false;
    xx_mem_zero(&walk, sizeof(walk));
    walk.window.device = device;
    walk.window.base = base;
    walk.window.limit = total;
    walk.window.capacity = xx_get_file_buffer_size();
    if (walk.window.capacity < 2 * 1024 * 1024) walk.window.capacity = 2 * 1024 * 1024;
    walk.window.buffer = (uint8_t *)xx_mem_alloc(walk.window.capacity);
    if (!walk.window.buffer) return false;
    /* Everything decoded while walking, capped far above any real
     * installer (the corpus peaks at 8x its file size) so that a chain of
     * DEFLATE bombs cannot keep the walk busy for long. */
    walk.budget = (uint64_t)total * WISE_WALK_RATIO + WISE_WALK_EXTRA;
    walk.search_left = (uint64_t)total * WISE_SEARCH_RATIO + WISE_SEARCH_EXTRA;
    walk.scan_left = WISE_SEARCH_POSITIONS;
    table->script_offset = -1;
    while (position < total) {
        const uint64_t left = walk.budget - walk.decoded;
        wise_inflated result;
        wise_member *member;
        bool decoded;
        int pad = -1;
        if (pd && xx_pd_is_stopped(pd)) {
            ok = false;
            break;
        }
        if (table->count + 1U >= WISE_MAX_MEMBERS) {
            /* The list is full: its last place stands for the rest. */
            wise_gap gap;
            wise_inflated none;
            xx_mem_zero(&gap, sizeof(gap));
            xx_mem_zero(&none, sizeof(none));
            gap.next = total;
            gap.rest = true;
            table->truncated = true;
            ended = true;
            if (!wise_add_damaged(&walk, table, position, &gap, &none)) ok = false;
            break;
        }
        decoded = wise_window_inflate(&walk.window, position, INT64_MAX, left < WISE_MEMBER_RAW_MAX ? left : WISE_MEMBER_RAW_MAX, &result, pd);
        if (decoded) {
            walk.decoded += result.raw_size;
            pad = wise_find_crc(device, base, total, position + result.consumed, result.crc32, &walk.window);
        }
        if (pad < 0) {
            wise_gap gap;
            /* A failed decode may read to the end of the file, and the
             * next one may cover the same bytes: every attempt counts. */
            wise_walk_charge(&walk, (uint64_t)result.consumed + (decoded ? 0U : result.raw_size) + WISE_ATTEMPT_COST);
            table->truncated = true;
            if (pd && xx_pd_is_stopped(pd)) {
                ok = false;
                break;
            }
            if ((!decoded && result.over_limit && walk.decoded != 0U) || walk.decoded >= walk.budget) {
                /* The decode budget (not the data) stopped the walk: list
                 * the rest of the chain as one record that cannot be
                 * extracted, so the short listing shows up as a failed
                 * record instead of silently missing members. */
                xx_mem_zero(&gap, sizeof(gap));
                gap.next = total;
                gap.rest = true;
                table->budget_stop = true;
            } else {
                wise_resume(&walk, found, table, position, &result, decoded, &gap, pd);
            }
            if ((pd && xx_pd_is_stopped(pd)) || (gap.next != 0 && !wise_add_damaged(&walk, table, position, &gap, &result))) {
                ok = false;
                break;
            }
            if (gap.next != 0) {
                position = gap.next;
                walk.gaps = true;
            }
            ended = gap.next == 0 || gap.rest;
            if (ended) break;
            continue;
        }
        member = wise_table_add(table);
        if (!member) {
            ok = false;
            break;
        }
        member->header_offset = position;
        member->header_size = 0;
        member->data_offset = position;
        member->packed_size = result.consumed;
        member->span = result.consumed + pad + 4;
        member->raw_size = result.raw_size;
        member->crc32 = result.crc32;
        member->method = 8U;
        xx_rt_memcpy(member->head, result.head, sizeof(member->head));
        member->head_size = result.head_size;
        position += member->span;
    }
    if (ok && !ended && table->count != 0U && !wise_chain_cut(&walk, found, table, pd)) ok = false;
    /* Stopped in there, the table may lack the record that says cut. */
    if (pd && xx_pd_is_stopped(pd)) ok = false;
    if (walk.extents) xx_mem_free(walk.extents);
    xx_mem_free(walk.window.buffer);
    table->chain_end = position;
    /* wise_locate has proved one stream of the chain. */
    if (ok && table->count == 0U) ok = false;
    return ok;
}

/* ---------------------------------------------------------------------- */
/* Unique names                                                            */

/* Names are UTF-8 made from Windows-1252 bytes (or ASCII), and NTFS
 * compares them case-insensitively: fold every letter of that repertoire
 * to upper case (a-z, U+00E0..U+00FE except U+00F7, and the cp1252 pairs
 * s/z caron, oe and y diaeresis).  Returns the next folded code point and
 * advances @p text; a malformed sequence is taken byte by byte. */
static uint32_t wise_fold_next(const char **text)
{
    const unsigned char *at = (const unsigned char *)*text;
    uint32_t code = at[0];
    size_t length = 1U;
    if (code >= 0xC0U && code < 0xE0U && (at[1] & 0xC0U) == 0x80U) {
        code = ((code & 0x1FU) << 6U) | (at[1] & 0x3FU);
        length = 2U;
    } else if (code >= 0xE0U && code < 0xF0U && (at[1] & 0xC0U) == 0x80U && (at[2] & 0xC0U) == 0x80U) {
        code = ((code & 0x0FU) << 12U) | ((uint32_t)(at[1] & 0x3FU) << 6U) | (at[2] & 0x3FU);
        length = 3U;
    }
    *text += length;
    if (code >= 'a' && code <= 'z') return code - 0x20U;
    if (code >= 0xE0U && code <= 0xFEU && code != 0xF7U) return code - 0x20U;
    switch (code) {
        case 0xFFU: return 0x0178U;
        case 0x0161U: return 0x0160U;
        case 0x0153U: return 0x0152U;
        case 0x017EU: return 0x017DU;
        default: return code;
    }
}

/* "dir/name.ext" -> "dir/name_<number>.ext" (plus "_<pass>" later). */
static char *wise_renamed(const char *name, size_t number, unsigned pass)
{
    char suffix[48];
    size_t suffix_length, length = xx_rt_strlen(name), component = 0U;
    size_t insert, index;
    char *result;
    if (pass > 1U) (void)xx_rt_snprintf(suffix, sizeof(suffix), "_%u_%u", (unsigned)number, pass);
    else (void)xx_rt_snprintf(suffix, sizeof(suffix), "_%u", (unsigned)number);
    suffix_length = xx_rt_strlen(suffix);
    for (index = 0U; index < length; ++index)
        if (name[index] == '/') component = index + 1U;
    insert = length;
    for (index = length; index > component + 1U; --index)
        if (name[index - 1U] == '.') {
            insert = index - 1U;
            break;
        }
    result = (char *)xx_mem_alloc(length + suffix_length + 1U);
    if (!result) return NULL;
    xx_rt_memcpy(result, name, insert);
    xx_rt_memcpy(result + insert, suffix, suffix_length);
    xx_rt_memcpy(result + insert + suffix_length, name + insert, length - insert);
    result[length + suffix_length] = 0;
    return result;
}

/* Folded order of two names: equal exactly when NTFS would treat them as
 * the same name (see wise_fold_next).  Any consistent total order does. */
static int wise_name_order(const char *left, const char *right)
{
    for (;;) {
        uint32_t a, b;
        if (*left == 0 || *right == 0) return (*left != 0) - (*right != 0);
        a = wise_fold_next(&left);
        b = wise_fold_next(&right);
        if (a != b) return a < b ? -1 : 1;
    }
}

/* 64-bit FNV-1a over the folded code points, plus their count. */
static uint64_t wise_name_key(const char *name, uint32_t *points)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    uint32_t count = 0U;
    while (*name) {
        uint32_t code = wise_fold_next(&name);
        hash = (hash ^ (code & 0xFFU)) * UINT64_C(1099511628211);
        hash = (hash ^ (code >> 8U)) * UINT64_C(1099511628211);
        ++count;
    }
    *points = count;
    return hash;
}

typedef struct wise_dedupe_s {
    const wise_member *items;
    const uint64_t *hash;
    const uint32_t *points;
} wise_dedupe;

/* (hash, length, index): only integers, so the sort costs O(n log n)
 * whatever the names are; equal names end up next to each other. */
#include "xx_sort_wise_installation_system_wise_key_compare.inc"

/* True for a component shaped like an NTFS 8.3 short-name alias
 * ("LONGFI~1.TXT"): a stem of 3..8 bytes ending in '~' and digits, at most
 * one dot and an extension of at most 3 bytes.  On a volume with short
 * names such a member would open the file of an earlier member. */
static bool wise_is_alias83(const char *segment, size_t length)
{
    size_t dot = length, index, stem;
    for (index = 0U; index < length; ++index)
        if (segment[index] == '.') {
            if (dot != length) return false;
            dot = index;
        }
    stem = dot;
    if (stem < 3U || stem > 8U || (dot < length && length - dot - 1U > 3U)) return false;
    index = stem;
    while (index > 0U && segment[index - 1U] >= '0' && segment[index - 1U] <= '9') --index;
    return index < stem && index >= 2U && segment[index - 1U] == '~';
}

/* Gives member @p index the name "<original>_<index>[_<attempt>]"; after
 * WISE_RENAME_PASSES attempts (or in the last round) it is not written. */
static bool wise_rename_member(wise_table *table, char **original, uint8_t *attempts, size_t index, bool last)
{
    wise_member *member = &table->items[index];
    char *renamed;
    if (last || attempts[index] >= WISE_RENAME_PASSES) {
        member->extractable = false;
        attempts[index] = WISE_DEDUPE_DROPPED;
        return true;
    }
    if (!original[index]) original[index] = member->name;
    renamed = wise_renamed(original[index], index, ++attempts[index]);
    if (!renamed) return false;
    if (member->name != original[index]) xx_mem_free(member->name);
    member->name = renamed;
    return true;
}

/* Every written member gets a name no other one has, compared the way
 * NTFS compares (case-insensitive): the lowest index keeps the name, a
 * later one becomes "name_<index>.ext" (then "_<index>_2", "_<index>_3"),
 * and one that still clashes is not written.  A last component in 8.3
 * alias form is renamed the same way; a member with such a directory
 * component is not written.
 *
 * Each round sorts the member indices by (hash, length, index) with
 * integer compares, then walks every run of equal keys in index order,
 * comparing a member only with the run's distinct names so far.  Equal
 * names cost one compare each; a run with more than WISE_DEDUPE_REPS
 * distinct names (a forged hash multicollision) is sorted by name instead.
 * No input can make this worse than O(n log n) name compares per round. */
static bool wise_make_unique(wise_table *table)
{
    size_t count = table->count, index, round;
    uint32_t *order = NULL, *points = NULL;
    uint64_t *hash = NULL;
    uint8_t *attempts = NULL;
    char **original = NULL;
    wise_dedupe d;
    bool ok = false;
    if (count == 0U) return true;
    order = (uint32_t *)xx_mem_alloc(count * sizeof(*order));
    points = (uint32_t *)xx_mem_alloc(count * sizeof(*points));
    hash = (uint64_t *)xx_mem_alloc(count * sizeof(*hash));
    attempts = (uint8_t *)xx_mem_calloc(count, 1U);
    original = (char **)xx_mem_calloc(count, sizeof(*original));
    if (!order || !points || !hash || !attempts || !original) goto done;
    d.items = table->items;
    d.hash = hash;
    d.points = points;

    for (index = 0U; index < count; ++index) {
        const char *name = table->items[index].name;
        size_t start = 0U, at;
        for (at = 0U;; ++at) {
            if (name[at] != '/' && name[at] != 0) continue;
            if (wise_is_alias83(name + start, at - start)) {
                if (name[at] != 0) {
                    table->items[index].extractable = false;
                    attempts[index] = WISE_DEDUPE_DROPPED;
                } else if (!wise_rename_member(table, original, attempts, index, false)) {
                    goto done;
                }
                break;
            }
            if (name[at] == 0) break;
            start = at + 1U;
        }
    }

    for (round = 0U; round <= WISE_RENAME_PASSES; ++round) {
        bool last = round == WISE_RENAME_PASSES, clash = false;
        size_t live = 0U, run;
        for (index = 0U; index < count; ++index) {
            if (attempts[index] == WISE_DEDUPE_DROPPED) continue;
            hash[index] = wise_name_key(table->items[index].name, &points[index]);
            order[live++] = (uint32_t)index;
        }
        xx_sort_context(order, live, sizeof(*order), wise_key_compare, &d);
        for (run = 0U; run < live;) {
            size_t end = run + 1U, reps[WISE_DEDUPE_REPS], used = 0U, at;
            bool sorted = false;
            while (end < live && hash[order[end]] == hash[order[run]] && points[order[end]] == points[order[run]]) ++end;
            if (end - run < 2U) {
                run = end;
                continue;
            }
            /* The run is in index order: the first of each name keeps it. */
            for (at = run; at < end && !sorted; ++at) {
                size_t rep;
                for (rep = 0U; rep < used; ++rep)
                    if (wise_name_order(table->items[order[reps[rep]]].name, table->items[order[at]].name) == 0) break;
                if (rep == used) {
                    if (used == WISE_DEDUPE_REPS) sorted = true;
                    else reps[used++] = at;
                }
            }
            if (sorted) {
                size_t keep = run;
                xx_sort_context(order + run, end - run, sizeof(*order), wise_run_compare, &d);
                for (at = run + 1U; at < end; ++at) {
                    if (wise_name_order(table->items[order[keep]].name, table->items[order[at]].name) != 0) {
                        keep = at;
                        continue;
                    }
                    clash = true;
                    if (!wise_rename_member(table, original, attempts, order[at], last)) goto done;
                }
            } else {
                for (at = run; at < end; ++at) {
                    size_t rep;
                    for (rep = 0U; rep < used && reps[rep] < at; ++rep)
                        if (wise_name_order(table->items[order[reps[rep]]].name, table->items[order[at]].name) == 0) break;
                    if (rep == used || reps[rep] >= at) continue;
                    clash = true;
                    if (!wise_rename_member(table, original, attempts, order[at], last)) goto done;
                }
            }
            run = end;
        }
        if (!clash) break;
    }
    ok = true;
done:
    if (original) {
        for (index = 0U; index < count; ++index)
            if (original[index] && original[index] != table->items[index].name) xx_mem_free(original[index]);
        xx_mem_free(original);
    }
    if (order) xx_mem_free(order);
    if (points) xx_mem_free(points);
    if (hash) xx_mem_free(hash);
    if (attempts) xx_mem_free(attempts);
    return ok;
}

/* ---------------------------------------------------------------------- */
/* Parse                                                                   */

/* First decoded bytes of a PK-mode member, for naming. */
static void wise_pk_head(xx_io_device *device, int64_t base, wise_member *member)
{
    uint8_t peek[WISE_PEEK];
    size_t available = member->packed_size < (int64_t)sizeof(peek) ? (size_t)member->packed_size : sizeof(peek);
    size_t produced = 0U;
    if (available == 0U || !wise_read_at(device, base + member->data_offset, peek, available)) return;
    if (member->method == 0U) {
        produced = available < sizeof(member->head) ? available : sizeof(member->head);
        xx_rt_memcpy(member->head, peek, produced);
    } else if (!wise_quick_peek(peek, available, member->head, &produced)) {
        produced = 0U;
    }
    member->head_size = (uint8_t)produced;
}

/* With damage in the chain the fixed name goes by place, not by index: the
 * member where the header (or the vote) has the script, and if it can be
 * extracted, only when it starts as a script does. */
static size_t wise_damaged_script(const wise_table *table)
{
    size_t index = table->script_offset >= 0 ? wise_member_at(table, table->script_offset) : (table->count != 0U && wise_is_dib(&table->items[0])) ? 1U : 0U;
    const wise_member *member = index < table->count ? &table->items[index] : NULL;
    if (member && member->extractable && !(member->head_size >= 2U && member->head[1] == 0U && (member->head[0] & 0x05U) == 0x04U)) index = table->count;
    return index;
}

/* Some Wise 9 builds store the colour DIB with an uncompressed size 14 bytes
 * too large: the size of the BITMAPFILEHEADER the installer puts in front of
 * it when it writes the bitmap out.  The CRC covers the stored DIB only.  The
 * size is corrected when the whole stream decodes to exactly 14 bytes less
 * with the stored CRC. */
static void wise_pk_fix_dib_size(xx_io_device *device, int64_t base, wise_member *member, xx_pd_struct *pd)
{
    wise_inflated result;
    uint8_t *packed;
    bool exhausted = false;
    if (member->method != 8U || member->packed_size <= 0 || member->packed_size > (int64_t)WISE_FIRST_RAW_MAX || member->raw_size < 14U + 40U ||
        member->raw_size > WISE_FIRST_RAW_MAX * 4U)
        return;
    packed = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
    if (!packed) return;
    if (wise_read_at(device, base + member->data_offset, packed, (size_t)member->packed_size) &&
        wise_inflate_memory(packed, (size_t)member->packed_size, NULL, member->raw_size, &result, &exhausted, pd) && result.raw_size + 14U == member->raw_size &&
        result.crc32 == member->crc32 && result.consumed <= member->packed_size)
        member->raw_size = result.raw_size;
    xx_mem_free(packed);
}

static bool wise_parse(Abstractformat *format, wise_table **out, xx_pd_struct *pd)
{
    xx_wise_installation_system *archive = (xx_wise_installation_system *)format;
    wise_found found;
    wise_table *table;
    size_t index, script = 0U;
    bool ok;
    *out = NULL;
    if (archive && archive->payload_offset >= 0 && archive->overlay_offset >= 0) {
        found.overlay = archive->overlay_offset - format->base_address;
        found.first = archive->payload_offset - format->base_address;
        found.total = xx_io_total_size(format->device) - format->base_address;
        found.is_ne = archive->is_ne;
        found.pk_mode = archive->pk_mode;
    } else if (!wise_locate(format, &found, pd)) {
        return false;
    }
    table = (wise_table *)xx_mem_calloc(1U, sizeof(*table));
    if (!table) return false;
    table->refs = 1U;
    table->overlay = found.overlay;
    table->payload = found.first;
    table->is_ne = found.is_ne;
    table->pk_mode = found.pk_mode;
    if (found.pk_mode) {
        ok = wise_pk_walk(format->device, format->base_address, found.total, found.first, table, &table->chain_end, NULL);
        if (!ok) {
            while (table->count != 0U) {
                char *name = table->items[--table->count].name;
                if (name) xx_mem_free(name);
            }
            ok = wise_pk_mend(format->device, format->base_address, found.total, found.first, table, &table->chain_end, NULL, pd);
        }
        if (ok) {
            bool script_named = false;
            for (index = 0U; index < table->count; ++index) {
                wise_member *member = &table->items[index];
                char *clean = NULL;
                if (member->name) {
                    clean = wise_clean_path((const uint8_t *)member->name, xx_rt_strlen(member->name));
                    xx_mem_free(member->name);
                    member->name = clean;
                    if (clean) ++table->named;
                }
            }
            for (index = 0U; ok && index < table->count; ++index) {
                wise_member *member = &table->items[index];
                if (member->name) continue;
                wise_pk_head(format->device, format->base_address, member);
                /* Behind the longer header the colour DIB comes first, also
                 * when its own header is damaged. */
                if (index < 2U && (wise_is_dib(member) || (!member->extractable && index == 0U && found.first - found.overlay >= (int64_t)WISE_LAYOUT_HEAD))) {
                    member->name = wise_dup("WiseColors.dib");
                    if (member->extractable && wise_is_dib(member)) wise_pk_fix_dib_size(format->device, format->base_address, member, pd);
                } else if (index < 2U && !script_named) {
                    member->name = wise_dup("WiseScript.bin");
                    script_named = true;
                } else {
                    ok = wise_generic_name(member, index);
                }
                if (!member->name) ok = false;
            }
        }
    } else {
        ok = wise_native_walk(format->device, format->base_address, &found, table, pd);
        if (ok) {
            wise_names_from_script(format->device, format->base_address, table, &script, pd);
            if (script >= table->count) script = table->damaged ? wise_damaged_script(table) : wise_is_dib(&table->items[0]) ? 1U : 0U;
            for (index = 0U; ok && index < table->count; ++index) {
                wise_member *member = &table->items[index];
                if (member->name) continue;
                if (index == 0U && (wise_is_dib(member) || (table->damaged && table->dib_first && !member->extractable))) member->name = wise_dup("WiseColors.dib");
                else if (index == script) member->name = wise_dup("WiseScript.bin");
                else ok = wise_generic_name(member, index);
                if (!member->name) ok = false;
            }
        }
    }
    if (ok) ok = wise_make_unique(table);
    if (ok && (table->chain_end < found.total || table->budget_stop)) table->truncated = true;
    if (!ok || table->count == 0U) {
        wise_table_release(table);
        return false;
    }
    *out = table;
    return true;
}

/* ---------------------------------------------------------------------- */
/* Extraction                                                              */

static bool wise_unpack_member(xx_io_device *device, int64_t base, const wise_member *member, xx_io_device *destination, xx_pd_struct *pd)
{
    wise_inflated result = {0};
    if (!member->extractable) return false;
    if (member->method == 0U) {
        wise_sink sink;
        uint8_t *buffer;
        int64_t done = 0;
        size_t io_capacity = xx_get_file_buffer_size();
        bool ok = true;
        if ((uint64_t)member->packed_size != member->raw_size) return false;
        if (member->packed_size > 0 && (uint64_t)member->packed_size < io_capacity) io_capacity = (size_t)member->packed_size;
        buffer = (uint8_t *)xx_mem_alloc(io_capacity);
        if (!buffer) return false;
        wise_sink_init(&sink, destination, member->raw_size);
        while (ok && done < member->packed_size) {
            size_t chunk = (uint64_t)(member->packed_size - done) < io_capacity ? (size_t)(member->packed_size - done) : io_capacity;
            if (pd && xx_pd_is_stopped(pd)) ok = false;
            else if (!wise_read_at(device, base + member->data_offset + done, buffer, chunk) || wise_sink_write(&sink.device, buffer, chunk) != (ssize_t)chunk)
                ok = false;
            done += (int64_t)chunk;
        }
        xx_mem_free(buffer);
        return ok && sink.crc32 == member->crc32;
    }
    if (member->packed_size <= 0) return false;
    if (member->packed_size <= 256 * 1024 * 1024) {
        uint8_t *packed = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
        if (packed) {
            bool ok = false, exhausted = false;
            if (wise_read_at(device, base + member->data_offset, packed, (size_t)member->packed_size)) {
                ok = wise_inflate_memory(packed, (size_t)member->packed_size, destination, member->raw_size, &result, &exhausted, pd);
            }
            xx_mem_free(packed);
            if (ok) {
                return result.raw_size == member->raw_size && result.crc32 == member->crc32 && result.consumed <= member->packed_size;
            }
        }
    }
    if (!wise_inflate_device(device, base + member->data_offset, member->packed_size, destination, member->raw_size, &result, pd)) return false;
    return result.raw_size == member->raw_size && result.crc32 == member->crc32 && result.consumed <= member->packed_size;
}

static bool wise_set_record(xx_archive_record *record, int64_t base, const wise_member *member)
{
    bool ok;
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = base + member->header_offset;
    record->header_size = member->header_size;
    record->data_offset = base + member->data_offset;
    record->compressed_size = member->packed_size;
    ok = xx_archive_record_set_original_name(record, member->name) && xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)member->packed_size) &&
         xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, member->raw_size) &&
         xx_archive_record_set_meta_u64(record, XX_META_ID_CRC32, member->crc32) &&
         xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, member->method) &&
         xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, false);
    if (ok && member->has_time)
        ok = xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_TIME, member->dos_time) &&
             xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_DATE, member->dos_date);
    return ok;
}

static void wise_cursor_free(void *opaque)
{
    wise_cursor *cursor = (wise_cursor *)opaque;
    if (!cursor) return;
    wise_table_release(cursor->table);
    xx_mem_free(cursor);
}

/* The cached table (parsed by handle_base_info), or a fresh parse. */
static wise_table *wise_acquire(Abstractformat *format, xx_pd_struct *pd)
{
    xx_wise_installation_system *archive = (xx_wise_installation_system *)format;
    wise_table *table;
    if (!format) return NULL;
    if (archive->cache) {
        table = (wise_table *)archive->cache;
        ++table->refs;
        return table;
    }
    if (!wise_parse(format, &table, pd)) return NULL;
    return table;
}

/* ---------------------------------------------------------------------- */
/* Public API                                                              */

void xx_wise_installation_system_init(xx_wise_installation_system *archive, xx_io_device *device, int64_t base_address)
{
    if (!archive) return;
    xx_mem_zero(archive, sizeof(*archive));
    xx_format_init(&archive->format, device, base_address);
    archive->format.endian = XX_ENDIAN_LITTLE;
    archive->format.file_type = XX_WISE_INSTALLATION_SYSTEM_FILE_TYPE;
    archive->format.format_type = XX_TYPE_ARCHIVE;
    archive->format.is_archive = true;
    xx_format_set_mime_type(&archive->format, "application/x-wise-installer");
    xx_format_set_extension(&archive->format, "exe");
    archive->format.check_is_valid = xx_wise_installation_system_check_is_valid;
    archive->format.handle_base_info = xx_wise_installation_system_handle_base_info;
    archive->format.get_format_size = xx_wise_installation_system_get_format_size;
    archive->format.get_number_of_archive_records = xx_wise_installation_system_get_number_of_archive_records;
    archive->format.create_archive_records_reading = xx_wise_installation_system_create_archive_records_reading;
    archive->format.get_current_archive_record = xx_wise_installation_system_get_current_archive_record;
    archive->format.unpack_current_archive_record = xx_wise_installation_system_unpack_current_archive_record;
    archive->format.archive_record_move_to_next = xx_wise_installation_system_archive_record_move_to_next;
    archive->format.free_archive_records_reading = xx_wise_installation_system_free_archive_records_reading;
    archive->overlay_offset = -1;
    archive->payload_offset = -1;
    archive->chain_end = -1;
}

xx_wise_installation_system *xx_wise_installation_system_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_wise_installation_system, archive, xx_wise_installation_system_init, device, base_address)

void xx_wise_installation_system_destroy(xx_wise_installation_system *archive)
{
    if (!archive) return;
    if (archive->cache) {
        wise_table_release((wise_table *)archive->cache);
        archive->cache = NULL;
    }
    xx_format_cleanup_extra_parameters(&archive->format);
}

void xx_wise_installation_system_free(xx_wise_installation_system *archive)
{
    if (!archive) return;
    xx_wise_installation_system_destroy(archive);
    xx_mem_free(archive);
}

bool xx_wise_installation_system_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    xx_wise_installation_system *archive = (xx_wise_installation_system *)format;
    wise_found found;
    bool ok = wise_locate(format, &found, pd);
    if (ok && archive) {
        archive->overlay_offset = format->base_address + found.overlay;
        archive->payload_offset = format->base_address + found.first;
        archive->is_ne = found.is_ne;
        archive->pk_mode = found.pk_mode;
    }
    return ok;
}

bool xx_wise_installation_system_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    xx_wise_installation_system *archive;
    wise_table *table;
    if (!format) return false;
    archive = (xx_wise_installation_system *)format;
    if (archive->cache) {
        wise_table_release((wise_table *)archive->cache);
        archive->cache = NULL;
    }
    if (!wise_parse(format, &table, pd)) {
        format->is_valid = false;
        format->base_info_handled = false;
        format->format_size = -1;
        format->number_of_archive_records = 0U;
        return false;
    }
    archive->cache = table;
    archive->number_of_records = table->count;
    archive->overlay_offset = format->base_address + table->overlay;
    archive->payload_offset = format->base_address + table->payload;
    archive->chain_end = format->base_address + table->chain_end;
    archive->named_records = table->named;
    archive->is_ne = table->is_ne;
    archive->pk_mode = table->pk_mode;
    archive->truncated = table->truncated;
    format->number_of_archive_records = table->count;
    format->format_size = table->chain_end;
    format->overlay_offset = -1;
    format->overlay_size = 0;
    format->file_type = XX_WISE_INSTALLATION_SYSTEM_FILE_TYPE;
    format->format_type = XX_TYPE_ARCHIVE;
    format->is_archive = true;
    format->is_valid = true;
    format->base_info_handled = true;
    return true;
}

int64_t xx_wise_installation_system_get_format_size(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_wise_installation_system_handle_base_info(format, pd)) ? format->format_size : -1;
}

uint64_t xx_wise_installation_system_get_number_of_archive_records(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_wise_installation_system_handle_base_info(format, pd)) ? ((xx_wise_installation_system *)format)->number_of_records
                                                                                                             : 0U;
}

bool xx_wise_installation_system_unpack_record_to_device(xx_wise_installation_system *archive, uint64_t index, xx_io_device *destination, xx_pd_struct *pd)
{
    wise_table *table;
    bool ok;
    if (!archive) return false;
    table = wise_acquire(&archive->format, pd);
    if (!table) return false;
    ok = index < table->count && wise_unpack_member(archive->format.device, archive->format.base_address, &table->items[(size_t)index], destination, pd);
    wise_table_release(table);
    return ok;
}

xx_archive_record_state *xx_wise_installation_system_create_archive_records_reading(Abstractformat *format, const xx_list_s *options, xx_pd_struct *pd)
{
    wise_cursor *cursor;
    xx_archive_record_state *state;
    wise_table *table = wise_acquire(format, pd);
    if (!table) return NULL;
    cursor = (wise_cursor *)xx_mem_calloc(1U, sizeof(*cursor));
    if (!cursor) {
        wise_table_release(table);
        return NULL;
    }
    cursor->table = table;
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) {
        wise_cursor_free(cursor);
        return NULL;
    }
    xx_archive_record_state_init(state, format);
    state->internal_state = cursor;
    state->free_internal = wise_cursor_free;
    state->total_records = (int64_t)table->count;
    if (!xx_format_append_options(&state->options, options) || !wise_set_record(&state->current_record, format->base_address, &table->items[0])) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = true;
    return state;
}

const xx_archive_record *xx_wise_installation_system_get_current_archive_record(Abstractformat *format, xx_archive_record_state *state)
{
    return format && state && state->format == format && state->has_record ? &state->current_record : NULL;
}

bool xx_wise_installation_system_archive_record_move_to_next(Abstractformat *format, xx_archive_record_state *state, xx_pd_struct *pd)
{
    wise_cursor *cursor;
    (void)pd;
    if (!format || !state || state->format != format || !(cursor = (wise_cursor *)state->internal_state) || ++cursor->index >= cursor->table->count) {
        if (state) state->has_record = false;
        return false;
    }
    ++state->current_index;
    state->has_record = wise_set_record(&state->current_record, format->base_address, &cursor->table->items[cursor->index]);
    return state->has_record;
}

bool xx_wise_installation_system_unpack_current_archive_record(Abstractformat *format, xx_archive_record_state *state, xx_pd_struct *pd)
{
    wise_cursor *cursor;
    wise_member *member;
    const xx_var *path_option;
    const char *base = NULL;
    char *owned_base = NULL;
    char *path = NULL;
    bool result = false;
    bool created = false;
    if (!format || !state || state->format != format || !state->has_record || !(cursor = (wise_cursor *)state->internal_state) || cursor->index >= cursor->table->count ||
        (pd && xx_pd_is_stopped(pd)))
        return false;
    member = &cursor->table->items[cursor->index];
    path_option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) return wise_unpack_member(format->device, format->base_address, member, NULL, pd);
    if (!member->extractable || !wise_safe_output_name(member->name) || xx_extract_name_refused(member->name)) return false;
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
        result = wise_unpack_member(format->device, format->base_address, member, destination, pd);
        if (xx_io_close(destination) != 0) result = false;
    }
done:
    if (!result && path && created) xx_io_file_remove_a(path);
    if (path) xx_str_free(path);
    if (owned_base) xx_str_free(owned_base);
    return result;
}

void xx_wise_installation_system_free_archive_records_reading(Abstractformat *format, xx_archive_record_state *state)
{
    (void)format;
    xx_archive_record_state_free(state);
}
