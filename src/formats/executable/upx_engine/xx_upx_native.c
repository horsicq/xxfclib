/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Native UPX unpacker. The logic is ported from the author's Qt code
 * (XStaticUnpacker/XUPX): the search for the pack header in each carrier, the
 * NRV2B/2D/2E, LZMA and Deflate payloads, the call-trick (E8/E9) filters, and
 * the rebuild of the original PE (headers, imports, relocations, exports,
 * resources, overlay), ELF and Mach-O (block stream laid out by the original
 * program headers / segments) and DOS COM/SYS/EXE (relocation table, header).
 *
 * Everything the packed file says is checked against the buffers it indexes:
 * the packed program is read once into memory, the decoded payload and the
 * rebuilt image are separate bounded buffers, and every offset, count and
 * string taken from them is range-checked. Damaged input fails; it is never
 * repaired by guessing.
 */
#include "xx_upx_native.h"
#include "xxfclib/algo/ucl/xx_ucl.h"
#include "xxfclib/algo/adler32/xx_adler32.h"
#include "xxfclib/algo/lzma/xx_lzma.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"
#include <limits.h>

#define UPX_TRAILER_READ_SIZE 0x3000
#define UPX_HEADER_SEARCH_SIZE 0x1000
#define UPX_PACK_HEADER_SIZE 36
#define UPX_MIN_PACK_HEADER_SIZE 20
#define UPX_MAGIC_LE UINT32_C(0x21585055) /* "UPX!" */

/* Executable formats of the pack header (big-endian ones are >= 128). */
#define UPX_F_DOS_COM 1
#define UPX_F_DOS_SYS 2
#define UPX_F_DOS_EXE 3
#define UPX_F_DOS_EXEH 7
#define UPX_F_MACH_i386 29
#define UPX_F_MACH_ARM 32
#define UPX_F_MACH_AMD64 34
#define UPX_F_MACH_ARM64 37
#define UPX_F_MACH_PPC32 131
#define UPX_F_MACH_PPC64 139

/* Compression methods of the pack header and of each b_info block. */
#define UPX_M_NRV2B_LE32 2
#define UPX_M_NRV2B_8 3
#define UPX_M_NRV2B_LE16 4
#define UPX_M_NRV2D_LE32 5
#define UPX_M_NRV2D_8 6
#define UPX_M_NRV2D_LE16 7
#define UPX_M_NRV2E_LE32 8
#define UPX_M_NRV2E_8 9
#define UPX_M_NRV2E_LE16 10
#define UPX_M_LZMA 14
#define UPX_M_DEFLATE 15

/* p_info (progid, filesize, blocksize) and b_info (sz_unc, sz_cpr, method,
 * filter id, filter cto, reserved) of the ELF / Mach-O block streams. */
