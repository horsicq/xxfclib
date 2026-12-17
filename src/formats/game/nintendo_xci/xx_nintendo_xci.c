/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * XCI gamecard images expose the unencrypted HFS0 partitions. NCA payloads
 * are returned unchanged; this reader does not interpret encrypted headers.
 * Layout: https://github.com/SciresM/hactool/blob/master/xci.h
 */
#include "../../xx_archive_reader_templates.h"
#include "../nintendo_hfs0/xx_nintendo_partition.h"
#include "xxfclib/formats/game/nintendo_xci/xx_nintendo_xci.h"

typedef struct xci_member_hash {
    uint32_t length;
    uint8_t digest[XX_SHA256_DIGEST_SIZE];
} xci_member_hash;

static bool xci_copy_checked(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    const xci_member_hash *expected = (const xci_member_hash *)m->context;
    uint8_t digest[XX_SHA256_DIGEST_SIZE];
    size_t capacity = xx_get_file_buffer_size();
    uint8_t *buffer = NULL;
    int64_t consumed = 0;
    bool ok = false;

    /* Check before writing so failed integrity checks never publish bytes. */
    if (!xx_sha256_device(f->device, m->offset, expected->length, digest, sizeof(digest), pd) ||
        xx_mem_compare(digest, expected->digest, sizeof(digest))) return false;
    if (!m->size) return true;
    if (m->size < (int64_t)capacity) capacity = (size_t)m->size;
    if (!capacity || !(buffer = (uint8_t *)xx_mem_alloc(capacity))) return false;
    while (consumed < m->size) {
        int64_t left = m->size - consumed;
        size_t count = (uint64_t)left > capacity ? capacity : (size_t)left;
        size_t sent = 0;
        if ((pd && xx_pd_is_stopped(pd)) || !pm_read(f, m->offset - f->base_address + consumed, buffer, count)) goto done;
        while (out && sent < count) {
            ssize_t n = xx_io_write(out, buffer + sent, count - sent);
            if (n <= 0 || (size_t)n > count - sent) goto done;
            sent += (size_t)n;
        }
        consumed += (int64_t)count;
    }
    ok = !pd || !xx_pd_is_stopped(pd);
done:
    xx_mem_free(buffer);
    return ok;
}

static bool xci_add_file(Abstractformat *f, pm_stream *s, const nx_partition_entry *e, const char *parent)
{
    xci_member_hash *expected;
    pm_member *m;
    if (!nx_partition_add(f, s, e, parent, false)) return false;
    if (!e->hashed_size && !nx_partition_has_hash(e->hash)) return true;
    expected = (xci_member_hash *)xx_mem_alloc(sizeof(*expected));
    if (!expected) return false;
    expected->length = e->hashed_size;
    xx_rt_memcpy(expected->digest, e->hash, sizeof(expected->digest));
    m = &s->items[s->count - 1U];
    m->context = expected;
    m->free_context = xx_mem_free;
    m->read_all = xci_copy_checked;
    return true;
}

static bool xci_check_root_hash(Abstractformat *f, uint64_t offset, uint64_t size, const uint8_t *expected, xx_pd_struct *pd)
{
    xx_sha256_context sha, plain;
    uint8_t chunk[4096], digest[XX_SHA256_DIGEST_SIZE];
    const uint8_t region_china = 1U;
    if (!nx_partition_has_hash(expected)) return true;
    if (!xx_sha256_init(&sha)) return false;
    while (size) {
        size_t n = size > sizeof(chunk) ? sizeof(chunk) : (size_t)size;
        if ((pd && xx_pd_is_stopped(pd)) || !pm_read(f, (int64_t)offset, chunk, n)) return false;
        xx_sha256_update(&sha, chunk, n);
        offset += n;
        size -= n;
    }
    plain = sha;
    if (xx_sha256_final(&plain, digest, sizeof(digest)) && !xx_mem_compare(digest, expected, sizeof(digest))) return true;
    /* This regional variant appends a public compatibility byte only to
     * the root header digest, not to the child partition or member hashes. */
    xx_sha256_update(&sha, &region_china, sizeof(region_china));
    return xx_sha256_final(&sha, digest, sizeof(digest)) && !xx_mem_compare(digest, expected, sizeof(digest));
}

static bool xci_root(Abstractformat *f, nx_partition *root, uint64_t base, uint64_t total, xx_pd_struct *pd)
{
    uint8_t header[0x60];
    uint64_t root_at, declared_size;
    if (base > total || total - base < 0x200U || !pm_read(f, (int64_t)(base + 0x100U), header, sizeof(header)) ||
        xx_rt_memcmp(header, "HEAD", 4U)) return false;
    root_at = xx_data_get_le64(header + 0x30U);
    declared_size = xx_data_get_le64(header + 0x38U);
    if (root_at < 0x200U || root_at > total - base ||
        !nx_partition_load(f, root, base + root_at, total, true, 4U, pd)) return false;
    if (!root->count || (declared_size && declared_size != root->header_size)) return false;
    return xci_check_root_hash(f, base + root_at, root->header_size, header + 0x40U, pd);
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    nx_partition root = {0}, child = {0};
    int64_t available = pm_available(f);
    uint32_t i, j;
    bool ok = false;
    if (available < 0) return false;
    if (!xci_root(f, &root, 0, (uint64_t)available, pd)) {
        nx_partition_clear(&root);
        if (!xci_root(f, &root, 0x1000U, (uint64_t)available, pd)) goto done;
    }
    for (i = 0; i < root.count; ++i) {
        nx_partition_entry *part = &root.entries[i];
        uint8_t magic[4];
        if (pd && xx_pd_is_stopped(pd)) goto done;
        if (part->size >= sizeof(magic)) {
            if (!pm_read(f, (int64_t)part->offset, magic, sizeof(magic))) goto done;
            if (!xx_rt_memcmp(magic, "HFS0", sizeof(magic))) {
                if (!nx_partition_load(f, &child, part->offset, part->offset + part->size, true, 65536U, pd) ||
                    part->hashed_size > child.header_size || !nx_partition_verify(f, part, pd) ||
                    !nx_partition_add(f, s, part, NULL, true)) goto done;
                for (j = 0; j < child.count; ++j)
                    if (!xci_add_file(f, s, &child.entries[j], part->name)) goto done;
                nx_partition_clear(&child);
                continue;
            }
        }
        if (!xci_add_file(f, s, part, NULL)) goto done;
    }
    s->size = (int64_t)root.end;
    ok = true;
done:
    nx_partition_clear(&child);
    nx_partition_clear(&root);
    return ok;
}

void xx_nintendo_xci_init(xx_nintendo_xci *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_NINTENDO_XCI, "xci")
xx_nintendo_xci *xx_nintendo_xci_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_nintendo_xci, r, xx_nintendo_xci_init, d, b)
void xx_nintendo_xci_destroy(xx_nintendo_xci *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_nintendo_xci_free(xx_nintendo_xci *r)
{
    if (r) {
        xx_nintendo_xci_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_nintendo_xci_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_nintendo_xci_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
