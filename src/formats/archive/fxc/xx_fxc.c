/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * FlexCompress (FXC) archive, the ZIP-shaped generation. The records are
 * those of ZIP under other signatures:
 *
 *   local header     61 5c 04 05   ("a\" 04 05), 30 bytes + name + extra
 *   central header   61 5c 02 03   ("a\" 02 03), 46 bytes + name + extra + comment
 *   end record       41 41 05 06   ("AA" 05 06), 22 bytes + comment
 *
 * with ZIP's field layout (flags, method, DOS time/date, CRC-32, packed size,
 * size, name length, ..., local header offset). Version words are 0x4114 and
 * the method word is 0xfe in every sample.
 *
 * Flag bit 0 marks an encrypted member. Its name is then encrypted too, with
 * a key that is the same for every archive (the cipher is EID's Rijndael
 * variant, feedback starting from sixteen 0xff bytes): names are readable
 * without a password. The member data is not: it is
 *
 *   +0   u16 0, u16 method (8 = Deflate), u32 packed size (the header's),
 *        u32 size, u32 CRC-32, u32 1, u32 0x0102
 *   +24  20 bytes that differ per member (a digest)
 *   +44  6 zero bytes, u32 n = packed size - 54
 *   +54  n bytes encrypted in 16-byte blocks under the archive's password
 *
 * This reader lists such an archive and reports its members as encrypted;
 * the password scheme is not known, so nothing is decrypted. A member without
 * flag bit 0 was never seen: its payload layout is not known either, and it
 * fails on extraction instead of being guessed.
 */
#include "xxfclib/formats/archive/fxc/xx_fxc.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/eid/xx_eid_crypto.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/strings/xx_string.h"
#include <stdio.h>
#include <string.h>

#define FXC_LOCAL 0x05045c61U
#define FXC_CENTRAL 0x03025c61U
#define FXC_END 0x06054141U
#define FXC_MAX_DIRECTORY (64U * 1024U * 1024U)
#define FXC_MAX_NAME 1024U
#define FXC_DATA_PREFIX 54U

/* The name key every FlexCompress build of this generation carries. */
static const uint8_t fxc_name_key[32] = {0x56, 0x58, 0x35, 0x55, 0x6a, 0xc8, 0x38, 0x5a, 0x4f, 0x54, 0x06, 0xe1, 0xe7, 0xf7, 0x75, 0x75,
                                         0xdc, 0xc4, 0x24, 0x4b, 0x48, 0xa3, 0xe1, 0x40, 0x25, 0x97, 0xc8, 0x3a, 0xa9, 0xf0, 0x86, 0xb5};

static uint32_t fxc_u16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}
static uint32_t fxc_u32(const uint8_t *p)
{
    return fxc_u16(p) | (fxc_u16(p + 2) << 16);
}

static bool fxc_refuse_encrypted(Abstractformat *f, pm_member *m, xx_io_device *output, xx_pd_struct *pd)
{
    (void)f;
    (void)m;
    (void)output;
    if (pd && !xx_pd_is_stopped(pd)) xx_pd_set_error(pd, 1, "FlexCompress member is encrypted with the archive's password; only its name can be read");
    return false;
}
static bool fxc_refuse_plain(Abstractformat *f, pm_member *m, xx_io_device *output, xx_pd_struct *pd)
{
    (void)f;
    (void)m;
    (void)output;
    if (pd && !xx_pd_is_stopped(pd)) xx_pd_set_error(pd, 1, "FlexCompress member without encryption: this payload layout is not supported");
    return false;
}

/* A relative '/' path of printable ASCII, as the reference reader requires of
 * a decrypted name; no rooted path, drive, "." or ".." component. */
static char *fxc_path(const uint8_t *raw, size_t n)
{
    char *name = (char *)xx_mem_alloc(n + 1U);
    size_t i, start = 0;
    if (!name || !n) goto bad;
    for (i = 0; i < n; ++i) {
        uint8_t c = raw[i];
        if (c < 0x20U || c > 0x7eU || c == ':') goto bad;
        name[i] = c == '\\' ? '/' : (char)c;
    }
    name[n] = 0;
    for (i = 0; i <= n; ++i)
        if (!name[i] || name[i] == '/') {
            size_t z = i - start;
            /* A directory entry ends in a separator: only that empty tail is allowed. */
            if ((!z && i != n) || (!z && !i) || (z == 1U && name[start] == '.') || (z == 2U && name[start] == '.' && name[start + 1U] == '.')) goto bad;
            start = i + 1U;
        }
    return name;
bad:
    xx_mem_free(name);
    return NULL;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    xx_legacy_archive_info *r = (xx_legacy_archive_info *)f;
    uint8_t head[4], end[22], local[30], prefix[FXC_DATA_PREFIX], plain_name[FXC_MAX_NAME];
    uint8_t *directory = NULL;
    const xx_var *v;
    uint64_t limit = UINT64_C(256) * 1024U * 1024U, used;
    int64_t n = pm_available(f);
    uint32_t count, directory_size, directory_at, at = 0, index;
    bool ok = false;
    r->incomplete = false;
    r->note = NULL;
    r->number_of_records = 0;
    /* The end record closes the file: these archives carry no comment. */
    if ((pd && xx_pd_is_stopped(pd)) || n < 30 + 46 + 22 || n > (int64_t)UINT32_MAX || !pm_read(f, 0, head, sizeof(head)) || fxc_u32(head) != FXC_LOCAL ||
        !pm_read(f, n - 22, end, sizeof(end)) || fxc_u32(end) != FXC_END || fxc_u16(end + 4) || fxc_u16(end + 6) || fxc_u16(end + 20))
        return false;
    count = fxc_u16(end + 10);
    directory_size = fxc_u32(end + 12);
    directory_at = fxc_u32(end + 16);
    if (!count || count != fxc_u16(end + 8) || directory_size > FXC_MAX_DIRECTORY || (uint64_t)count * 47U > directory_size ||
        (uint64_t)directory_at + directory_size != (uint64_t)n - 22U)
        return false;
    v = ac_option(f, XX_META_ID_OPT_MEMORY_LIMIT);
    if (v) limit = xx_var_get_u64(v);
    used = sizeof(pm_stream) + (uint64_t)directory_size;
    if (used > limit || !(directory = (uint8_t *)xx_mem_alloc(directory_size)) || !pm_read(f, (int64_t)directory_at, directory, directory_size)) goto done;
    for (index = 0; index < count; ++index) {
        const uint8_t *c;
        uint32_t flags, packed, size, name_size, extra_size, comment_size, local_at, data_at;
        char *name;
        pm_member *m;
        if ((pd && xx_pd_is_stopped(pd)) || directory_size - at < 46U) goto done;
        c = directory + at;
        flags = fxc_u16(c + 8);
        packed = fxc_u32(c + 20);
        size = fxc_u32(c + 24);
        name_size = fxc_u16(c + 28);
        extra_size = fxc_u16(c + 30);
        comment_size = fxc_u16(c + 32);
        local_at = fxc_u32(c + 42);
        if (fxc_u32(c) != FXC_CENTRAL || !name_size || name_size > FXC_MAX_NAME || name_size + extra_size + comment_size > directory_size - at - 46U ||
            local_at > directory_at || directory_at - local_at < 30U || !pm_read(f, (int64_t)local_at, local, sizeof(local)) || fxc_u32(local) != FXC_LOCAL ||
            fxc_u16(local + 26) != name_size)
            goto done;
        data_at = local_at + 30U + name_size + fxc_u16(local + 28);
        if (data_at > directory_at || packed > directory_at - data_at) goto done;
        if (flags & 1U) {
            if (!xx_eid_rijndael_decrypt_raw_start(c + 46, name_size, fxc_name_key, plain_name)) goto done;
            /* The data prefix repeats the header: a cheap proof of the layout. */
            if (packed < FXC_DATA_PREFIX || !pm_read(f, (int64_t)data_at, prefix, sizeof(prefix)) || fxc_u32(prefix + 4) != packed || fxc_u32(prefix + 8) != size ||
                fxc_u32(prefix + 50) != packed - FXC_DATA_PREFIX)
                goto done;
        } else memcpy(plain_name, c + 46, name_size);
        used += (s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity : 8U) * sizeof(pm_member) : 0U) + name_size + 1U;
        if (used > limit || !(name = fxc_path(plain_name, name_size))) goto done;
        if (!pm_add(f, s, "member", (int64_t)data_at, (int64_t)packed)) {
            xx_mem_free(name);
            goto done;
        }
        m = &s->items[s->count - 1U];
        m->display_name = name;
        m->size = size;
        m->compression_method = (uint16_t)fxc_u16(c + 10);
        if (name[name_size - 1U] == '/' && !size) m->directory = true;
        else if (flags & 1U) {
            m->source_encrypted = true;
            m->read_all = fxc_refuse_encrypted;
        } else m->read_all = fxc_refuse_plain;
        at += 46U + name_size + extra_size + comment_size;
    }
    ok = at == directory_size;
done:
    xx_mem_free(directory);
    if (ok) {
        s->size = n;
        r->number_of_records = s->count;
    } else if (pd && !pd->last_error && !xx_pd_is_stopped(pd)) xx_pd_set_error(pd, 1, "FlexCompress directory does not hold up");
    return ok;
}
AC_DEFINE(fxc, XX_FILE_TYPE_FXC, "fxc")
