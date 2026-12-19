/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT
 * Private tiz1/tiz2 solid zlib reader. Included after PE boundary helpers. */
#include "../../xx_payload_members.h"
#include "../../xx_archive_output_name.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/adler32/xx_adler32.h"
#define TL_CAP UINT64_C(268435456)
#define TL_WORK UINT64_C(1048576)

typedef struct tl_member {
    uint64_t resident;
} tl_member;

static uint32_t tl_u32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t tl_budget(Abstractformat *f)
{
    const xx_var *v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    uint64_t n = v ? xx_var_get_u64(v) : TL_CAP;
    return n < TL_CAP ? n : TL_CAP;
}

/* This is also the detector: only headers are read, never the solid stream. */
static bool tl_locate(Abstractformat *f, int64_t *offset)
{
    uint8_t h[10];
    int64_t n = pm_available(f), at, saved;
    bool ok = false;
    if (!f || !f->device || (saved = xx_io_tell(f->device)) < 0) return false;
    if (n < 14 || !tz_payload_start(f, n, &at) || !pm_read(f, at, h, sizeof(h)) ||
        (xx_rt_memcmp(h, "tiz1", 4U) && xx_rt_memcmp(h, "tiz2", 4U)) || tl_u32(h + 4U) != 1U ||
        !xx_zlib_stream_header_is_valid(h + 8U, 2U)) goto done;
    *offset = at;
    ok = true;
done:
    if (xx_io_seek64(f->device, saved, SEEK_SET) != 0) ok = false;
    return ok;
}

static bool tl_read_all(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    tl_member *c = (tl_member *)m->context;
    size_t at = 0;
    const xx_var *v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    if (!c || c->resident > tl_budget(f)) return false;
    if (v && (uint64_t)m->size > xx_var_get_u64(v)) return false;
    while (at < (uint64_t)m->size) {
        size_t n = (uint64_t)m->size - at > 16384U ? 16384U : (size_t)m->size - at;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (out) {
            ssize_t w = xx_io_write(out, m->memory + at, n);
            if (w <= 0 || (size_t)w > n) return false;
            at += (size_t)w;
        } else at += n;
    }
    return !(pd && xx_pd_is_stopped(pd));
}

/* Parse deflate output as it arrives. Retain member buffers, without packed
 * or duplicate decoded images. Publish only after the Adler-32 matches. */
typedef struct tl_sink {
    Abstractformat *format;
    pm_stream *stream;
    xx_pd_struct *pd;
    int64_t offset, packed;
    uint64_t budget, retained, maximum;
    uint32_t adler;
    size_t used, name_size, data_used;
    uint8_t header[40U + 1024U];
    pm_member *current;
    bool bad;
} tl_sink;

static bool tl_sink_member(tl_sink *s)
{
    pm_stream *stream = s->stream;
    uint32_t size = tl_u32(s->header + 8U);
    size_t i, capacity, allocation;
    uint64_t need;
    char raw[1025], *safe = NULL, *name = NULL;
    tl_member *ctx = NULL;
    pm_member *m;
    if (stream->count >= 100000U || size > INT32_MAX || size > s->maximum) return false;
    for (i = 0U; i < s->name_size; ++i) if (s->header[40U + i] == 0U) return false;
    xx_rt_memcpy(raw, s->header + 40U, s->name_size);
    raw[s->name_size] = 0;
    safe = xx_archive_output_name(raw, 1252, 0);
    if (!safe) return false;
    allocation = xx_rt_strlen(safe) + 16U;
    capacity = stream->count == stream->capacity ? (stream->capacity ? stream->capacity * 2U : 8U) : stream->capacity;
    need = s->retained + (uint64_t)(capacity - stream->capacity) * sizeof(pm_member) + sizeof(tl_member) + allocation + (size ? size : 1U);
    if (need > s->budget - TL_WORK) goto fail;
    name = (char *)xx_mem_alloc(allocation);
    ctx = (tl_member *)xx_mem_alloc(sizeof(*ctx));
    if (!name || !ctx) goto fail;
    (void)xx_rt_snprintf(name, allocation, "%04u-%s", (unsigned)stream->count, safe);
    if (!pm_add(s->format, stream, raw, s->offset, s->packed)) goto fail;
    m = &stream->items[stream->count - 1U];
    m->display_name = name;
    m->context = ctx;
    m->free_context = xx_mem_free;
    m->read_all = tl_read_all;
    m->size = size;
    m->compression_method = 8;
    ctx->resident = 0U;
    m->memory = (uint8_t *)xx_mem_alloc(size ? size : 1U);
    xx_mem_free(safe);
    if (!m->memory) return false;
    s->retained = need;
    s->current = size ? m : NULL;
    s->data_used = 0U;
    s->used = s->name_size = 0U;
    return true;
fail:
    xx_mem_free(safe);
    xx_mem_free(name);
    xx_mem_free(ctx);
    return false;
}

