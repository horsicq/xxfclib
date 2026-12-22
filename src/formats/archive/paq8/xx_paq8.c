/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. PAQ8F/JD/L/O header grammar; level-0 (stored) archives decode natively. */
#include "xxfclib/formats/archive/paq8/xx_paq8.h"
#include "xxfclib/algo/paq8l_store/xx_paq8l_store.h"
#include "../../xx_legacy_archive.h"
typedef struct paq_member {
    uint32_t at, size, name, length;
} paq_member;
static bool pq_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t at = 0, count = 0, total = 0, cap = 0, revision = 0;
    paq_member *members = NULL;
    uint32_t *sizes = NULL;
    uint8_t *out = NULL;
    bool ok = false;
    const char *names[] = {"paq8l", "paq8f", "paq8jd", "paq8o"};
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t n = (uint32_t)strlen(names[i]);
        if (b->n >= n + 6U && !memcmp(b->p, names[i], n) && b->p[n] == ' ' && b->p[n + 1] == '-' && b->p[n + 2] >= '0' && b->p[n + 2] <= '9' && b->p[n + 3] == 13 &&
            b->p[n + 4] == 10) {
            at = n + 5U;
            revision = i;
            break;
        }
    }
    if (!at) return ac_error(b, "PAQ8 revision unsupported; supported revisions F/JD/L/O");
    /* Only level 0 of PAQ8L (and the identically framed PAQ8F) is a stored
     * stream; levels 1..9 and the other revisions are context-mixing coders. */
    if (revision > 1U || b->p[at - 3U] != '0') return ac_error(b, "PAQ8 context-mixing levels are not supported; only stored (-0) PAQ8L/PAQ8F archives");
    while (at < b->n && b->p[at] != 26U) {
        uint32_t size = 0, start, end;
        unsigned digits = 0;
        if (!ac_poll(b)) goto done;
        while (at < b->n && b->p[at] >= '0' && b->p[at] <= '9') {
            unsigned d = b->p[at++] - '0';
            if (size > (AC_MAX_BYTES - d) / 10U) goto done;
            size = size * 10U + d;
            ++digits;
        }
        if (!digits || at >= b->n || b->p[at++] != 9U || size > AC_MAX_BYTES - total || count == AC_MAX_MEMBERS) {
            goto done;
        }
        start = at;
        /* A member line ends at LF; the original reader drops the CR before it. */
        while (at < b->n && b->p[at] != 13U && b->p[at] != 10U) {
            if (b->p[at] < 32U || b->p[at] == 127U || at - start >= 4096U) goto done;
            ++at;
        }
        end = at;
        while (at < b->n && b->p[at] == 13U) ++at;
        if (end == start || at >= b->n || b->p[at] != 10U) {
            goto done;
        }
        ++at;
        if (count == cap) {
            uint32_t next = cap ? cap * 2U : 8U;
            uint64_t bytes = (uint64_t)next * sizeof(*members);
            paq_member *m;
            if (bytes > b->limit - b->used) goto done;
            m = (paq_member *)xx_mem_realloc(members, (size_t)bytes);
            if (!m) goto done;
            members = m;
            b->used += (next - cap) * sizeof(*members);
            cap = next;
        }
        members[count].at = total;
        members[count].size = size;
        members[count].name = start;
        members[count].length = end - start;
        ++count;
        total += size;
    }
    if (!count || at >= b->n || b->p[at++] != 26U) {
        goto done;
    }
    /* The data stream is one frame sequence for all members, in header order. */
    sizes = (uint32_t *)ac_alloc(b, count * (uint32_t)sizeof(*sizes));
    if (!sizes) goto done;
    for (uint32_t i = 0; i < count; ++i) sizes[i] = members[i].size;
    out = ac_alloc(b, total);
    if (!out || !xx_paq8l_store_decode(b->p + at, b->n - at, out, total, sizes, count, b->pd)) goto done;
    for (uint32_t i = 0; i < count; ++i) {
        char name[128];
        uint8_t *member = ac_alloc(b, members[i].size);
        uint32_t length = members[i].length;
        if (!member) goto done;
        if (length > 96U) length = 96U;
        memcpy(name, b->p + members[i].name, length);
        name[length] = 0;
        memcpy(member, out + members[i].at, members[i].size);
        if (!ac_memory(f, s, b, name, member, members[i].size, members[i].size, 1)) goto done; /* stored: packed = plain */
    }
    ok = true;
done:
    ac_release(b, out, total);
    ac_release(b, (uint8_t *)sizes, count * (uint32_t)sizeof(*sizes));
    if (members) {
        xx_mem_free(members);
        b->used -= (uint64_t)cap * sizeof(*members);
    }
    return ok;
}
AC_PARSE(pq_parse)
AC_DEFINE(paq8, XX_FILE_TYPE_PAQ8, "paq8l")