#define UPX_P_INFO_SIZE 12
#define UPX_B_INFO_SIZE 12
#define UPX_L_INFO_SIZE 12

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static bool upx_stop(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}
static uint16_t upx_g16(const uint8_t *p, bool be)
{
    return be ? (uint16_t)(((uint16_t)p[0] << 8) | p[1]) : (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t upx_g24(const uint8_t *p, bool be)
{
    return be ? ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2] : (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}
static uint32_t upx_g32(const uint8_t *p, bool be)
{
    return be ? ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]
              : (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t upx_g64(const uint8_t *p, bool be)
{
    return be ? ((uint64_t)upx_g32(p, true) << 32) | upx_g32(p + 4, true) : (uint64_t)upx_g32(p, false) | ((uint64_t)upx_g32(p + 4, false) << 32);
}
static void upx_s16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void upx_s32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static void upx_s64(uint8_t *p, uint64_t v)
{
    upx_s32(p, (uint32_t)v);
    upx_s32(p + 4, (uint32_t)(v >> 32));
}
/* Round up to a multiple (any alignment, 0 = none). False on overflow. */
static bool upx_align_up(uint64_t value, uint64_t alignment, uint64_t *result)
{
    uint64_t rest;
    *result = value;
    if (!alignment) return true;
    rest = value % alignment;
    if (!rest) return true;
    if (value > UINT64_MAX - (alignment - rest)) return false;
    *result = value + (alignment - rest);
    return true;
}
static uint64_t upx_align_up_pow2(uint64_t value, uint64_t alignment)
{
    return alignment <= 1U ? value : (value + alignment - 1U) & ~(alignment - 1U);
}

/* A bounded byte range: the packed program, the payload or the image. */
typedef struct upx_bytes {
    uint8_t *p;
    uint64_t n;
} upx_bytes;
static bool upx_in(const upx_bytes *b, uint64_t at, uint64_t count)
{
    return at <= b->n && count <= b->n - at;
}
/* Copy what the range holds of [at, at+count); returns the copied length. */
static uint64_t upx_copy_out(const upx_bytes *b, int64_t at, uint8_t *to, uint64_t count)
{
    if (at < 0 || (uint64_t)at >= b->n) return 0;
    if (count > b->n - (uint64_t)at) count = b->n - (uint64_t)at;
    if (count) xx_rt_memcpy(to, b->p + at, (size_t)count);
    return count;
}
/* Fields read past the end of the packed program read as zero. */
static uint16_t upx_f16(const upx_bytes *b, int64_t at)
{
    uint8_t v[2] = {0, 0};
    (void)upx_copy_out(b, at, v, 2);
    return upx_g16(v, false);
}
static uint32_t upx_f32(const upx_bytes *b, int64_t at, bool be)
{
    uint8_t v[4] = {0, 0, 0, 0};
    (void)upx_copy_out(b, at, v, 4);
    return upx_g32(v, be);
}
/* Length of the string at `at`; false when it is not terminated in range. */
static bool upx_strlen(const upx_bytes *b, uint64_t at, uint64_t *length)
{
    uint64_t i;
    if (at >= b->n) return false;
    for (i = at; i < b->n; ++i)
        if (!b->p[i]) {
            *length = i - at;
            return true;
        }
    return false;
}
static uint8_t *upx_alloc(uint64_t size)
{
    /* One spare byte: a zero-length buffer is still a valid pointer. */
    if (size > XX_UPX_NATIVE_MAX_OUTPUT + (UINT64_C(1) << 28)) return NULL;
    return (uint8_t *)xx_mem_calloc(1, (size_t)size + 1U);
}

/* ------------------------------------------------------------------------- */
/* Pack header                                                               */
/* ------------------------------------------------------------------------- */

static bool upx_is_dos_format(uint8_t format)
{
    return format == UPX_F_DOS_COM || format == UPX_F_DOS_SYS || format == UPX_F_DOS_EXE || format == UPX_F_DOS_EXEH;
}
static bool upx_method_supported(uint8_t method)
{
    return (method >= UPX_M_NRV2B_LE32 && method <= UPX_M_NRV2E_LE16) || method == UPX_M_LZMA || method == UPX_M_DEFLATE;
}
/* Layout by version and format:
 *   +0 "UPX!", +4 version, +5 format, +6 method, +7 level
 *   format < 128: +8 u_adler, +12 c_adler, then
 *     COM/SYS: +16 u_len(16) +18 c_len(16) [+20 filter]
 *     EXE:     +16 u_len(24) +19 c_len(24) +22 u_file_size(24) [+25 filter]
 *     other:   +16 u_len +20 c_len +24 u_file_size +28 filter +29 cto +30 n_mru
 *   format >= 128 (big-endian targets): +8 u_len +12 c_len +16 u_adler
 *     +20 c_adler +24 u_file_size +28 filter +29 cto +30 n_mru
 * The filter id is a stored byte from version 10 on; before that the high
 * bit of `level` says "filtered" and the id follows from the format. */
static bool upx_read_pack_header(const uint8_t *data, size_t size, bool be, xx_upx_native_info *info)
{
    uint32_t off_filter = 0;
    bool com, exe;
    xx_rt_memset(info, 0, sizeof(*info));
    if (!data || size < 16U || data[0] != 'U' || data[1] != 'P' || data[2] != 'X' || data[3] != '!') return false;
    info->version = data[4];
    info->format = data[5];
    info->method = data[6];
    info->level = data[7];
    com = info->format == UPX_F_DOS_COM || info->format == UPX_F_DOS_SYS;
    exe = info->format == UPX_F_DOS_EXE || info->format == UPX_F_DOS_EXEH;
    if (info->format < 128U) {
        info->u_adler = upx_g32(data + 8, be);
        info->c_adler = upx_g32(data + 12, be);
        if (com) {
            if (size >= 21U) {
                info->u_len = upx_g16(data + 16, be);
                info->c_len = upx_g16(data + 18, be);
                info->u_file_size = info->u_len;
                off_filter = 20;
            }
        } else if (exe) {
            if (size >= 26U) {
                info->u_len = upx_g24(data + 16, be);
                info->c_len = upx_g24(data + 19, be);
                info->u_file_size = upx_g24(data + 22, be);
                off_filter = 25;
            }
        } else if (size >= 32U) {
            info->u_len = upx_g32(data + 16, be);
            info->c_len = upx_g32(data + 20, be);
            info->u_file_size = upx_g32(data + 24, be);
            off_filter = 28;
            info->filter_cto = data[29];
        }
    } else if (size >= 32U) {
        info->u_len = upx_g32(data + 8, be);
        info->c_len = upx_g32(data + 12, be);
        info->u_adler = upx_g32(data + 16, be);
        info->c_adler = upx_g32(data + 20, be);
        info->u_file_size = upx_g32(data + 24, be);
        off_filter = 28;
        info->filter_cto = data[29];
    }
    if (info->version <= 3U) info->pack_header_size = 24;
    else if (info->version <= 9U) info->pack_header_size = com ? 20U : exe ? 25U : 28U;
    else info->pack_header_size = com ? 22U : exe ? 27U : 32U;
    if (info->version >= 10U) {
        if (off_filter < size) info->filter = data[off_filter];
    } else if (!(info->level & 128U)) info->filter = 0;
    else {
        info->level &= 127U;
        info->filter = com ? 0x06U : 0x26U;
    }
    info->level &= 15U;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Carrier probes                                                            */
/* ------------------------------------------------------------------------- */

typedef struct upx_source {
    xx_io_device *device;
    int64_t base, size;
} upx_source;
/* Read up to count bytes at a program offset; returns the bytes read. */
static size_t upx_source_read(const upx_source *s, int64_t at, uint8_t *to, size_t count)
{
    if (at < 0 || at >= s->size) return 0;
    if ((uint64_t)count > (uint64_t)(s->size - at)) count = (size_t)(s->size - at);
    return count && xx_io_read_at(s->device, s->base + at, to, count) ? count : 0;
}
static int64_t upx_find_magic(const uint8_t *data, size_t size)
{
    size_t i;
    for (i = 0; i + 4U <= size; ++i)
        if (data[i] == 'U' && data[i + 1] == 'P' && data[i + 2] == 'X' && data[i + 3] == '!') return (int64_t)i;
    return -1;
}
static bool upx_head_is_elf(const uint8_t *head, size_t size)
{
    return size >= 5U && head[0] == 0x7f && head[1] == 'E' && head[2] == 'L' && head[3] == 'F' && (head[4] == 1 || head[4] == 2);
}
static bool upx_head_is_pe(const upx_source *s, const uint8_t *head, size_t size)
{
    uint8_t signature[4];
    int32_t lfanew;
    if (size < 64U || !((head[0] == 'M' && head[1] == 'Z') || (head[0] == 'Z' && head[1] == 'M'))) return false;
    lfanew = (int32_t)upx_g32(head + 0x3c, false);
    if (lfanew <= 0 || (int64_t)lfanew >= (s->size & INT64_C(0xffffffff))) return false;
    return upx_source_read(s, lfanew, signature, 4) == 4 && signature[0] == 'P' && signature[1] == 'E' && !signature[2] && !signature[3];
}
/* Mach-O thin header: magic, cputype, cpusubtype, filetype, ncmds,
 * sizeofcmds, flags [, reserved]. Valid when the load commands tile
 * sizeofcmds exactly. */
typedef struct upx_macho_head {
    bool is64, be;
    uint32_t cputype, cpusubtype, filetype, ncmds, sizeofcmds, header_size;
} upx_macho_head;
static bool upx_macho_parse(const upx_bytes *b, upx_macho_head *m)
{
    uint32_t magic, i;
    uint64_t at, used = 0;
    if (b->n < 28U) return false;
    magic = upx_g32(b->p, false);
    if (magic != UINT32_C(0xfeedface) && magic != UINT32_C(0xcefaedfe) && magic != UINT32_C(0xfeedfacf) && magic != UINT32_C(0xcffaedfe)) return false;
    m->is64 = magic == UINT32_C(0xfeedfacf) || magic == UINT32_C(0xcffaedfe);
    m->be = magic == UINT32_C(0xcefaedfe) || magic == UINT32_C(0xcffaedfe);
    m->header_size = m->is64 ? 32U : 28U;
    if (b->n < m->header_size) return false;
    m->cputype = upx_g32(b->p + 4, m->be);
    m->cpusubtype = upx_g32(b->p + 8, m->be);
    m->filetype = upx_g32(b->p + 12, m->be);
    m->ncmds = upx_g32(b->p + 16, m->be);
    m->sizeofcmds = upx_g32(b->p + 20, m->be);
    if (m->filetype < 1U || m->filetype > 0xeU || m->ncmds > 0xffffU || !upx_in(b, m->header_size, m->sizeofcmds)) return false;
    at = m->header_size;
    for (i = 0; i < m->ncmds; ++i) {
        uint32_t cmdsize;
        if (used + 8U > m->sizeofcmds) return false;
        cmdsize = upx_g32(b->p + at + 4, m->be);
        if (cmdsize < 8U || used + cmdsize > m->sizeofcmds) return false;
        at += cmdsize;
        used += cmdsize;
    }
    return used == m->sizeofcmds;
}
/* Only executables are rebuilt in process. */
static uint8_t upx_macho_format(const upx_macho_head *m)
{
    if (m->filetype != 2U) return 0;
    switch (m->cputype) {
        case UINT32_C(0x00000007): return UPX_F_MACH_i386;
        case UINT32_C(0x01000007): return UPX_F_MACH_AMD64;
        case UINT32_C(0x0000000c): return UPX_F_MACH_ARM;
        case UINT32_C(0x0100000c): return UPX_F_MACH_ARM64;
        case UINT32_C(0x00000012): return UPX_F_MACH_PPC32;
        case UINT32_C(0x01000012): return UPX_F_MACH_PPC64;
        default: return 0;
    }
}
/* Read the Mach-O header and its load commands (bounded) for parsing. */
static bool upx_macho_load_head(const upx_source *s, const uint8_t *head, size_t head_size, upx_bytes *owned, upx_macho_head *m)
{
    uint32_t magic, sizeofcmds, header_size;
    bool be;
    owned->p = NULL;
    owned->n = 0;
    if (head_size < 28U) return false;
    magic = upx_g32(head, false);
    if (magic != UINT32_C(0xfeedface) && magic != UINT32_C(0xcefaedfe) && magic != UINT32_C(0xfeedfacf) && magic != UINT32_C(0xcffaedfe)) return false;
    be = magic == UINT32_C(0xcefaedfe) || magic == UINT32_C(0xcffaedfe);
    header_size = (magic == UINT32_C(0xfeedfacf) || magic == UINT32_C(0xcffaedfe)) ? 32U : 28U;
    sizeofcmds = upx_g32(head + 20, be);
    if (sizeofcmds > (UINT32_C(1) << 24) || (int64_t)header_size + sizeofcmds > s->size) return false;
    owned->n = (uint64_t)header_size + sizeofcmds;
    owned->p = (uint8_t *)xx_mem_alloc((size_t)owned->n + 1U);
    if (!owned->p || upx_source_read(s, 0, owned->p, (size_t)owned->n) != owned->n || !upx_macho_parse(owned, m)) {
        xx_mem_free(owned->p);
        owned->p = NULL;
        owned->n = 0;
        return false;
    }
    return true;
}

/* ELF: the pack header is the last 36 bytes before the trailing zero
 * padding; the word after it is the offset of p_info (the block stream). */
static bool upx_probe_elf(const upx_source *s, const uint8_t *head, xx_upx_native_info *info)
{
    bool be = head[5] == 2;
    size_t window = s->size < UPX_TRAILER_READ_SIZE ? (size_t)s->size : UPX_TRAILER_READ_SIZE, phys, word_at;
    uint8_t tail[UPX_TRAILER_READ_SIZE], blocks[UPX_P_INFO_SIZE + UPX_B_INFO_SIZE];
    int64_t tail_at = s->size - (int64_t)window;
    if (window < UPX_PACK_HEADER_SIZE || upx_source_read(s, tail_at, tail, window) != window) return false;
    phys = window;
    while (phys && !tail[phys - 1]) --phys;
    phys = (phys + 3U) & ~(size_t)3U;
    if (phys < UPX_PACK_HEADER_SIZE || phys > window) return false;
    if (!upx_read_pack_header(tail + phys - UPX_PACK_HEADER_SIZE, UPX_PACK_HEADER_SIZE, be, info)) return false;
    info->header_offset = tail_at + (int64_t)phys - UPX_PACK_HEADER_SIZE;
    word_at = phys - UPX_PACK_HEADER_SIZE + info->pack_header_size;
    info->data_offset = word_at + 4U <= window ? upx_g32(tail + word_at, be) : 0;
    if (upx_source_read(s, info->data_offset, blocks, sizeof(blocks)) == sizeof(blocks)) {
        info->u_len = upx_g32(blocks + 4, be);
        info->c_len = upx_g32(blocks + UPX_P_INFO_SIZE + 4, be);
    }
    info->kind = XX_UPX_NATIVE_ELF;
    return true;
}

/* Mach-O: p_info + the b_info of the (compressed) original header block.
 * b_info.sz_unc is the size of the ORIGINAL header block, not of the small
 * packed loader header. */
static bool upx_macho_check_stream(const upx_source *s, const upx_macho_head *m, uint32_t header_size, uint8_t format, int64_t data_offset,
                                   xx_upx_native_info *info)
{
    uint8_t blocks[UPX_P_INFO_SIZE + UPX_B_INFO_SIZE];
    uint32_t progid, file_size, block_size, unc, cpr;
    int64_t payload_at;
    if (s->size <= 0 || data_offset < (int64_t)header_size || data_offset > s->size || (int64_t)sizeof(blocks) > s->size - data_offset || (data_offset & 3)) return false;
    if (upx_source_read(s, data_offset, blocks, sizeof(blocks)) != sizeof(blocks)) return false;
    progid = upx_g32(blocks, m->be);
    file_size = upx_g32(blocks + 4, m->be);
    block_size = upx_g32(blocks + 8, m->be);
    unc = upx_g32(blocks + 12, m->be);
    cpr = upx_g32(blocks + 16, m->be);
    payload_at = data_offset + (int64_t)sizeof(blocks);
    if (progid || !file_size || block_size != file_size || (uint64_t)file_size <= (uint64_t)s->size || m->header_size > unc || unc > block_size || !cpr || cpr > unc ||
        (int64_t)cpr > s->size - payload_at || !upx_method_supported(blocks[20]))
        return false;
    info->kind = XX_UPX_NATIVE_MACHO;
    info->format = format;
    info->method = blocks[20];
    info->filter = blocks[21];
    info->filter_cto = blocks[22];
    info->u_len = file_size;
    info->u_file_size = file_size;
    info->c_len = cpr;
    info->data_offset = data_offset;
    return true;
}
static bool upx_probe_macho(const upx_source *s, const uint8_t *head, size_t head_size, const upx_macho_head *m, xx_upx_native_info *info)
{
    uint32_t header_size = m->header_size + m->sizeofcmds;
    uint8_t format = upx_macho_format(m);
    int64_t at = -1, scan_start, scan_size, i;
    uint8_t *scan;
    bool found = false;
    if (!header_size || (int64_t)header_size >= s->size || !format) return false;
    /* A pack header in the first page, followed by the stream offset. */
    for (;;) {
        int64_t next = upx_find_magic(head + (size_t)(at + 1), head_size - (size_t)(at + 1));
        xx_upx_native_info candidate;
        size_t left, word_at;
        if (next < 0) break;
        at += 1 + next;
        left = head_size - (size_t)at;
        if (!upx_read_pack_header(head + at, left < UPX_PACK_HEADER_SIZE ? left : UPX_PACK_HEADER_SIZE, m->be, &candidate)) continue;
        word_at = (size_t)at + candidate.pack_header_size;
        if (upx_macho_check_stream(s, m, header_size, format, word_at + 4U <= head_size ? upx_g32(head + word_at, m->be) : 0, &candidate)) {
            candidate.header_offset = at;
            *info = candidate;
            return true;
        }
    }
    /* Otherwise the stream follows the load commands, four-byte aligned. */
    scan_start = (int64_t)upx_align_up_pow2(header_size, 4);
    scan_size = s->size - scan_start < 0x4000 ? s->size - scan_start : 0x4000;
    if (scan_size <= 0) return false;
    scan = (uint8_t *)xx_mem_alloc((size_t)scan_size);
    if (!scan) return false;
    if (upx_source_read(s, scan_start, scan, (size_t)scan_size) == (size_t)scan_size) {
        for (i = 0; !found && i + UPX_P_INFO_SIZE + UPX_B_INFO_SIZE <= scan_size; i += 4) {
            xx_upx_native_info candidate;
            xx_rt_memset(&candidate, 0, sizeof(candidate));
            if (upx_macho_check_stream(s, m, header_size, format, scan_start + i, &candidate)) {
                *info = candidate;
                found = true;
            }
        }
    }
    xx_mem_free(scan);
    return found;
}

/* PE and DOS: the pack header is the first "UPX!" of the first page and the
 * compressed stream follows it. */
static bool upx_probe_head(const upx_source *s, const uint8_t *head, size_t head_size, xx_upx_native_info *info)
{
    int64_t at;
    size_t left;
    if (head_size < UPX_MIN_PACK_HEADER_SIZE || (at = upx_find_magic(head, head_size)) < 0) return false;
    left = s->size - at < UPX_PACK_HEADER_SIZE ? (size_t)(s->size - at) : UPX_PACK_HEADER_SIZE;
    if (left < UPX_MIN_PACK_HEADER_SIZE) return false;
    if ((size_t)at + left <= head_size) {
        if (!upx_read_pack_header(head + at, left, false, info)) return false;
    } else {
        uint8_t header[UPX_PACK_HEADER_SIZE];
        if (upx_source_read(s, at, header, left) != left || !upx_read_pack_header(header, left, false, info)) return false;
    }
    info->header_offset = at;
    info->data_offset = at + info->pack_header_size;
    return true;
}

bool xx_upx_native_probe(xx_io_device *device, int64_t base, xx_upx_native_info *info, xx_pd_struct *pd)
{
    upx_source s;
    uint8_t head[UPX_HEADER_SEARCH_SIZE];
    size_t head_size;
    int64_t total;
    upx_bytes macho_bytes = {NULL, 0};
    upx_macho_head macho;
    bool is_elf, is_pe, is_macho, found = false;
    uint64_t original;
    if (!device || !info || base < 0 || upx_stop(pd)) return false;
    xx_rt_memset(info, 0, sizeof(*info));
    total = xx_io_size(device);
    if (total < base) return false;
    s.device = device;
    s.base = base;
    s.size = total - base;
    head_size = s.size < UPX_HEADER_SEARCH_SIZE ? (size_t)s.size : UPX_HEADER_SEARCH_SIZE;
    if (head_size < UPX_MIN_PACK_HEADER_SIZE || upx_source_read(&s, 0, head, head_size) != head_size) return false;
    is_elf = upx_head_is_elf(head, head_size);
    is_macho = !is_elf && upx_macho_load_head(&s, head, head_size, &macho_bytes, &macho);
    is_pe = !is_elf && !is_macho && upx_head_is_pe(&s, head, head_size);
    if (is_elf) found = upx_probe_elf(&s, head, info);
    else if (is_macho) found = upx_probe_macho(&s, head, head_size, &macho, info);
    else if (is_pe) {
        found = upx_probe_head(&s, head, head_size, info);
        if (found) info->kind = XX_UPX_NATIVE_PE;
    } else {
        /* A bare pack header outside PE/ELF/Mach-O is accepted for the DOS
         * formats only, and only with a stream that fits the file. */
        found = upx_probe_head(&s, head, head_size, info) && upx_is_dos_format(info->format) && upx_method_supported(info->method) && info->u_len && info->c_len &&
                info->data_offset <= s.size && (int64_t)info->c_len <= s.size - info->data_offset;
        if (found) info->kind = XX_UPX_NATIVE_DOS;
    }
    xx_mem_free(macho_bytes.p);
    if (!found || upx_stop(pd)) return false;
    /* upx never makes a file that is not smaller than its input. For the
     * formats rebuilt from one stream a packed size that is not smaller means
     * bytes were appended after packing and the recorded original cannot be
     * delivered. A PE is different: appended data is its overlay, which the
     * rebuild carries over (an installer on a packed stub). */
    original = info->u_file_size ? info->u_file_size : info->u_len;
    if (info->kind != XX_UPX_NATIVE_PE && original && (uint64_t)s.size >= original) return false;
    return original <= XX_UPX_NATIVE_MAX_OUTPUT;
}

/* ------------------------------------------------------------------------- */
/* Payload decoding and filters                                              */
/* ------------------------------------------------------------------------- */

/* Decode one compressed payload; *dst_size is the capacity on entry and the
 * decoded length on success. */
static bool upx_decompress(const uint8_t *src, uint32_t src_size, uint8_t *dst, uint32_t *dst_size, uint8_t method)
{
    size_t written = 0;
    bool ok = false;
    if (!src || !dst || !dst_size) return false;
    switch (method) {
        case UPX_M_NRV2B_8: ok = xx_ucl_decompress(XX_UCL_NRV2B, 8, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_NRV2B_LE16: ok = xx_ucl_decompress(XX_UCL_NRV2B, 16, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_NRV2B_LE32: ok = xx_ucl_decompress(XX_UCL_NRV2B, 32, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_NRV2D_8: ok = xx_ucl_decompress(XX_UCL_NRV2D, 8, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_NRV2D_LE16: ok = xx_ucl_decompress(XX_UCL_NRV2D, 16, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_NRV2D_LE32: ok = xx_ucl_decompress(XX_UCL_NRV2D, 32, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_NRV2E_8: ok = xx_ucl_decompress(XX_UCL_NRV2E, 8, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_NRV2E_LE16: ok = xx_ucl_decompress(XX_UCL_NRV2E, 16, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_NRV2E_LE32: ok = xx_ucl_decompress(XX_UCL_NRV2E, 32, src, src_size, dst, *dst_size, &written, NULL); break;
        case UPX_M_LZMA: {
            /* Two property bytes, then a raw LZMA stream of known size:
             * byte 0 = (lc+lp)<<3 | pb, byte 1 = lp<<4 | lc. */
            uint8_t props[5], pb, lp, lc;
            uint32_t dictionary = *dst_size ? *dst_size : 1U;
            if (src_size < 3U) return false;
            pb = src[0] & 7U;
            lp = (uint8_t)(src[1] >> 4);
            lc = src[1] & 0x0fU;
            if (pb >= 5U || lp >= 5U || lc >= 9U || (unsigned)(src[0] >> 3) != (unsigned)lc + lp) return false;
            props[0] = (uint8_t)((pb * 5U + lp) * 9U + lc);
            upx_s32(props + 1, dictionary);
            ok = xx_lzma_decompress_memory(src + 2, src_size - 2U, props, sizeof(props), (int64_t)*dst_size, dst, *dst_size, &written);
            break;
        }
        case UPX_M_DEFLATE: ok = xx_deflate_decompress_memory(src, src_size, dst, *dst_size, &written, false); break;
        default: return false;
    }
    if (!ok || written > *dst_size) return false;
    *dst_size = (uint32_t)written;
    return true;
}

/* Undo a call-trick filter in place. The packer replaced the relative
 * operand of each matching branch by its absolute target (so equal targets
 * compress as equal bytes), stored big-endian in the "bswap" variants:
 *   0x01..0x06  16-bit: e8 / e9 / both; 0x04..0x06 read big-endian.
 *               The position used is that of the OPERAND (index + 1).
 *   0x14, 0x16  32-bit e8 / e8+e9, operand big-endian.
 *   0x24, 0x26  as above, only operands whose first byte is the marker
 *               `cto`, which is removed.
 *   0x36, 0x46, 0x49  e8+e9 with marker; 0x49 also matches 0f 80..8f jcc
 *               that does not directly follow the previous hit.
 * add_value is the position of the filtered range in its address space. */
static bool upx_unfilter(uint8_t *data, uint64_t size, uint8_t filter, uint8_t cto8, uint32_t add_value)
{
    uint64_t i;
    if (!data || !size) return false;
    if (!filter) return true;
    if (filter >= 0x01U && filter <= 0x06U) {
        bool e8 = filter == 0x01U || filter == 0x03U || filter == 0x04U || filter == 0x06U;
        bool e9 = filter == 0x02U || filter == 0x03U || filter == 0x05U || filter == 0x06U;
        bool be = filter >= 0x04U;
        for (i = 0; i + 3U < size; ++i)
            if ((e8 && data[i] == 0xe8U) || (e9 && data[i] == 0xe9U)) {
                uint16_t jc = upx_g16(data + i + 1, be);
                upx_s16(data + i + 1, (uint16_t)(jc - (uint32_t)(i + 1U) - add_value));
                i += 2U;
            }
    } else if (filter == 0x14U || filter == 0x16U || filter == 0x24U || filter == 0x26U) {
        bool e9 = filter == 0x16U || filter == 0x26U, marked = filter >= 0x24U;
        uint32_t cto = marked ? (uint32_t)cto8 << 24 : 0U;
        for (i = 0; i + 5U < size; ++i)
            if ((data[i] == 0xe8U || (e9 && data[i] == 0xe9U)) && (!marked || data[i + 1] == cto8)) {
                uint32_t jc = upx_g32(data + i + 1, true);
                upx_s32(data + i + 1, jc - (uint32_t)i - 1U - add_value - cto);
                i += 4U;
            }
    } else if (filter == 0x49U || filter == 0x46U || filter == 0x36U) {
        uint32_t cto = (uint32_t)cto8 << 24, last_call = 0;
        for (i = 0; i + 5U < size; ++i) {
            bool match = data[i] == 0xe8U || data[i] == 0xe9U;
            if (!match && i > 0 && 9U <= (0x0fU & filter) && last_call != (uint32_t)i && data[i - 1] == 0x0fU && data[i] >= 0x80U && data[i] <= 0x8fU) match = true;
            if (match && data[i + 1] == cto8) {
                uint32_t jc = upx_g32(data + i + 1, true);
                upx_s32(data + i + 1, jc - (uint32_t)i - 1U - add_value - cto);
                i += 4U;
                last_call = (uint32_t)i + 1U;
            }
        }
    } else return false;
    return true;
}

/* PE and DOS pack headers carry the Adler-32 of the compressed stream; a
 * stream that does not match it was damaged after packing. */
static bool upx_stream_intact(const upx_bytes *file, const xx_upx_native_info *info)
{
    return info->data_offset >= 0 && upx_in(file, (uint64_t)info->data_offset, info->c_len) && xx_adler32(file->p + info->data_offset, info->c_len) == info->c_adler;
}

/* ------------------------------------------------------------------------- */
/* PE                                                                        */
/* ------------------------------------------------------------------------- */

#define UPX_PE_DIR_EXPORT 0
#define UPX_PE_DIR_IMPORT 1
#define UPX_PE_DIR_RESOURCE 2
#define UPX_PE_DIR_BASERELOC 5
#define UPX_PE_DIR_DEBUG 6
#define UPX_PE_DIR_BOUND_IMPORT 11
#define UPX_PE_MAX_SECTIONS 0x60
#define UPX_PE_MAX_RESOURCES 10000
/* A DLL name is a file name; the import table of a real program names far
 * fewer libraries than this. Both bound the work of the import rebuild. */
#define UPX_PE_MAX_DLL_NAME 260U
#define UPX_PE_MAX_DLLS 4096U

/* The packed PE: only what the rebuild takes from the carrier. */
typedef struct upx_pe {
    upx_bytes file;
    int32_t lfanew;
    bool is64;
    int64_t optional_at; /* -1 when outside the file */
    uint16_t section_count;
    int64_t section_table;
    /* File ranges that back virtual addresses: the headers, then each
     * section, in ascending address order (the last match wins). */
    struct {
        uint32_t rva;
        int64_t offset, size;
    } map[UPX_PE_MAX_SECTIONS + 1];
    size_t map_count;
    int64_t raw_end; /* end of headers + sections = start of the overlay */
} upx_pe;

static bool upx_pe_machine_is64(uint16_t machine)
{
    if (machine == (uint16_t)(0x7b79U ^ 0x8664U)) machine = 0x8664U; /* Linux override of AMD64 */
    return machine == 0x8664U || machine == 0x0200U || machine == 0xaa64U || machine == 0x0284U || machine == 0x5064U || machine == 0x6264U;
}
static void upx_pe_dir(const upx_pe *pe, unsigned index, uint32_t *rva, uint32_t *size)
{
    int64_t at = pe->optional_at < 0 ? -1 : pe->optional_at + (pe->is64 ? 112 : 96) + (int64_t)index * 8;
    *rva = at < 0 ? 0 : upx_f32(&pe->file, at, false);
    *size = at < 0 ? 0 : upx_f32(&pe->file, at + 4, false);
}
static int64_t upx_pe_rva_to_offset(const upx_pe *pe, uint32_t rva)
{
    size_t i = pe->map_count;
    while (i--)
        if (pe->map[i].size > 0 && rva >= pe->map[i].rva && (int64_t)(rva - pe->map[i].rva) < pe->map[i].size) return pe->map[i].offset + (int64_t)(rva - pe->map[i].rva);
    return -1;
}
/* `file` holds the program from its start, at least through its headers;
 * `total` is the size of the whole program, of which the tail (the overlay)
 * need not be loaded. */
static bool upx_pe_open(upx_pe *pe, const upx_bytes *file, int64_t total)
{
    const uint8_t *p = file->p;
    int64_t headers_size;
    uint32_t file_alignment;
    uint16_t i, count;
    xx_rt_memset(pe, 0, sizeof(*pe));
    pe->file = *file;
    if (file->n < 64U || !((p[0] == 'M' && p[1] == 'Z') || (p[0] == 'Z' && p[1] == 'M'))) return false;
    pe->lfanew = (int32_t)upx_g32(p + 0x3c, false);
    if (pe->lfanew <= 0 || (int64_t)pe->lfanew >= (total & INT64_C(0xffffffff)) || upx_f32(file, pe->lfanew, false) != UINT32_C(0x00004550)) return false;
    pe->is64 = upx_pe_machine_is64(upx_f16(file, (int64_t)pe->lfanew + 4));
    pe->section_count = upx_f16(file, (int64_t)pe->lfanew + 6);
    pe->optional_at = (int64_t)pe->lfanew + 24;
    if (pe->optional_at >= total) pe->optional_at = -1;
    pe->section_table = pe->optional_at < 0 ? -1 : pe->optional_at + upx_f16(file, (int64_t)pe->lfanew + 20);
    file_alignment = pe->optional_at < 0 ? 0 : upx_f32(file, pe->optional_at + 36, false);
    headers_size = pe->optional_at < 0 ? 0 : (int64_t)upx_f32(file, pe->optional_at + 60, false);
    if (file_alignment > 0x10000U) file_alignment = 0x200U;
    if (headers_size > total) headers_size = total;
    pe->map[0].rva = 0;
    pe->map[0].offset = 0;
    pe->map[0].size = headers_size;
    pe->map_count = 1;
    pe->raw_end = headers_size;
    count = pe->section_count < UPX_PE_MAX_SECTIONS ? pe->section_count : UPX_PE_MAX_SECTIONS;
    for (i = 0; i < count && pe->section_table >= 0; ++i) {
        int64_t at = pe->section_table + (int64_t)i * 40, raw_at, raw_size, offset, size;
        uint32_t rva = upx_f32(file, at + 12, false);
        size_t slot;
        raw_size = (int64_t)upx_f32(file, at + 16, false);
        raw_at = (int64_t)upx_f32(file, at + 20, false);
        if (raw_at > total) raw_at = 0;
        if (raw_at + raw_size > total) raw_size = total - raw_at;
        offset = (int64_t)((uint64_t)raw_at & ~((uint64_t)file_alignment - 1U));
        size = raw_size + (raw_at - offset);
        if (offset + size > pe->raw_end) pe->raw_end = offset + size;
        /* Keep the ranges in ascending address order (stable). */
        slot = pe->map_count++;
        while (slot > 1 && pe->map[slot - 1].rva > rva) {
            pe->map[slot] = pe->map[slot - 1];
            --slot;
        }
        pe->map[slot].rva = rva;
        pe->map[slot].offset = offset;
        pe->map[slot].size = size;
    }
    return true;
}

/* One leaf of the packed file's resource tree. */
typedef struct upx_pe_resource {
    uint32_t entry_at; /* offset of its IMAGE_RESOURCE_DATA_ENTRY in the tree */
    uint32_t rva, size;
    int64_t offset;
    bool type_is_name;
    uint32_t type_id;
} upx_pe_resource;
typedef struct upx_pe_names {
    uint32_t *at;
    uint16_t *length;
    size_t count, capacity;
} upx_pe_names;
/* Remember a named-entry string once per tree offset (kept sorted). */
static bool upx_pe_note_name(upx_pe_names *names, const upx_pe *pe, int64_t tree, uint32_t value)
{
    uint32_t at;
    uint16_t length;
    size_t lo = 0, hi = names->count;
    if (!(value & UINT32_C(0x80000000))) return true;
    at = value & UINT32_C(0x7fffffff);
    length = upx_f16(&pe->file, tree + at);
    if (length > 1024U) length = 1024U;
    if (!length) return true;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2U;
        if (names->at[mid] < at) lo = mid + 1U;
        else hi = mid;
    }
    if (lo < names->count && names->at[lo] == at) return true;
    if (names->count == names->capacity) {
        size_t capacity = names->capacity ? names->capacity * 2U : 64U;
        uint32_t *next_at = (uint32_t *)xx_mem_realloc(names->at, capacity * sizeof(*next_at));
        uint16_t *next_length;
        if (!next_at) return false;
        names->at = next_at;
        next_length = (uint16_t *)xx_mem_realloc(names->length, capacity * sizeof(*next_length));
        if (!next_length) return false;
        names->length = next_length;
        names->capacity = capacity;
    }
    xx_rt_memmove(names->at + lo + 1, names->at + lo, (names->count - lo) * sizeof(*names->at));
    xx_rt_memmove(names->length + lo + 1, names->length + lo, (names->count - lo) * sizeof(*names->length));
    names->at[lo] = at;
    names->length[lo] = length;
    ++names->count;
    return true;
}
/* Walk the three-level resource tree (type / name / language) of the packed
 * file. Each directory: +0 Characteristics, +12 named count, +14 id count,
 * then 8-byte entries (name or id, offset; the high bit of the offset marks
 * a subdirectory). Leaves: +0 data RVA, +4 size. */
static bool upx_pe_resources(const upx_pe *pe, int64_t tree, upx_pe_resource **list, size_t *count, upx_pe_names *names, xx_pd_struct *pd)
{
    upx_pe_resource *items;
    size_t n = 0;
    uint32_t c0, c1, c2, i, j, k;
    int64_t at0, at1, at2;
    *list = NULL;
    *count = 0;
    if (tree < 0) return true;
    items = (upx_pe_resource *)xx_mem_alloc(UPX_PE_MAX_RESOURCES * sizeof(*items));
    if (!items) return false;
    *list = items;
    c0 = (uint32_t)upx_f16(&pe->file, tree + 12) + upx_f16(&pe->file, tree + 14);
    if (c0 > 1000U || upx_f32(&pe->file, tree, false)) return true;
    at0 = tree + 16;
    for (i = 0; i < c0 && n < UPX_PE_MAX_RESOURCES; ++i, at0 += 8) {
        uint32_t name0 = upx_f32(&pe->file, at0, false), sub0 = upx_f32(&pe->file, at0 + 4, false) & UINT32_C(0x7fffffff);
        if (upx_stop(pd)) return false;
        if (!sub0) break;
        at1 = tree + sub0;
        if (upx_f32(&pe->file, at1, false)) break;
        c1 = (uint32_t)upx_f16(&pe->file, at1 + 12) + upx_f16(&pe->file, at1 + 14);
        if (c1 > 1000U) continue;
        at1 += 16;
        for (j = 0; j < c1 && n < UPX_PE_MAX_RESOURCES; ++j, at1 += 8) {
            uint32_t name1 = upx_f32(&pe->file, at1, false), sub1 = upx_f32(&pe->file, at1 + 4, false) & UINT32_C(0x7fffffff);
            at2 = tree + sub1;
            if (upx_f32(&pe->file, at2, false)) break;
            c2 = (uint32_t)upx_f16(&pe->file, at2 + 12) + upx_f16(&pe->file, at2 + 14);
            if (c2 > 1000U) continue;
            at2 += 16;
            for (k = 0; k < c2 && n < UPX_PE_MAX_RESOURCES; ++k, at2 += 8) {
                uint32_t name2 = upx_f32(&pe->file, at2, false);
                upx_pe_resource *r = &items[n++];
                r->entry_at = upx_f32(&pe->file, at2 + 4, false);
                r->rva = upx_f32(&pe->file, tree + r->entry_at, false);
                r->size = upx_f32(&pe->file, tree + (int64_t)r->entry_at + 4, false);
                r->offset = upx_pe_rva_to_offset(pe, r->rva);
                r->type_is_name = (name0 & UINT32_C(0x80000000)) != 0;
                r->type_id = r->type_is_name ? 0 : name0;
                if (!upx_pe_note_name(names, pe, tree, name0) || !upx_pe_note_name(names, pe, tree, name1) || !upx_pe_note_name(names, pe, tree, name2)) return false;
            }
        }
    }
    *count = n;
    return true;
}

/* Base relocation table from a list of RVAs: per 4 KiB page one block
 * (page RVA, block size) of 16-bit entries (type << 12 | offset), each
 * block padded to four bytes with a zero entry. */
static uint32_t upx_pe_build_relocs(const uint64_t *rva, size_t count, bool is64, uint8_t *out)
{
    uint64_t page = UINT64_MAX;
    uint32_t at = 0, block_size = 0;
    uint8_t *block = NULL;
    size_t i;
    for (i = 0; i < count; ++i) {
        uint64_t this_page = rva[i] & ~UINT64_C(0xfff);
        if (page != this_page) {
            page = this_page;
            if (at & 3U) {
                block_size += 2U;
                if (out) {
                    upx_s32(block + 4, block_size);
                    upx_s16(out + at, 0);
                }
                at = (at + 3U) & ~3U;
            }
            block_size = 8;
            if (out) {
                block = out + at;
                upx_s32(block, (uint32_t)page);
                upx_s32(block + 4, block_size);
            }
            at += 8U;
        }
        block_size += 2U;
        if (out) {
            upx_s32(block + 4, block_size);
            upx_s16(out + at, (uint16_t)(rva[i] - page + (is64 ? 0xa000U : 0x3000U)));
        }
        at += 2U;
    }
    if (at & 3U) {
        block_size += 2U;
        if (out) {
            upx_s32(block + 4, block_size);
            upx_s16(out + at, 0);
        }
        at = (at + 3U) & ~3U;
    }
    return at;
}

/* The decoded payload is the original image from the first section on,
 * followed by the packer's own tables and, last, a four-byte offset to the
 * "extra info": the original NT headers and section table, then per rebuilt
 * directory a small record (imports: table offset + names position;
 * relocations: stream offset + flags byte; resources: icon directory count).
 */
static bool upx_unpack_pe(const upx_bytes *file, int64_t total, const xx_upx_native_info *info, upx_bytes *result, int64_t *tail_at, int64_t *tail_size, xx_pd_struct *pd)
{
    upx_pe pe;
    upx_bytes payload = {NULL, 0}, image = {NULL, 0}, out = {NULL, 0};
    uint8_t nt[264], *sections;
    uint32_t payload_size, extra_at, nt_size, file_alignment, section_alignment, size_of_headers, base_of_code, size_of_code;
    uint32_t import_rva, reloc_rva, reloc_size, export_rva, resource_rva, resource_size, packed_export_rva, packed_export_size, packed_dir_size;
    uint16_t section_count, characteristics, i;
    uint64_t rvamin, x, image_base, file_size = 0;
    size_t dir_at;
    upx_pe_resource *resources = NULL;
    upx_pe_names names = {NULL, NULL, 0, 0};
    uint64_t *reloc_list = NULL;
    uint8_t *reloc_table = NULL;
    bool is64, ok = false;
    if (!info->c_len || !info->u_len || info->u_len > XX_UPX_NATIVE_MAX_OUTPUT || info->data_offset < 0 || !upx_in(file, (uint64_t)info->data_offset, info->c_len)) return false;
    if (!upx_pe_open(&pe, file, total)) return false;
    is64 = pe.is64;
    /* The cheap test first: a stream that fails its checksum never gets a
     * buffer of the size the header claims. */
    if (!upx_stream_intact(file, info)) return false;
    payload.p = upx_alloc(info->u_len);
    if (!payload.p) return false;
    payload_size = info->u_len;
    if (!upx_decompress(file->p + info->data_offset, info->c_len, payload.p, &payload_size, info->method) || payload_size < 4U ||
        upx_stop(pd))
        goto done;
    payload.n = payload_size;
    nt_size = is64 ? 264U : 248U;
    extra_at = upx_g32(payload.p + payload.n - 4U, false);
    if (!upx_in(&payload, extra_at, nt_size)) goto done;
    xx_rt_memcpy(nt, payload.p + extra_at, nt_size);
    if (upx_g32(nt, false) != UINT32_C(0x00004550)) goto done;
    section_count = upx_g16(nt + 6, false);
    if (section_count > UPX_PE_MAX_SECTIONS) goto done;
    characteristics = upx_g16(nt + 22, false);
    size_of_code = upx_g32(nt + 24 + 4, false);
    base_of_code = upx_g32(nt + 24 + 20, false);
    image_base = is64 ? upx_g64(nt + 24 + 24, false) : upx_g32(nt + 24 + 28, false);
    section_alignment = upx_g32(nt + 24 + 32, false);
    file_alignment = upx_g32(nt + 24 + 36, false);
    size_of_headers = upx_g32(nt + 24 + 60, false);
    if (!file_alignment) file_alignment = 0x200U;
    if (!section_alignment) section_alignment = 0x1000U;
    dir_at = is64 ? 24U + 112U : 24U + 96U;
    if (!upx_align_up(size_of_headers, section_alignment, &rvamin)) goto done;
    x = (uint64_t)extra_at + nt_size;
    if (!upx_in(&payload, x, (uint64_t)section_count * 40U)) goto done;
    sections = payload.p + x;
    x += (uint64_t)section_count * 40U;

    /* The image: rvamin bytes of (empty) headers, then the payload. The
     * packer keeps the address of the first section, so the packed file's
     * own first section and image size bound rvamin (they were equal in
     * every real file measured). */
    if (rvamin > XX_UPX_NATIVE_MAX_OUTPUT) goto done;
    {
        uint32_t first_rva = pe.section_count && pe.section_table >= 0 ? upx_f32(&pe.file, pe.section_table + 12, false) : 0;
        uint32_t packed_image_size = pe.optional_at >= 0 ? upx_f32(&pe.file, pe.optional_at + 56, false) : 0;
        if ((first_rva && rvamin > first_rva) || (packed_image_size && rvamin > packed_image_size)) goto done;
    }
    image.n = rvamin + payload.n;
    image.p = upx_alloc(image.n);
    if (!image.p) goto done;
    xx_rt_memcpy(image.p + rvamin, payload.p, (size_t)payload.n);

    if (size_of_code && base_of_code >= rvamin && (uint64_t)base_of_code - rvamin + size_of_code <= payload.n) {
        if (!upx_unfilter(image.p + base_of_code, size_of_code, info->filter, info->filter_cto, (uint32_t)(base_of_code - rvamin))) goto done;
    }

    import_rva = upx_g32(nt + dir_at + 8U * UPX_PE_DIR_IMPORT, false);
    reloc_rva = upx_g32(nt + dir_at + 8U * UPX_PE_DIR_BASERELOC, false);
    reloc_size = upx_g32(nt + dir_at + 8U * UPX_PE_DIR_BASERELOC + 4U, false);
    export_rva = upx_g32(nt + dir_at + 8U * UPX_PE_DIR_EXPORT, false);
    resource_rva = upx_g32(nt + dir_at + 8U * UPX_PE_DIR_RESOURCE, false);
    resource_size = upx_g32(nt + dir_at + 8U * UPX_PE_DIR_RESOURCE + 4U, false);
    upx_pe_dir(&pe, UPX_PE_DIR_EXPORT, &packed_export_rva, &packed_export_size);

    if (import_rva) {
        /* The packer's compact import table (in the image): per DLL
         *   u32 offset of the DLL name in the packed file's import directory,
         *   u32 RVA of its IAT (relative to rvamin), then entries
         *   01 name\0 | ff ord16 | fe.. u32 offset of a kept thunk, ended by 00;
         * the table ends with a zero u32. names_at != 0: the names area was
         * dropped, so DLL names and hint/name strings are laid out again from
         * there; otherwise they are patched back where the image points. */
        upx_bytes packed_import = {NULL, 0};
        uint32_t table_at, names_at, packed_import_rva, dll_count = 0;
        uint64_t p, iid, dll_at, name_at, names_start, dll_names = 0;
        int64_t packed_import_at;
        unsigned step = is64 ? 8U : 4U;
        if (!upx_in(&payload, x, 8)) goto done;
        table_at = upx_g32(payload.p + x, false);
        names_at = upx_g32(payload.p + x + 4U, false);
        x += 8U;
        upx_pe_dir(&pe, UPX_PE_DIR_IMPORT, &packed_import_rva, &packed_dir_size);
        packed_import_at = packed_import_rva ? upx_pe_rva_to_offset(&pe, packed_import_rva) : -1;
        if (packed_import_at >= 0 && (uint64_t)packed_import_at < file->n) {
            packed_import.p = file->p + packed_import_at;
            packed_import.n = packed_dir_size < file->n - (uint64_t)packed_import_at ? packed_dir_size : file->n - (uint64_t)packed_import_at;
        }
        for (p = rvamin + table_at;; ++p) {
            uint32_t name_offset;
            uint64_t length;
            if (!upx_in(&image, p, 4) || upx_stop(pd)) goto done;
            name_offset = upx_g32(image.p + p, false);
            if (!name_offset) break;
            if (name_offset >= packed_import.n || ++dll_count > UPX_PE_MAX_DLLS) goto done;
            for (length = 0; length <= UPX_PE_MAX_DLL_NAME && name_offset + length < packed_import.n && packed_import.p[name_offset + length]; ++length) {}
            if (length > UPX_PE_MAX_DLL_NAME) goto done;
            dll_names += length + 1U;
            p += 8U;
            for (;;) {
                uint8_t tag;
                if (!upx_in(&image, p, 1)) goto done;
                tag = image.p[p];
                if (!tag) break;
                if (tag == 1U) {
                    if (!upx_strlen(&image, p + 1U, &length)) goto done;
                    p += 1U + length + 1U;
                } else if (tag == 0xffU) p += 3U;
                else p += 5U;
            }
        }
        dll_names = (dll_names + 1U) & ~UINT64_C(1); /* at most MAX_DLLS * (MAX_DLL_NAME + 1) */
        iid = import_rva;
        dll_at = names_at;
        name_at = names_start = (uint64_t)names_at + dll_names;
        for (p = rvamin + table_at;; ++p) {
            uint32_t name_offset, iat;
            uint64_t length, iat_at;
            const uint8_t *dll_name;
            if (!upx_in(&image, p, 8) || upx_stop(pd)) goto done;
            name_offset = upx_g32(image.p + p, false);
            if (!name_offset) break;
            if (name_offset >= packed_import.n) goto done;
            dll_name = packed_import.p + name_offset;
            for (length = 0; length <= UPX_PE_MAX_DLL_NAME && name_offset + length < packed_import.n && dll_name[length]; ++length) {}
            if (length > UPX_PE_MAX_DLL_NAME) goto done;
            iat = (uint32_t)(upx_g32(image.p + p + 4U, false) + rvamin);
            if (!upx_in(&image, iid, 20)) goto done;
            if (names_at) {
                if (!upx_in(&image, dll_at, length + 1U)) goto done;
                xx_rt_memcpy(image.p + dll_at, dll_name, (size_t)length);
                image.p[dll_at + length] = 0;
                upx_s32(image.p + iid + 12U, (uint32_t)dll_at);
                dll_at += length + 1U;
            } else {
                uint64_t to = upx_g32(image.p + iid + 12U, false);
                if (!upx_in(&image, to, length + 1U)) goto done;
                xx_rt_memcpy(image.p + to, dll_name, (size_t)length);
                image.p[to + length] = 0;
            }
            upx_s32(image.p + iid + 16U, iat);
            iat_at = iat;
            p += 8U;
            for (;; iat_at += step) {
                uint8_t tag;
                if (!upx_in(&image, p, 1) || !upx_in(&image, iat_at, step)) goto done;
                tag = image.p[p];
                if (!tag) break;
                if (tag == 1U) {
                    ++p;
                    if (!upx_strlen(&image, p, &length)) goto done;
                    ++length; /* with the terminator */
                    if (names_at) {
                        if ((name_at - names_start) & 1U) --name_at;
                        if (!upx_in(&image, name_at + 2U, length)) goto done;
                        xx_rt_memmove(image.p + name_at + 2U, image.p + p, (size_t)length);
                        upx_s32(image.p + iat_at, (uint32_t)name_at);
                        name_at += 2U + length;
                    } else {
                        uint64_t to = (uint64_t)upx_g32(image.p + iat_at, false) + 2U;
                        if (!upx_in(&image, to, length)) goto done;
                        xx_rt_memmove(image.p + to, image.p + p, (size_t)length);
                    }
                    p += length;
                } else if (tag == 0xffU) {
                    if (!upx_in(&image, p, 3)) goto done;
                    if (is64) upx_s64(image.p + iat_at, (uint64_t)upx_g16(image.p + p + 1U, false) + UINT64_C(0x8000000000000000));
                    else upx_s32(image.p + iat_at, (uint32_t)upx_g16(image.p + p + 1U, false) + UINT32_C(0x80000000));
                    p += 3U;
                } else {
                    uint32_t thunk_at, thunk;
                    if (!upx_in(&image, p, 5)) goto done;
                    thunk_at = upx_g32(image.p + p + 1U, false);
                    if ((uint64_t)thunk_at + 4U > packed_import.n) goto done;
                    thunk = upx_g32(packed_import.p + thunk_at, false);
                    if (is64) upx_s64(image.p + iat_at, thunk);
                    else upx_s32(image.p + iat_at, thunk);
                    p += 5U;
                }
            }
            if (is64) upx_s64(image.p + iat_at, 0);
            else upx_s32(image.p + iat_at, 0);
            iid += 20U;
        }
    }

    if (reloc_size == 8U) {
        /* An empty relocation directory: one zero-sized block header. */
        static const uint8_t empty_block[8] = {0, 0, 0, 0, 8, 0, 0, 0};
        if (!upx_in(&image, reloc_rva, 8)) goto done;
        xx_rt_memcpy(image.p + reloc_rva, empty_block, 8);
    } else if (reloc_rva && reloc_size && !(characteristics & 1U)) {
        /* The packer's relocation stream (in the image): the distance from
         * one relocated word to the next as one byte, or f0|hi + 16 bits,
         * or f0 00 00 + 32 bits, ended by 00; the first position is -4.
         * Each relocated word was stored big-endian without the image base. */
        uint32_t stream_at, jc = (uint32_t)-4;
        uint64_t t, count = 0, n = 0, word = is64 ? 8U : 4U;
        uint32_t table_size;
        if (!upx_in(&payload, x, 5)) goto done;
        stream_at = upx_g32(payload.p + x, false);
        x += 5U;
        for (t = rvamin + stream_at;; ++t) {
            if (!upx_in(&image, t, 1)) goto done;
            if (!image.p[t]) break;
            if (image.p[t] >= 0xf0U) {
                if (!upx_in(&image, t, 3)) goto done;
                if (image.p[t] == 0xf0U && !upx_g16(image.p + t + 1U, false)) t += 4U;
                t += 2U;
            }
            ++count;
        }
        if (upx_stop(pd) || count > (UINT32_C(1) << 26)) goto done;
        reloc_list = (uint64_t *)xx_mem_alloc((size_t)(count + 1U) * sizeof(*reloc_list));
        if (!reloc_list) goto done;
        for (t = rvamin + stream_at; n < count; ++t) {
            uint64_t at;
            if (!upx_in(&image, t, 1) || !image.p[t]) goto done;
            if (image.p[t] < 0xf0U) jc += image.p[t];
            else {
                uint32_t dif;
                if (!upx_in(&image, t, 3)) goto done;
                dif = (uint32_t)(image.p[t] & 0x0fU) * 0x10000U + upx_g16(image.p + t + 1U, false);
                t += 2U;
                if (!dif) {
                    if (!upx_in(&image, t + 1U, 4)) goto done;
                    dif = upx_g32(image.p + t + 1U, false);
                    t += 4U;
                }
                jc += dif;
            }
            at = rvamin + jc;
            if (!upx_in(&image, at, word)) goto done;
            /* Later entries may point into bytes the swap just changed, so
             * the swap and the rebase stay two passes, as in the loader. */
            if (is64) upx_s64(image.p + at, upx_g64(image.p + at, true));
            else upx_s32(image.p + at, upx_g32(image.p + at, true));
            reloc_list[n++] = jc;
        }
        for (t = 0; t < n; ++t) {
            uint64_t at = rvamin + reloc_list[t];
            if (is64) upx_s64(image.p + at, upx_g64(image.p + at, false) + image_base + rvamin);
            else upx_s32(image.p + at, upx_g32(image.p + at, false) + (uint32_t)image_base + (uint32_t)rvamin);
            reloc_list[t] = at;
        }
        table_size = upx_pe_build_relocs(reloc_list, (size_t)n, is64, NULL);
        reloc_table = (uint8_t *)xx_mem_calloc(1, (size_t)table_size + 8U);
        if (!reloc_table || !upx_in(&image, reloc_rva, table_size)) goto done;
        (void)upx_pe_build_relocs(reloc_list, (size_t)n, is64, reloc_table);
        xx_rt_memcpy(image.p + reloc_rva, reloc_table, table_size);
        upx_s32(nt + dir_at + 8U * UPX_PE_DIR_BASERELOC + 4U, table_size);
    }
    /* A file marked "relocations stripped" that still had a table keeps its
     * directory entry as the original headers have it (as XUPX does), although
     * the packer dropped the table itself. */

    if (export_rva != packed_export_rva) {
        /* The export directory was moved into the packed file; copy it back
         * and shift its RVAs (name, the three tables and each name). */
        int64_t from = packed_export_rva ? upx_pe_rva_to_offset(&pe, packed_export_rva) : -1;
        uint32_t delta = packed_export_rva - export_rva, names_count, names_rva, k;
        static const unsigned fields[4] = {12, 28, 32, 36};
        uint64_t got = 0;
        if (from >= 0 && (uint64_t)from < file->n) got = packed_export_size < file->n - (uint64_t)from ? packed_export_size : file->n - (uint64_t)from;
        if (!upx_in(&image, export_rva, got) || !upx_in(&image, export_rva, 40)) goto done;
        if (got) xx_rt_memcpy(image.p + export_rva, file->p + from, (size_t)got);
        for (k = 0; k < 4U; ++k) upx_s32(image.p + export_rva + fields[k], upx_g32(image.p + export_rva + fields[k], false) - delta);
        names_count = upx_g32(image.p + export_rva + 24U, false);
        names_rva = upx_g32(image.p + export_rva + 32U, false);
        if (!upx_in(&image, names_rva, (uint64_t)names_count * 4U)) goto done;
        for (k = 0; k < names_count; ++k) {
            uint8_t *name = image.p + names_rva + (uint64_t)k * 4U;
            upx_s32(name, upx_g32(name, false) - delta);
        }
    }

    if (resource_rva) {
        /* The resource tree stays in the packed file's own resource section
         * (so the shell can show icons). Copy the directory part back, then
         * every leaf that lives in that section: the word before its data is
         * its original RVA. */
        uint16_t icon_count;
        uint32_t packed_resource_rva, third_section_rva, max_at = 0, name_bytes = 0;
        int64_t tree;
        size_t count = 0, r;
        uint64_t got, leaf_bytes = 0;
        if (!upx_in(&payload, x, 2)) goto done;
        icon_count = upx_g16(payload.p + x, false);
        x += 2U;
        upx_pe_dir(&pe, UPX_PE_DIR_RESOURCE, &packed_resource_rva, &packed_dir_size);
        tree = packed_resource_rva ? upx_pe_rva_to_offset(&pe, packed_resource_rva) : -1;
        third_section_rva = pe.section_count > 2U && pe.section_table >= 0 ? upx_f32(&pe.file, pe.section_table + 2 * 40 + 12, false) : 0;
        if (!upx_pe_resources(&pe, tree, &resources, &count, &names, pd)) goto done;
        for (r = 0; r < count; ++r)
            if (resources[r].entry_at + 16U > max_at) max_at = resources[r].entry_at + 16U;
        for (r = 0; r < names.count; ++r) name_bytes += 2U + (uint32_t)names.length[r] * 2U;
        max_at += name_bytes;
        if (max_at > resource_size) max_at = resource_size;
        got = tree >= 0 && (uint64_t)tree < file->n ? (max_at < file->n - (uint64_t)tree ? max_at : file->n - (uint64_t)tree) : 0;
        if (!upx_in(&image, resource_rva, got)) goto done;
        if (got) xx_rt_memcpy(image.p + resource_rva, file->p + tree, (size_t)got);
        for (r = 0; r < count; ++r) {
            const upx_pe_resource *res = &resources[r];
            uint32_t original_rva;
            uint64_t length, entry;
            if (upx_stop(pd)) goto done;
            if (res->offset < 0 || res->rva < third_section_rva) continue;
            original_rva = upx_f32(&pe.file, res->offset - 4, false);
            entry = (uint64_t)resource_rva + res->entry_at;
            if (!upx_in(&image, entry, 4)) goto done;
            upx_s32(image.p + entry, original_rva);
            length = ((uint64_t)res->size + 3U) & ~UINT64_C(3);
            got = (uint64_t)res->offset < file->n ? (length < file->n - (uint64_t)res->offset ? length : file->n - (uint64_t)res->offset) : 0;
            /* Each leaf has its own data in the packed file: together they
             * cannot be longer than that file. Leaves that share data (a
             * crafted tree) would be copied over and over. */
            leaf_bytes += got;
            if (leaf_bytes > file->n || !upx_in(&image, original_rva, got)) goto done;
            if (got) xx_rt_memcpy(image.p + original_rva, file->p + res->offset, (size_t)got);
            if (icon_count && !res->type_is_name && res->type_id == 14U) {
                /* The first group icon directory was cut to one entry
                 * (--compress-icons=1). GRPICONDIR.idCount is a 16-bit
                 * field: a wider store would clear bWidth and bHeight of the
                 * first entry (XUPX writes 32 bits here; `upx -d` keeps
                 * them). */
                if (!upx_in(&image, (uint64_t)original_rva + 4U, 2)) goto done;
                upx_s16(image.p + original_rva + 4U, icon_count);
                icon_count = 0;
            }
        }
    }

    /* Lay the file out again: DOS header and stub of the carrier, the
     * original NT headers and section table, each section from the image. */
    for (i = 0; i < section_count; ++i) {
        uint64_t raw_at = upx_g32(sections + (size_t)i * 40U + 20U, false), raw_size = upx_g32(sections + (size_t)i * 40U + 16U, false);
        if (raw_at && raw_at + raw_size > file_size) file_size = raw_at + raw_size;
    }
    if (!upx_align_up(file_size, file_alignment, &file_size) || file_size > XX_UPX_NATIVE_MAX_OUTPUT) goto done;
    {
        uint64_t stub = pe.lfanew > 64 ? (uint64_t)pe.lfanew - 64U : 0, nt_at, new_optional, new_sections, rva_count, section_bytes = 0;
        int32_t new_lfanew;
        bool new_is64;
        out.n = file_size;
        out.p = upx_alloc(file_size);
        if (!out.p) goto done;
        if (upx_in(&out, 0, 64)) xx_rt_memcpy(out.p, file->p, 64);
        if (stub > file->n - 64U) stub = file->n - 64U;
        if (upx_in(&out, 64, stub)) xx_rt_memcpy(out.p + 64, file->p + 64, (size_t)stub);
        nt_at = 64U + stub;
        if (upx_in(&out, nt_at, nt_size)) xx_rt_memcpy(out.p + nt_at, nt, nt_size);
        /* From here on the new file is addressed through its own headers. */
        new_lfanew = (int32_t)upx_f32(&out, 0x3c, false);
        new_optional = (uint64_t)((int64_t)new_lfanew + 24);
        if (new_lfanew < 0 || new_optional >= out.n) goto done;
        new_sections = new_optional + upx_f16(&out, (int64_t)new_lfanew + 20);
        new_is64 = upx_pe_machine_is64(upx_f16(&out, (int64_t)new_lfanew + 4));
        for (i = 0; i < section_count; ++i) {
            const uint8_t *section = sections + (size_t)i * 40U;
            uint64_t raw_at = upx_g32(section + 20U, false), raw_size, rva = upx_g32(section + 12U, false);
            if (upx_stop(pd)) goto done;
            if (i < upx_f16(&out, (int64_t)new_lfanew + 6) && upx_in(&out, new_sections + (uint64_t)i * 40U, 40)) xx_rt_memcpy(out.p + new_sections + (uint64_t)i * 40U, section, 40);
            if (!raw_at) continue;
            if (!upx_align_up(upx_g32(section + 16U, false), file_alignment, &raw_size)) goto done;
            if (!upx_in(&out, raw_at, raw_size)) continue;
            /* Sections tile the file: raw ranges that add up to more than
             * the file overlap, which no rebuilt file has. */
            section_bytes += raw_size;
            if (section_bytes > out.n) goto done;
            /* What the image does not hold of a section stays zero. */
            if (rva < image.n) xx_rt_memcpy(out.p + raw_at, image.p + rva, (size_t)(raw_size < image.n - rva ? raw_size : image.n - rva));
        }
        /* The debug data was zeroed by the packer and the bound imports do
         * not survive the import rewrite: drop both directories. */
        rva_count = upx_f32(&out, (int64_t)new_optional + (new_is64 ? 108 : 92), false);
        if (UPX_PE_DIR_DEBUG < rva_count && upx_in(&out, new_optional + (new_is64 ? 112U : 96U) + 8U * UPX_PE_DIR_DEBUG, 8))
            xx_rt_memset(out.p + new_optional + (new_is64 ? 112U : 96U) + 8U * UPX_PE_DIR_DEBUG, 0, 8);
        if (UPX_PE_DIR_BOUND_IMPORT < rva_count && upx_in(&out, new_optional + (new_is64 ? 112U : 96U) + 8U * UPX_PE_DIR_BOUND_IMPORT, 8))
            xx_rt_memset(out.p + new_optional + (new_is64 ? 112U : 96U) + 8U * UPX_PE_DIR_BOUND_IMPORT, 0, 8);
        /* The packer copies the overlay verbatim, and whatever was appended
         * to the packed file later (an installer's data) is overlay too: it
         * follows the rebuilt image unchanged and is left in the source. */
        if (pe.raw_end > 0 && pe.raw_end < total) {
            *tail_at = pe.raw_end;
            *tail_size = total - pe.raw_end;
        }
    }
    *result = out;
    out.p = NULL;
    ok = !upx_stop(pd);
    if (!ok) {
        xx_mem_free(result->p);
        result->p = NULL;
        result->n = 0;
    }
done:
    xx_mem_free(out.p);
    xx_mem_free(reloc_table);
    xx_mem_free(reloc_list);
    xx_mem_free(resources);
    xx_mem_free(names.at);
    xx_mem_free(names.length);
    xx_mem_free(image.p);
    xx_mem_free(payload.p);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Block stream shared by ELF and Mach-O                                     */
/* ------------------------------------------------------------------------- */

/* After p_info the packed data is a run of blocks, each a b_info and
 * sz_cpr bytes (stored when sz_cpr == sz_unc); a zero sz_unc ends the run
 * and is followed by "UPX!". */
typedef struct upx_stream {
    const upx_bytes *file;
    xx_pd_struct *pd;
    bool be;
    uint32_t block_size;
    int64_t at;
    bool reached_end, error;
    uint8_t *decoded;
    uint64_t decoded_size, decoded_at;
    /* Decoded bytes this stream may still produce: the declared size of
     * what it rebuilds (plus retries), so that no input decodes more than a
     * small multiple of its declared output. */
    uint64_t budget;
} upx_stream;
static void upx_stream_drop(upx_stream *s)
{
    xx_mem_free(s->decoded);
    s->decoded = NULL;
    s->decoded_size = s->decoded_at = 0;
}
static bool upx_stream_next(upx_stream *s)
{
    uint8_t head[UPX_B_INFO_SIZE];
    uint64_t got;
    uint32_t unc, cpr, size;
    upx_stream_drop(s);
    got = upx_copy_out(s->file, s->at, head, sizeof(head));
    if (got != sizeof(head)) {
        s->error = got != 0;
        return false;
    }
    unc = upx_g32(head, s->be);
    cpr = upx_g32(head + 4, s->be);
    s->at += UPX_B_INFO_SIZE;
    if (!unc) {
        if (upx_g32(head + 4, false) == UPX_MAGIC_LE) s->reached_end = true;
        return false;
    }
    if (!cpr || cpr > s->block_size || unc > s->block_size || unc > XX_UPX_NATIVE_MAX_OUTPUT || cpr > unc || !upx_in(s->file, (uint64_t)s->at, cpr) || unc > s->budget) {
        s->error = true;
        return false;
    }
    s->budget -= unc;
    s->decoded = upx_alloc(unc);
    if (!s->decoded) {
        s->error = true;
        return false;
    }
    if (cpr < unc) {
        size = unc;
        if (!upx_decompress(s->file->p + s->at, cpr, s->decoded, &size, head[8]) || (head[9] && !upx_unfilter(s->decoded, size, head[9], head[10], 0))) {
            upx_stream_drop(s);
            s->error = true;
            return false;
        }
        s->decoded_size = size;
    } else {
        xx_rt_memcpy(s->decoded, s->file->p + s->at, cpr);
        s->decoded_size = cpr;
    }
    s->at += cpr;
    return true;
}
/* Headers only: do the blocks from `at` on hold `wanted` decoded bytes?
 * `exact`: a block must end there (a stream of its own, as the gaps are);
 * otherwise at least that many. Nothing is allocated or decoded, so a
 * stream that cannot deliver is refused before its output buffer exists. */
static bool upx_stream_holds(const upx_bytes *file, bool be, uint32_t block_size, int64_t at, uint64_t wanted, bool exact)
{
    uint64_t sum = 0;
    while (sum < wanted) {
        uint8_t head[UPX_B_INFO_SIZE];
        uint32_t unc, cpr;
        if (upx_copy_out(file, at, head, sizeof(head)) != sizeof(head)) return false;
        unc = upx_g32(head, be);
        cpr = upx_g32(head + 4, be);
        at += UPX_B_INFO_SIZE;
        if (!unc || !cpr || cpr > block_size || unc > block_size || cpr > unc || !upx_in(file, (uint64_t)at, cpr)) return false;
        at += cpr;
        sum += unc;
    }
    return exact ? sum == wanted : true;
}
/* Take exactly `wanted` decoded bytes, across blocks. */
static bool upx_stream_read(upx_stream *s, uint64_t wanted, uint8_t *to)
{
    uint64_t done = 0;
    if (wanted > (uint64_t)INT_MAX) return false;
    while (done < wanted && !upx_stop(s->pd)) {
        uint64_t part;
        if (s->decoded_at >= s->decoded_size && !upx_stream_next(s)) break;
        part = s->decoded_size - s->decoded_at;
        if (part > wanted - done) part = wanted - done;
        if (!part) break;
        xx_rt_memcpy(to + done, s->decoded + s->decoded_at, (size_t)part);
        s->decoded_at += part;
        done += part;
    }
    return done == wanted;
}

/* ------------------------------------------------------------------------- */
/* ELF                                                                       */
/* ------------------------------------------------------------------------- */

typedef struct upx_elf_phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, filesz, memsz;
} upx_elf_phdr;
typedef struct upx_elf {
    bool is64, be;
    uint16_t type, machine, phentsize, phnum;
    uint64_t entry, phoff;
    upx_elf_phdr *phdr;
    size_t phdr_count;
} upx_elf;
/* Ehdr: +16 type, +18 machine, then (32-bit) +24 entry, +28 phoff,
 * +42 phentsize, +44 phnum or (64-bit) +24 entry, +32 phoff, +54, +56.
 * Phdr 32: type, offset, vaddr, paddr, filesz, memsz, flags, align.
 * Phdr 64: type, flags, offset, vaddr, paddr, filesz, memsz, align. */
static bool upx_elf_open(upx_elf *e, const upx_bytes *b)
{
    uint64_t entry_size, count, i, room;
    xx_rt_memset(e, 0, sizeof(*e));
    if (b->n < 6U || b->p[0] != 0x7f || b->p[1] != 'E' || b->p[2] != 'L' || b->p[3] != 'F' || (b->p[4] != 1 && b->p[4] != 2)) return false;
    e->is64 = b->p[4] == 2;
    e->be = b->p[5] == 2;
    if (b->n < (e->is64 ? 64U : 52U)) return true; /* a short header has no program headers */
    e->type = upx_g16(b->p + 16, e->be);
    e->machine = upx_g16(b->p + 18, e->be);
    if (e->is64) {
        e->entry = upx_g64(b->p + 24, e->be);
        e->phoff = upx_g64(b->p + 32, e->be);
        e->phentsize = upx_g16(b->p + 54, e->be);
        e->phnum = upx_g16(b->p + 56, e->be);
    } else {
        e->entry = upx_g32(b->p + 24, e->be);
        e->phoff = upx_g32(b->p + 28, e->be);
        e->phentsize = upx_g16(b->p + 42, e->be);
        e->phnum = upx_g16(b->p + 44, e->be);
    }
    entry_size = e->is64 ? 56U : 32U;
    count = e->phnum < 0x1000U ? e->phnum : 0x1000U;
    room = e->phoff < b->n ? (b->n - e->phoff) / entry_size : 0;
    if (count > room) count = room;
    if (!count) return true;
    e->phdr = (upx_elf_phdr *)xx_mem_calloc((size_t)count, sizeof(*e->phdr));
    if (!e->phdr) return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *p = b->p + e->phoff + i * entry_size;
        upx_elf_phdr *h = &e->phdr[i];
        h->type = upx_g32(p, e->be);
        if (e->is64) {
            h->flags = upx_g32(p + 4, e->be);
            h->offset = upx_g64(p + 8, e->be);
            h->vaddr = upx_g64(p + 16, e->be);
            h->filesz = upx_g64(p + 32, e->be);
            h->memsz = upx_g64(p + 40, e->be);
        } else {
            h->offset = upx_g32(p + 4, e->be);
            h->vaddr = upx_g32(p + 8, e->be);
            h->filesz = upx_g32(p + 16, e->be);
            h->memsz = upx_g32(p + 20, e->be);
            h->flags = upx_g32(p + 24, e->be);
        }
    }
    e->phdr_count = (size_t)count;
    return true;
}
/* File bytes between the end of PT_LOAD `index` and the next PT_LOAD (or
 * the end of the file): not covered by any segment, packed separately. */
static uint64_t upx_elf_gap(const upx_elf *e, size_t index, uint64_t file_size)
{
    uint64_t end, next = file_size;
    size_t i;
    if (index >= e->phdr_count || e->phdr[index].type != 1U) return 0;
    end = e->phdr[index].offset + e->phdr[index].filesz;
    if (end < e->phdr[index].offset || end > file_size) return 0;
    for (i = 0; i < e->phdr_count; ++i)
        if (i != index && e->phdr[i].type == 1U && e->phdr[i].offset >= end && e->phdr[i].offset < next) next = e->phdr[i].offset;
    return next - end;
}
/* Decode every gap, in program header order, from a candidate offset. */
static bool upx_elf_gaps_from(upx_stream *s, const upx_elf *original, int64_t at, upx_bytes *output)
{
    size_t i;
    uint64_t all = 0;
    if (at < 0 || (uint64_t)at >= s->file->n) return false;
    /* The gap stream holds exactly the gaps: test that on the block headers
     * before anything is decoded from this candidate. */
    for (i = 0; i < original->phdr_count; ++i)
        if (original->phdr[i].type == 1U) all += upx_elf_gap(original, i, output->n);
    if (!upx_stream_holds(s->file, s->be, s->block_size, at, all, true)) return false;
    upx_stream_drop(s);
    s->at = at;
    s->reached_end = s->error = false;
    for (i = 0; i < original->phdr_count; ++i) {
        uint64_t gap, to;
        if (original->phdr[i].type != 1U) continue;
        gap = upx_elf_gap(original, i, output->n);
        if (!gap) continue;
        to = original->phdr[i].offset + original->phdr[i].filesz;
        if (!upx_in(output, to, gap) || !upx_stream_read(s, gap, output->p + to)) return false;
    }
    return !s->error && s->decoded_at >= s->decoded_size;
}
static void upx_add_candidate(int64_t *list, size_t *count, size_t capacity, int64_t total, int64_t at)
{
    size_t i;
    if (at < 0 || at >= total || *count >= capacity) return;
    for (i = 0; i < *count; ++i)
        if (list[i] == at) return;
    list[(*count)++] = at;
}
#define UPX_ELF_MAX_GAP_CANDIDATES 8
/* The gap blocks are a second stream after the packed PT_LOAD data. Its
 * position is not recorded; try each place the loaders put it and accept
 * the one that decodes every gap exactly. */
static bool upx_elf_gaps(upx_stream *s, const xx_upx_native_info *info, const upx_elf *packed, const upx_elf *original, upx_bytes *output)
{
    /* The loaders give at most four places; a packed file has two or
     * three PT_LOADs. More candidates than this are not tried. */
    int64_t candidates[UPX_ELF_MAX_GAP_CANDIDATES], total = (int64_t)s->file->n, linfo_at = info->data_offset - UPX_L_INFO_SIZE;
    size_t count = 0, i;
    uint8_t linfo[UPX_L_INFO_SIZE];
    uint16_t lsize;
    uint64_t off_entry = 0;
    uint32_t dinfo_size = 0;
    /* l_info: checksum, "UPX!", size of the loader, version, format. */
    if (linfo_at < 0 || upx_copy_out(s->file, linfo_at, linfo, sizeof(linfo)) != sizeof(linfo)) return false;
    lsize = upx_g16(linfo + 8, s->be);
    if (upx_g32(linfo + 4, false) != UPX_MAGIC_LE || lsize < UPX_L_INFO_SIZE || !packed->phdr_count) return false;
    for (i = 0; i < packed->phdr_count; ++i) {
        const upx_elf_phdr *h = &packed->phdr[i];
        if (h->type == 1U && packed->entry >= h->vaddr && packed->entry - h->vaddr < h->filesz) {
            off_entry = packed->entry - h->vaddr + h->offset;
            break;
        }
    }
    if (packed->type != 3U && (packed->phdr[0].flags & 1U)) {
        if (packed->machine == 183U) dinfo_size = 16; /* AArch64 */
        else if (packed->machine == 21U) dinfo_size = 12; /* PPC64 */
        else if (packed->machine == 62U) dinfo_size = 8; /* x86-64 */
    }
    /* Directly after a file-backed packed PT_LOAD (position-independent
     * loaders); the entry-derived position can land in alignment padding. */
    if (total > 0 && info->data_offset >= 0 && info->data_offset <= total && UPX_P_INFO_SIZE <= total - info->data_offset) {
        uint64_t minimum = (uint64_t)info->data_offset + UPX_P_INFO_SIZE;
        for (i = 0; i < packed->phdr_count; ++i) {
            const upx_elf_phdr *h = &packed->phdr[i];
            uint64_t end, aligned;
            if (h->type != 1U || !h->filesz || h->offset > (uint64_t)total || h->filesz > (uint64_t)total - h->offset) continue;
            end = h->offset + h->filesz;
            aligned = upx_align_up_pow2(end, 4);
            if (aligned >= end && aligned >= minimum && aligned < (uint64_t)total) upx_add_candidate(candidates, &count, sizeof(candidates) / sizeof(candidates[0]), total, (int64_t)aligned);
        }
    }
    if (packed->phdr_count >= 2U && packed->phdr[0].filesz == 0x1000U && !packed->phdr[0].offset && !packed->phdr[1].offset && packed->phdr[1].filesz == packed->phdr[1].memsz &&
        packed->phdr[1].memsz < (uint64_t)INT64_MAX - 4U)
        upx_add_candidate(candidates, &count, sizeof(candidates) / sizeof(candidates[0]), total, (int64_t)upx_align_up_pow2(packed->phdr[1].memsz, 4));
    if (off_entry && off_entry < (uint64_t)total &&
        off_entry + upx_align_up_pow2(lsize, 4) + info->pack_header_size + 4U < upx_align_up_pow2((uint64_t)total, 4)) {
        int64_t loader = (int64_t)off_entry, aligned = (int64_t)upx_align_up_pow2(off_entry, 4);
        if (dinfo_size) {
            upx_add_candidate(candidates, &count, sizeof(candidates) / sizeof(candidates[0]), total, loader - dinfo_size + lsize);
            upx_add_candidate(candidates, &count, sizeof(candidates) / sizeof(candidates[0]), total, loader - dinfo_size + (int64_t)upx_align_up_pow2(lsize, 4));
            upx_add_candidate(candidates, &count, sizeof(candidates) / sizeof(candidates[0]), total, loader + lsize);
        } else {
            upx_add_candidate(candidates, &count, sizeof(candidates) / sizeof(candidates[0]), total, aligned + lsize);
            upx_add_candidate(candidates, &count, sizeof(candidates) / sizeof(candidates[0]), total, aligned + (int64_t)upx_align_up_pow2(lsize, 4));
            upx_add_candidate(candidates, &count, sizeof(candidates) / sizeof(candidates[0]), total, loader + lsize);
        }
    }
    /* All candidates together may decode the gaps twice over. */
    s->budget = 2U * (uint64_t)output->n;
    for (i = 0; i < count; ++i) {
        if (upx_stop(s->pd)) return false;
        if (upx_elf_gaps_from(s, original, candidates[i], output)) return true;
    }
    return false;
}
/* The first block is the original ELF header with its program headers;
 * the stream then holds each PT_LOAD's file bytes in header order. */
static bool upx_unpack_elf(const upx_bytes *file, const xx_upx_native_info *info, upx_bytes *result, xx_pd_struct *pd)
{
    upx_elf packed, original;
    upx_stream s;
    upx_bytes output = {NULL, 0}, header;
    uint8_t pinfo[UPX_P_INFO_SIZE];
    uint32_t file_size, block_size, loads = 0;
    uint64_t header_size, previous_end = 0, decoded = 0;
    size_t i;
    bool ok = false;
    xx_rt_memset(&original, 0, sizeof(original));
    xx_rt_memset(&s, 0, sizeof(s));
    if (!upx_elf_open(&packed, file)) return false;
    if (upx_copy_out(file, info->data_offset, pinfo, sizeof(pinfo)) != sizeof(pinfo)) goto done;
    file_size = upx_g32(pinfo + 4, packed.be);
    block_size = upx_g32(pinfo + 8, packed.be);
    if (!file_size || !block_size || block_size > file_size || file_size > XX_UPX_NATIVE_MAX_OUTPUT) goto done;
    s.file = file;
    s.pd = pd;
    s.be = packed.be;
    s.block_size = block_size;
    s.budget = (uint64_t)file_size + block_size;
    s.at = info->data_offset + UPX_P_INFO_SIZE;
    if (!upx_stream_next(&s)) goto done;
    header.p = s.decoded;
    header.n = s.decoded_size;
    if (!upx_elf_open(&original, &header) || !original.phdr_count) goto done;
    header_size = original.phoff + (uint64_t)original.phentsize * original.phnum;
    if (!header_size || header_size < original.phoff || header_size > header.n || header_size > file_size) goto done;
    /* Before the output exists: the block headers must hold what the
     * PT_LOADs of the original header take from the stream. */
    {
        uint64_t wanted = 0;
        for (i = 0; i < original.phdr_count; ++i)
            if (original.phdr[i].type == 1U) {
                if (original.phdr[i].filesz > file_size || (wanted += original.phdr[i].filesz) > file_size) goto done;
            }
        if (!upx_stream_holds(file, packed.be, block_size, info->data_offset + UPX_P_INFO_SIZE, wanted, false)) goto done;
    }
    output.n = file_size;
    output.p = upx_alloc(file_size);
    if (!output.p) goto done;
    for (i = 0; i < original.phdr_count; ++i) {
        const upx_elf_phdr *h = &original.phdr[i];
        if (h->type != 1U) continue;
        if ((!loads && h->offset) || !h->filesz || !upx_in(&output, h->offset, h->filesz) || h->offset < previous_end || (!loads && h->filesz < header_size)) goto done;
        if (!upx_stream_read(&s, h->filesz, output.p + h->offset)) goto done;
        previous_end = h->offset + h->filesz;
        ++loads;
        decoded += h->filesz;
    }
    if (!loads || decoded > file_size) goto done;
    if (decoded != file_size && !upx_elf_gaps(&s, info, &packed, &original, &output)) goto done;
    if (s.error || output.n < 4U || output.p[0] != 0x7f || output.p[1] != 'E' || output.p[2] != 'L' || output.p[3] != 'F' || upx_stop(pd)) goto done;
    *result = output;
    output.p = NULL;
    ok = true;
done:
    upx_stream_drop(&s);
    xx_mem_free(output.p);
    xx_mem_free(packed.phdr);
    xx_mem_free(original.phdr);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Mach-O                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct upx_macho_segment {
    uint64_t fileoff, filesize, struct_at;
} upx_macho_segment;
/* LC_SEGMENT (1): +32 fileoff, +36 filesize; LC_SEGMENT_64 (0x19): +40, +48.
 * Sorted by file offset, then by position in the load commands. */
static bool upx_macho_segments(const upx_bytes *b, const upx_macho_head *m, upx_macho_segment **list, size_t *count)
{
    uint32_t wanted = m->is64 ? 0x19U : 1U, limit = (m->ncmds & UINT32_C(0xffff0000)) ? 0 : m->ncmds, i;
    uint64_t at = m->header_size, used = 0, need = m->is64 ? 56U : 40U;
    upx_macho_segment *items;
    size_t n = 0;
    *list = NULL;
    *count = 0;
    if (!limit || !upx_in(b, m->header_size, m->sizeofcmds)) return true;
    items = (upx_macho_segment *)xx_mem_calloc(limit, sizeof(*items));
    if (!items) return false;
    for (i = 0; i < limit; ++i) {
        uint32_t cmd, cmdsize;
        uint64_t step;
        if (used + 8U > m->sizeofcmds) break;
        cmd = upx_g32(b->p + at, m->be);
        cmdsize = upx_g32(b->p + at + 4U, m->be);
        if (cmdsize < 8U || used + cmdsize > m->sizeofcmds) break;
        if (cmd == wanted) {
            upx_macho_segment seg;
            uint8_t raw[56];
            size_t slot = n;
            xx_rt_memset(raw, 0, sizeof(raw));
            (void)upx_copy_out(b, (int64_t)at, raw, need);
            seg.fileoff = m->is64 ? upx_g64(raw + 40, m->be) : upx_g32(raw + 32, m->be);
            seg.filesize = m->is64 ? upx_g64(raw + 48, m->be) : upx_g32(raw + 36, m->be);
            seg.struct_at = at;
            while (slot && items[slot - 1].fileoff > seg.fileoff) {
                items[slot] = items[slot - 1];
                --slot;
            }
            items[slot] = seg;
            ++n;
        }
        step = upx_align_up_pow2(cmdsize, m->is64 ? 8U : 4U);
        if (used + step > m->sizeofcmds) break;
        at += step;
        used += step;
    }
    *list = items;
    *count = n;
    return true;
}
/* File bytes between the end of a segment and the next file-backed one. */
static uint64_t upx_macho_gap(const upx_macho_segment *list, size_t count, uint64_t file_size, size_t index)
{
    uint64_t high = list[index].fileoff + list[index].filesize, low = file_size;
    size_t i;
    for (i = 0; i < count; ++i)
        if (i != index && list[i].filesize && list[i].fileoff >= high && list[i].fileoff < low) low = list[i].fileoff;
    return low >= high ? low - high : 0;
}
/* The stream holds each file-backed segment in file order, each followed by
 * the gap behind it; the first block starts with the original header. */
static bool upx_unpack_macho(const upx_bytes *file, const xx_upx_native_info *info, upx_bytes *result, xx_pd_struct *pd)
{
    upx_macho_head packed, original, rebuilt;
    upx_stream s;
    upx_bytes output = {NULL, 0}, header;
    upx_macho_segment *segments = NULL;
    size_t segment_count = 0, i;
    uint8_t pinfo[UPX_P_INFO_SIZE];
    uint32_t file_size, block_size;
    uint64_t header_size, previous_end = 0, decoded = 0;
    bool any = false, ok = false;
    xx_rt_memset(&s, 0, sizeof(s));
    if (!upx_macho_parse(file, &packed) || packed.filetype == 6U) return false;
    if (upx_copy_out(file, info->data_offset, pinfo, sizeof(pinfo)) != sizeof(pinfo)) return false;
    file_size = upx_g32(pinfo + 4, packed.be);
    block_size = upx_g32(pinfo + 8, packed.be);
    if (!file_size || !block_size || block_size > file_size || file_size > XX_UPX_NATIVE_MAX_OUTPUT) return false;
    s.file = file;
    s.pd = pd;
    s.be = packed.be;
    s.block_size = block_size;
    /* The stream is the whole file, block by block: refuse it on the block
     * headers alone when they do not add up to the declared size. */
    if (!upx_stream_holds(file, packed.be, block_size, info->data_offset + UPX_P_INFO_SIZE, file_size, true)) return false;
    s.budget = (uint64_t)file_size + block_size; /* the first block is decoded twice */
    s.at = info->data_offset + UPX_P_INFO_SIZE;
    if (!upx_stream_next(&s)) goto done;
    header.p = s.decoded;
    header.n = s.decoded_size;
    if (!upx_macho_parse(&header, &original) || original.cputype != packed.cputype || original.cpusubtype != packed.cpusubtype || original.filetype != packed.filetype) goto done;
    header_size = (uint64_t)original.header_size + original.sizeofcmds;
    if (!header_size || header_size > header.n || header_size > file_size) goto done;
    if (!upx_macho_segments(&header, &original, &segments, &segment_count) || !segment_count) goto done;
    output.n = file_size;
    output.p = upx_alloc(file_size);
    if (!output.p) goto done;
    /* Start over: the segments are read from the first block on. */
    upx_stream_drop(&s);
    s.at = info->data_offset + UPX_P_INFO_SIZE;
    s.reached_end = s.error = false;
    for (i = 0; i < segment_count; ++i) {
        uint64_t at = segments[i].fileoff, size = segments[i].filesize, gap;
        if (!size) continue;
        if ((!any && at) || !upx_in(&output, at, size) || at < previous_end || (!any && size < header_size)) goto done;
        if (!upx_stream_read(&s, size, output.p + at)) goto done;
        decoded += size;
        gap = upx_macho_gap(segments, segment_count, file_size, i);
        if (gap) {
            if (!upx_in(&output, at + size, gap) || !upx_stream_read(&s, gap, output.p + at + size)) goto done;
            decoded += gap;
        }
        previous_end = at + size;
        any = true;
    }
    if (!any || s.error || decoded != file_size || s.decoded_at < s.decoded_size) goto done;
    if (upx_stream_next(&s) || s.error || !s.reached_end) goto done;
    if (!upx_macho_parse(&output, &rebuilt) || rebuilt.cputype != packed.cputype || rebuilt.cpusubtype != packed.cpusubtype || rebuilt.filetype != packed.filetype || upx_stop(pd))
        goto done;
    *result = output;
    output.p = NULL;
    ok = true;
done:
    upx_stream_drop(&s);
    xx_mem_free(segments);
    xx_mem_free(output.p);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* DOS                                                                       */
/* ------------------------------------------------------------------------- */

#define UPX_DOS_NORELOC 1U
#define UPX_DOS_USEJUMP 2U
#define UPX_DOS_SS 4U
#define UPX_DOS_SP 8U
#define UPX_DOS_MINMEM 16U
#define UPX_DOS_MAXMEM 32U

/* COM and SYS: the payload is the whole original file. */
static bool upx_unpack_com(const upx_bytes *file, const xx_upx_native_info *info, upx_bytes *result)
{
    upx_bytes output;
    uint32_t size = info->u_len;
    if (!upx_stream_intact(file, info)) return false;
    output.p = upx_alloc(info->u_len);
    if (!output.p) return false;
    /* A COM image loads at 0x100, a SYS image at 0: that is the address the
     * filtered call operands were made absolute against. */
    if (!upx_decompress(file->p + info->data_offset, info->c_len, output.p, &size, info->method) ||
        (info->filter && !upx_unfilter(output.p, size, info->filter, info->filter_cto, info->format == UPX_F_DOS_SYS ? 0U : 0x100U)) || size != info->u_len) {
        xx_mem_free(output.p);
        return false;
    }
    output.n = size;
    *result = output;
    return true;
}
/* EXE. MZ header: +2 bytes in last page, +4 pages, +6 relocations,
 * +8 header paragraphs, +10 min, +12 max, +14 SS, +16 SP, +20 IP, +22 CS,
 * +24 relocation table, +28 (here) the original IP:CS.
 * The payload is the load image followed, unless NORELOC, by the packed
 * relocations and their 16-bit size. The last image byte of the packed file
 * is a flag byte, preceded by the optional original header words. */
static bool upx_unpack_exe(const upx_bytes *file, const xx_upx_native_info *info, upx_bytes *result, bool *size_explained, xx_pd_struct *pd)
{
    upx_bytes unpacked = {NULL, 0}, output = {NULL, 0};
    const uint8_t *ih = file->p, *image;
    uint8_t oh[32], *relocs = NULL, flag;
    uint32_t header_size, exe_size, image_size, packed_at, size, image_tail, payload_size, reloc_count = 0, reloc_table_size = 0, min_header, out_header, ip;
    uint64_t overlay, total;
    bool ok = false;
    if (file->n < 32U || !((ih[0] == 'M' && ih[1] == 'Z') || (ih[0] == 'Z' && ih[1] == 'M'))) return false;
    header_size = (uint32_t)upx_g16(ih + 8, false) * 16U;
    exe_size = upx_g16(ih + 2, false) + (uint32_t)upx_g16(ih + 4, false) * 512U - (upx_g16(ih + 2, false) ? 512U : 0U);
    if (!exe_size) exe_size = (uint32_t)file->n;
    if (exe_size < header_size || exe_size > (uint32_t)file->n || (uint64_t)exe_size > file->n) return false;
    image_size = exe_size - header_size;
    if (image_size < 4U || info->data_offset < (int64_t)header_size) return false;
    image = file->p + header_size;
    packed_at = (uint32_t)(info->data_offset - header_size);
    if (packed_at >= image_size || (uint64_t)packed_at + info->c_len > image_size || !upx_stream_intact(file, info)) return false;
    unpacked.p = upx_alloc(info->u_len);
    if (!unpacked.p) return false;
    size = info->u_len;
    if (!upx_decompress(image + packed_at, info->c_len, unpacked.p, &size, info->method) || size != info->u_len) goto done;
    unpacked.n = size;
    image_tail = image_size - 1U;
    flag = image[image_tail];
    payload_size = size;
    if (!(flag & UPX_DOS_NORELOC)) {
        /* Relocation blob: u16 count of far-pointer runs ("ones"),
         * u16 highest segment, then per run a start offset:segment delta
         * and one byte per further relocation: a distance, 0 = search the
         * next far call (9a) with a segment <= highest, 1 = add 254
         * without emitting (and, once past 64 KiB, end the run). */
        uint32_t reloc_bytes, reloc_start, cursor, es = 0, capacity = 0x10000U;
        uint16_t ones, seg_high;
        /* Searches for the next far call move forward through the image;
         * a blob that makes them start over again and again runs out. */
        uint64_t search_left = 8U * (uint64_t)size + (UINT64_C(1) << 20);
        if (payload_size < 2U) goto done;
        reloc_bytes = upx_g16(unpacked.p + payload_size - 2U, false);
        payload_size -= 2U;
        if (reloc_bytes < 11U || reloc_bytes > 0x6000U || reloc_bytes >= image_tail || reloc_bytes > payload_size) goto done;
        reloc_start = size - reloc_bytes;
        ones = upx_g16(unpacked.p + reloc_start, false);
        seg_high = upx_g16(unpacked.p + reloc_start + 2U, false);
        cursor = reloc_start + 4U;
        relocs = (uint8_t *)xx_mem_alloc((size_t)capacity * 4U + 16U);
        if (!relocs) goto done;
        while (ones) {
            uint32_t di;
            bool emit = true;
            if (cursor + 4U > payload_size || upx_stop(pd)) goto done;
            di = upx_g16(unpacked.p + cursor, false);
            es += upx_g16(unpacked.p + cursor + 2U, false);
            cursor += 4U;
            while (ones && di < 0x10000U && cursor < payload_size) {
                uint8_t code;
                if (emit) {
                    /* e_crlc is 16 bits: a longer table cannot be stored. */
                    if (reloc_count >= capacity - 4U) goto done;
                    upx_s16(relocs + (size_t)reloc_count * 4U, (uint16_t)di);
                    upx_s16(relocs + (size_t)reloc_count * 4U + 2U, (uint16_t)es);
                    ++reloc_count;
                }
                emit = true;
                code = unpacked.p[cursor];
                if (!code) {
                    uint64_t at = (uint64_t)es * 16U + di;
                    uint64_t from = at;
                    while (at + 4U < payload_size) {
                        if (unpacked.p[at] == 0x9aU && upx_g16(unpacked.p + at + 3U, false) <= seg_high) break;
                        ++at;
                    }
                    if (at + 4U >= payload_size || at - from >= search_left) goto done;
                    search_left -= at - from + 1U;
                    di = (uint32_t)(at - (uint64_t)es * 16U + 3U);
                } else if (code == 1U) {
                    di += 254U;
                    if (di < 0x10000U) --ones;
                    emit = false;
                } else di += code;
                ++cursor;
            }
        }
        /* The load image ends where the relocation blob begins. */
        payload_size = reloc_start;
    }
    xx_rt_memset(oh, 0, sizeof(oh));
    oh[0] = 'M';
    oh[1] = 'Z';
    if (reloc_count) {
        upx_s16(oh + 6, (uint16_t)reloc_count);
        while (reloc_count & 3U) {
            xx_rt_memset(relocs + (size_t)reloc_count * 4U, 0, 4);
            ++reloc_count;
        }
    }
    reloc_table_size = reloc_count * 4U;
    /* upx writes the smallest header; the original one may have been
     * padded. The recorded original file size gives its true size when the
     * difference is a whole number of paragraphs that holds the table. */
    min_header = 32U + reloc_table_size;
    overlay = file->n > exe_size ? file->n - exe_size : 0;
    out_header = min_header;
    if (info->u_file_size) {
        uint64_t body = (uint64_t)payload_size + overlay;
        if (info->u_file_size >= body) {
            uint64_t candidate = info->u_file_size - body;
            if (candidate >= min_header && candidate <= UINT64_C(0xffff) * 16U && !(candidate % 16U)) out_header = (uint32_t)candidate;
            /* The original header can also have been SMALLER than the
             * smallest one written here (its table at 0x1c, the count not
             * padded to four): nothing records that layout, so the rebuilt
             * file is longer by the header difference only. */
            else if (reloc_count && candidate >= 28U && candidate < min_header && min_header - candidate <= 32U) *size_explained = true;
        }
    }
    upx_s16(oh + 2, (uint16_t)((out_header + payload_size) & 0x1ffU));
    upx_s16(oh + 4, (uint16_t)((out_header + payload_size + 0x1ffU) >> 9));
    upx_s16(oh + 8, (uint16_t)(out_header / 16U));
    xx_rt_memcpy(oh + 10, ih + 10, 2); /* min */
    xx_rt_memcpy(oh + 12, ih + 12, 2); /* max */
    xx_rt_memcpy(oh + 14, ih + 14, 2); /* SS */
    xx_rt_memcpy(oh + 16, ih + 16, 2); /* SP */
    if (flag & UPX_DOS_MAXMEM) {
        if (image_tail < 2U) goto done;
        image_tail -= 2U;
        xx_rt_memcpy(oh + 12, image + image_tail, 2);
    }
    if (flag & UPX_DOS_MINMEM) {
        if (image_tail < 2U) goto done;
        image_tail -= 2U;
        xx_rt_memcpy(oh + 10, image + image_tail, 2);
    }
    if (flag & UPX_DOS_SP) {
        if (image_tail < 2U) goto done;
        image_tail -= 2U;
        xx_rt_memcpy(oh + 16, image + image_tail, 2);
    }
    if (flag & UPX_DOS_SS) {
        if (image_tail < 2U) goto done;
        image_tail -= 2U;
        xx_rt_memcpy(oh + 14, image + image_tail, 2);
    }
    ip = (flag & UPX_DOS_USEJUMP) ? 0U : upx_g32(ih + 28, false);
    if (flag & UPX_DOS_USEJUMP) {
        if (image_tail < 4U) goto done;
        ip = upx_g32(image + image_tail - 4U, false);
    }
    upx_s16(oh + 20, (uint16_t)ip);
    upx_s16(oh + 22, (uint16_t)(ip >> 16));
    /* With relocations the table directly follows the 32-byte header;
     * without, the field points at the end of the header. */
    upx_s16(oh + 24, (uint16_t)((reloc_count || out_header > 0xffffU) ? 32U : out_header));
    total = (uint64_t)out_header + payload_size + overlay;
    if (total > XX_UPX_NATIVE_MAX_OUTPUT) goto done;
    output.p = upx_alloc(total);
    if (!output.p) goto done;
    output.n = total;
    xx_rt_memcpy(output.p, oh, 32);
    if (reloc_table_size) xx_rt_memcpy(output.p + 32, relocs, reloc_table_size);
    xx_rt_memcpy(output.p + out_header, unpacked.p, payload_size);
    if (overlay) xx_rt_memcpy(output.p + out_header + payload_size, file->p + exe_size, (size_t)overlay);
    *result = output;
    ok = true;
done:
    xx_mem_free(relocs);
    xx_mem_free(unpacked.p);
    return ok;
}
static bool upx_unpack_dos(const upx_bytes *file, const xx_upx_native_info *info, upx_bytes *result, bool *size_explained, xx_pd_struct *pd)
{
    if (!info->c_len || !info->u_len || info->u_len > XX_UPX_NATIVE_MAX_OUTPUT) return false;
    if (info->format == UPX_F_DOS_COM || info->format == UPX_F_DOS_SYS) return upx_unpack_com(file, info, result);
    if (info->format == UPX_F_DOS_EXE || info->format == UPX_F_DOS_EXEH) return upx_unpack_exe(file, info, result, size_explained, pd);
    return false;
}

/* ------------------------------------------------------------------------- */

bool xx_upx_native_unpack(xx_io_device *device, int64_t base, xx_upx_native_info *info, uint8_t **image, size_t *image_size, int64_t *tail_offset, int64_t *tail_size,
                          xx_pd_struct *pd)
{
    upx_bytes file = {NULL, 0}, result = {NULL, 0};
    xx_upx_native_info local;
    int64_t total, load, tail_at = 0, tail = 0;
    size_t done = 0;
    bool ok = false, size_explained = false;
    if (image) *image = NULL;
    if (image_size) *image_size = 0;
    if (tail_offset) *tail_offset = 0;
    if (tail_size) *tail_size = 0;
    if (!device || !image || !image_size || !tail_offset || !tail_size || base < 0) return false;
    if (!info) info = &local;
    if (!xx_upx_native_probe(device, base, info, pd)) return false;
    total = xx_io_size(device) - base;
    if (total <= 0) return false;
    load = total;
    if (info->kind == XX_UPX_NATIVE_PE) {
        /* A packed PE can carry any amount of appended data (an installer on
         * a packed stub). Only the image part is needed in memory: find its
         * end from the headers, which a packed file keeps in its first pages. */
        upx_bytes head;
        upx_pe pe;
        head.n = total < (INT64_C(1) << 20) ? (uint64_t)total : (UINT64_C(1) << 20);
        head.p = (uint8_t *)xx_mem_alloc((size_t)head.n + 1U);
        if (!head.p) return false;
        if (!xx_io_read_at(device, base, head.p, (size_t)head.n) || !upx_pe_open(&pe, &head, total) || pe.raw_end <= 0) {
            xx_mem_free(head.p);
            return false;
        }
        if (pe.raw_end < total) load = pe.raw_end;
        xx_mem_free(head.p);
    }
    if ((uint64_t)load > XX_UPX_NATIVE_MAX_OUTPUT) return false;
    file.n = (uint64_t)load;
    file.p = (uint8_t *)xx_mem_alloc((size_t)load + 1U);
    if (!file.p) return false;
    /* Read in cancellable pieces. */
    while (done < (size_t)load) {
        size_t part = (size_t)load - done < (UINT32_C(1) << 22) ? (size_t)load - done : (UINT32_C(1) << 22);
        if (upx_stop(pd) || !xx_io_read_at(device, base + (int64_t)done, file.p + done, part)) goto done;
        done += part;
    }
    switch (info->kind) {
        case XX_UPX_NATIVE_PE: ok = upx_unpack_pe(&file, total, info, &result, &tail_at, &tail, pd); break;
        case XX_UPX_NATIVE_ELF: ok = upx_unpack_elf(&file, info, &result, pd); break;
        case XX_UPX_NATIVE_MACHO: ok = upx_unpack_macho(&file, info, &result, pd); break;
        case XX_UPX_NATIVE_DOS: ok = upx_unpack_dos(&file, info, &result, &size_explained, pd); break;
        default: break;
    }
    /* The rebuilt file must have exactly the recorded original size: a
     * different length means the rebuild lost or invented something. For a
     * PE the record counts the overlay the file had when it was packed (the
     * start of the present overlay), but not data appended afterwards. The other explained
     * exception is a DOS EXE whose original header was smaller than any
     * header that can be written back. */
    if (ok && (upx_stop(pd) || (info->u_file_size && !(result.n <= info->u_file_size && info->u_file_size - result.n <= (uint64_t)tail) && !size_explained))) ok = false;
    if (ok) {
        *tail_offset = tail_at;
        *tail_size = tail;
        *image = result.p;
        *image_size = (size_t)result.n;
        result.p = NULL;
    }
done:
    xx_mem_free(result.p);
    xx_mem_free(file.p);
    return ok;
}