static ssize_t tl_sink_write(xx_io_device *device, const void *buffer, size_t count)
{
    tl_sink *s = (tl_sink *)device->priv;
    const uint8_t *p = (const uint8_t *)buffer;
    size_t done = 0U;
    if (!s || s->bad || (!buffer && count)) return -1;
    s->adler = xx_adler32_update(s->adler, buffer, count);
    while (done < count) {
        size_t want;
        if (s->pd && xx_pd_is_stopped(s->pd)) goto fail;
        if (s->current) {
            want = (size_t)s->current->size - s->data_used;
            if (want > count - done) want = count - done;
            xx_rt_memcpy(s->current->memory + s->data_used, p + done, want);
            s->data_used += want;
            done += want;
            if (s->data_used == (uint64_t)s->current->size) s->current = NULL;
            continue;
        }
        want = (s->used < 40U ? 40U : 40U + s->name_size) - s->used;
        if (want > count - done) want = count - done;
        xx_rt_memcpy(s->header + s->used, p + done, want);
        s->used += want;
        done += want;
        if (s->used == 40U && s->name_size == 0U) {
            if (xx_rt_memcmp(s->header, "tzff", 4U)) goto fail;
            s->name_size = tz_le16(s->header + 38U);
            if (s->name_size == 0U || s->name_size > 1024U) goto fail;
        }
        if (s->name_size && s->used == 40U + s->name_size && !tl_sink_member(s)) goto fail;
    }
    return (ssize_t)count;
fail:
    s->bad = true;
    return -1;
}

/* pm_parse() (xx_tarma_v9.h) picks this parser when tl_locate() matches. */
static bool tl_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t at, total = pm_available(f), consumed;
    uint8_t header[2], trailer[4];
    size_t i;
    tl_sink sink;
    xx_io_device output;
    const xx_var *v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    uint64_t budget = tl_budget(f);
    if (budget <= TL_WORK || (pd && xx_pd_is_stopped(pd)) || !tl_locate(f, &at) || total - at < 14 ||
        !pm_read(f, at + 8, header, sizeof(header)) || !xx_zlib_stream_header_is_valid(header, sizeof(header)) || (header[1] & 32U)) return false;
    xx_mem_zero(&sink, sizeof(sink));
    xx_mem_zero(&output, sizeof(output));
    sink.format = f;
    sink.stream = s;
    sink.pd = pd;
    sink.offset = at + 8;
    sink.packed = total - at - 8;
    sink.budget = budget;
    sink.retained = sizeof(pm_stream);
    sink.maximum = v ? xx_var_get_u64(v) : TL_CAP;
    sink.adler = 1U;
    output.write = tl_sink_write;
    output.priv = &sink;
    if (!xx_deflate_unpack_device_ex(f->device, f->base_address + at + 10, total - at - 10, &output, false,
                                     (size_t)1U << ((header[0] >> 4U) + 8U), NULL, 0U, &consumed, pd) ||
        sink.bad || sink.current || sink.used || !s->count || consumed < 1 || consumed > total - at - 14 ||
        !pm_read(f, at + 10 + consumed, trailer, sizeof(trailer)) ||
        sink.adler != (((uint32_t)trailer[0] << 24U) | ((uint32_t)trailer[1] << 16U) | ((uint32_t)trailer[2] << 8U) | trailer[3])) return false;
    for (i = 0U; i < s->count; ++i) {
        ((tl_member *)s->items[i].context)->resident = sink.retained;
        s->items[i].packed_size = consumed + 6;
    }
    s->size = at + 14 + consumed;
    return !(pd && xx_pd_is_stopped(pd));
}

static bool tl_selected(Abstractformat *f)
{
    return f && f->create_archive_records_reading == pm_create_records;
}

static bool tl_to_device(Abstractformat *f, xx_archive_record_state *state, xx_io_device *destination, xx_pd_struct *pd)
{
    pm_stream *s;
    if (!f || !state || state->format != f || !state->has_record || !(s = (pm_stream *)state->internal_state) || s->index >= s->count) return false;
    /* Each member carries its reader: tl_read_all here, t9_read_all for
     * InstallMate 9 views. */
    return s->items[s->index].read_all && s->items[s->index].read_all(f, &s->items[s->index], destination, pd);
}
