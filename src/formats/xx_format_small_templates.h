/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_FORMAT_SMALL_TEMPLATES_H
#define XX_FORMAT_SMALL_TEMPLATES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>

/* Requires pm_available and pm_read; a zero byte must follow at least one byte, within 4096 reads.
 * Sole function-body statement; enclosing arguments: f, at, end.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_FORMAT_ZNAME_NONEMPTY_BODY(f, at, end) \
{ \
    uint8_t c; \
    uint64_t i; \
    if (at >= end || end > (uint64_t)pm_available(f)) return false; \
    for (i = 0; i < 4096 && at + i < end; ++i) { \
        if (!pm_read(f, (int64_t)(at + i), &c, 1)) return false; \
        if (!c) return i != 0; \
    } \
    return false; \
}

/* Requires pm_available and pm_read; empty controls acceptance of an initial zero byte.
 * Sole function-body statement; enclosing arguments: f, at, end, empty.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_FORMAT_ZNAME_OPTIONAL_BODY(f, at, end, empty) \
{ \
    uint8_t c; \
    uint64_t i; \
    if (at >= end || end > (uint64_t)pm_available(f)) return false; \
    for (i = 0; i < 4096 && at + i < end; ++i) { \
        if (!pm_read(f, (int64_t)(at + i), &c, 1)) return false; \
        if (!c) return empty || i != 0; \
    } \
    return false; \
}

/* Requires span. Preserves zero-length ranges, overlap checks and count update order.
 * Sole function-body statement; enclosing arguments: r, nr, max, at, n, lo, end.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_FORMAT_RESERVE_RANGES_BODY(r, nr, max, at, n, lo, end) \
{ \
    unsigned i; \
    if (*nr >= max || at < lo || !span(at, n, end)) return false; \
    for (i = 0; i < *nr; ++i) \
        if (n && r[i].n && at < r[i].at + r[i].n && r[i].at < at + n) return false; \
    r[*nr].at = at; \
    r[*nr].n = n; \
    ++*nr; \
    return true; \
}

/* Requires span and overlap. Uses the caller-defined overlap policy unchanged.
 * Sole function-body statement; enclosing arguments: r, count, maximum, at, n, lower, end.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_FORMAT_RESERVE_OVERLAP_BODY(r, count, maximum, at, n, lower, end) \
{ \
    unsigned i; \
    if (*count >= maximum || at < lower || !span(at, n, end)) return false; \
    for (i = 0; i < *count; ++i) \
        if (overlap(at, n, r[i].at, r[i].n)) return false; \
    r[*count].at = at; \
    r[*count].n = n; \
    ++*count; \
    return true; \
}

/* Printable-byte scan; preserves cursor movement on failure and the inclusive maximum bound. */
static inline bool xx_format_scan_printable_cstr ( const uint8_t * b , uint64_t * at , uint64_t end , uint64_t maximum , bool empty )
{
    uint64_t start = *at;
    while (*at < end && *at - start <= maximum) {
        uint8_t c = b[(*at)++];
        if (!c) return empty || *at > start + 1;
        if (c < 32 || c == 127) return false;
    }
    return false;
}

/* Requires span, pm_available, pm_add and pm_stream; preserves the 4096 member cap and overlap order.
 * Sole function-body statement; enclosing arguments: f, s, name, at, n, total.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_FORMAT_EMIT_DISJOINT_BODY(f, s, name, at, n, total) \
{ \
    size_t i; \
    if (!span(at, n, total) || total > (uint64_t)pm_available(f) || s->count >= 4096) return false; \
    for (i = 0; i < s->count; ++i) { \
        uint64_t a = (uint64_t)(s->items[i].offset - f->base_address), b = (uint64_t)s->items[i].size; \
        if (n && b && at < a + b && a < at + n) return false; \
    } \
    return pm_add(f, s, name, (int64_t)at, (int64_t)n); \
}

/* Requires span and pm_add; preserves the 4096 member cap and short-circuit evaluation.
 * Sole function-body statement; enclosing arguments: f, s, label, a, n, e.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_FORMAT_EMIT_RANGE_BODY(f, s, label, a, n, e) \
{ \
    return span(a, n, e) && s->count < 4096 && pm_add(f, s, label, (int64_t)a, (int64_t)n); \
}

/* Requires cb_view, cb_parse, cb_view_free and cb_record. Parse precedes allocation; empty index remains -1.
 * Sole function-body statement; enclosing arguments: self, options, pd.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_CBM_RECORDS_CREATE_BODY(self, options, pd) \
{ \
    cb_view *v = cb_parse(self, pd); \
    xx_archive_record_state *state; \
    if (!v) return NULL; \
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state)); \
    if (!state) { \
        cb_view_free(v); \
        return NULL; \
    } \
    xx_archive_record_state_init(state, self); \
    state->internal_state = v; \
    state->free_internal = cb_view_free; \
    state->total_records = (int64_t)v->count; \
    if (!xx_format_append_options(&state->options, options) || (v->count && !cb_record(&state->current_record, v, v->members))) { \
        xx_archive_record_state_free(state); \
        return NULL; \
    } \
    state->has_record = v->count != 0U; \
    state->current_index = v->count ? 0 : -1; \
    return state; \
}

/* Cancellation guard precedes cleanup and initialization; EOF returns false.
 * Sole function-body statement; enclosing arguments: self, state, pd.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_FORMAT_RECORDS_EOF_BODY(self, state, pd) \
{ \
    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) { \
        return false; \
    } \
    xx_archive_record_cleanup(&state->current_record); \
    xx_archive_record_init(&state->current_record); \
    state->has_record = false; \
    return false; \
}

/* Legacy EOF policy explicitly ignores pd and does not require has_record.
 * Sole function-body statement; enclosing arguments: self, state, pd.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_FORMAT_RECORDS_EOF_IGNORE_PD_BODY(self, state, pd) \
{ \
    (void)pd; \
    if (!self || !state || state->format != self) return false; \
    xx_archive_record_cleanup(&state->current_record); \
    xx_archive_record_init(&state->current_record); \
    state->has_record = false; \
    return false; \
}

/* Requires cb_view, cb_stopped and cb_record; preserves CBM EOF index and current-record behavior.
 * Sole function-body statement; enclosing arguments: self, state, pd.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_CBM_RECORDS_NEXT_BODY(self, state, pd) \
{ \
    cb_view *v; \
    if (!self || !state || state->format != self || !state->has_record || !(v = (cb_view *)state->internal_state) || cb_stopped(pd)) return false; \
    if (v->index + 1U >= v->count) { \
        v->index = v->count; \
        state->has_record = false; \
        state->current_index = -1; \
        xx_archive_record_cleanup(&state->current_record); \
        xx_archive_record_init(&state->current_record); \
        return false; \
    } \
    if (!cb_record(&state->current_record, v, v->members + v->index + 1U)) { \
        state->has_record = false; \
        return false; \
    } \
    ++v->index; \
    ++state->current_index; \
    return true; \
}

#endif /* XX_FORMAT_SMALL_TEMPLATES_H */
