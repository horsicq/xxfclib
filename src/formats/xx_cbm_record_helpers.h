/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_CBM_RECORD_HELPERS_H
#define XX_CBM_RECORD_HELPERS_H

/* Typed sector-chain extraction; requires cb_view, cb_member, cb_limits, cb_stopped, cb_work, cb_read_abs and CB_SECTOR at the use site.
 * Sole function-body statement; enclosing arguments: self, state, destination, pd.
 * Types and dependencies resolve at the use site; arguments must be the enclosing identifiers. */
#define XX_CBM_EXTRACT_RECORD_BODY(self, state, destination, pd) \
{ \
    cb_view *v; \
    const cb_member *m; \
    uint8_t *buffer; \
    uint32_t done = 0U; \
    size_t buffer_size; \
    bool ok = true; \
    unsigned block; \
    if (!self || !self->device || destination == self->device || !state || state->format != self || !state->has_record || !(v = (cb_view *)state->internal_state) || \
        v->index >= v->count || cb_stopped(pd)) \
        return false; \
    m = v->members + v->index; \
    if (!cb_limits(self, state, v, m, &buffer_size)) return false; \
    if (!buffer_size) return true; \
    buffer = (uint8_t *)xx_mem_alloc(buffer_size); \
    if (!buffer) return false; \
    for (block = 0U; block < m->blocks && done < m->size; ++block) { \
        size_t part = m->size - done, written = 0U; \
        uint16_t sector = v->chain[(size_t)m->first_chain + block]; \
        if (part > 254U) part = 254U; \
        if (part > buffer_size) part = buffer_size; \
        if (!cb_work(v, pd) || !cb_read_abs(v, (uint64_t)sector * CB_SECTOR + 2U, buffer, part, pd)) { \
            ok = false; \
            break; \
        } \
        while (destination && written < part && !cb_stopped(pd)) { \
            ssize_t got = xx_io_write(destination, buffer + written, part - written); \
            if (got <= 0 || (size_t)got > part - written) { \
                ok = false; \
                break; \
            } \
            written += (size_t)got; \
        } \
        if (!ok || cb_stopped(pd)) { \
            ok = false; \
            break; \
        } \
        done += (uint32_t)part; \
    } \
    xx_mem_free(buffer); \
    return ok && done == m->size && !cb_stopped(pd); \
}

#endif /* XX_CBM_RECORD_HELPERS_H */
