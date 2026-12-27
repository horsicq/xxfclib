/* Copyright (c) 2026 hors<horsicq@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xx_lzma_internal.h"
#include "xx_lzma2_filters_internal.h"
#include "asm/xx_lzma_asm.h"
#include "../../io/xx_io_buffer.h"
#include <string.h>
#include "LzmaDec.c"
#include "Lzma2Dec.c"
#include "xx_lzma_mt_internal.h"

/* Memory allocator adapter for 7-Zip CLzmaDec */
static void *xx_sz_alloc(ISzAllocPtr p, size_t size)
{
    (void)p;
    return xx_mem_alloc(size);
}
static void xx_sz_free(ISzAllocPtr p, void *address)
{
    (void)p;
    xx_mem_free(address);
}
static const ISzAlloc g_xx_sz_alloc = {xx_sz_alloc, xx_sz_free};

/* =========================================================================
 * Range decoder
 * ========================================================================= */

static bool rd_refill(lzma_range_dec *rd)
{
    if (rd->error || rd->eof) return false;
    if (rd->ibuf_pos < rd->ibuf_len) return true;

    if (!rd->ibuf) {
        if (!rd->ibuf_capacity) rd->ibuf_capacity = xx_get_file_buffer_size();
        if (rd->ibuf_capacity < (2u * 1024u * 1024u)) rd->ibuf_capacity = (2u * 1024u * 1024u);
        /* No more than a sized stream, or the memory input, still holds. */
        if (rd->remaining >= 0) rd->ibuf_capacity = xx_io_buffer_size_for(rd->ibuf_capacity, (uint64_t)rd->remaining);
        if (!rd->dev && rd->mem && rd->mem_pos <= rd->mem_size) rd->ibuf_capacity = xx_io_buffer_size_for(rd->ibuf_capacity, (uint64_t)(rd->mem_size - rd->mem_pos));
        rd->ibuf = (uint8_t *)xx_mem_alloc(rd->ibuf_capacity);
        if (!rd->ibuf) {
            xx_io_note_alloc_failure();
            rd->error = true;
            return false;
        }
    }
    /* Start small and double: a caller that cannot tell where its stream ends
     * passes the rest of its file, and a file of many small streams must not
     * be read once for each of them. */
    size_t want = rd->ibuf_len < 2048U ? 4096U : rd->ibuf_len * 2U;
    if (want > rd->ibuf_capacity) want = rd->ibuf_capacity;
    if (rd->remaining >= 0) {
        if (rd->remaining == 0) {
            rd->eof = true;
            return false;
        }
        if ((uint64_t)want > (uint64_t)rd->remaining) want = (size_t)rd->remaining;
    }

    ssize_t got;
    if (rd->dev) {
        got = xx_io_read(rd->dev, rd->ibuf, want);
    } else {
        size_t avail = rd->mem_size - rd->mem_pos;
        got = avail == 0 ? 0 : (ssize_t)(avail < want ? avail : want);
        if (got > 0) {
            xx_rt_memcpy(rd->ibuf, rd->mem + rd->mem_pos, (size_t)got);
            rd->mem_pos += (size_t)got;
        }
    }
    if (got <= 0 || (size_t)got > want) {
        rd->eof = true;
        rd->error = true;
        return false;
    }
    if (rd->remaining >= 0) rd->remaining -= got;
    rd->ibuf_pos = 0;
    rd->ibuf_len = (size_t)got;
    return true;
}

bool lzma_rd_init(lzma_range_dec *rd, xx_io_device *dev, const uint8_t *mem, size_t mem_size, int64_t remaining)
{
    xx_rt_memset(rd, 0, sizeof(*rd));
    rd->dev = dev;
    rd->mem = mem;
    rd->mem_size = mem_size;
    rd->remaining = remaining;
    rd->range = 0xFFFFFFFFu;
    rd->ibuf_capacity = xx_get_file_buffer_size();
    if ((!dev && !mem) || (remaining >= 0 && remaining < 5) || (mem && (uint64_t)remaining > (uint64_t)mem_size)) return false;
    return true;
}

void lzma_rd_free(lzma_range_dec *rd)
{
    if (!rd) return;
    xx_mem_free(rd->ibuf);
    rd->ibuf = NULL;
    rd->ibuf_capacity = rd->ibuf_pos = rd->ibuf_len = 0;
}

/* =========================================================================
 * LZMA properties
 * ========================================================================= */

bool lzma_parse_props(const uint8_t *props, size_t props_size, lzma_props *out)
{
    if (!props || props_size < XX_LZMA_PROPS_SIZE) return false;
    int d = props[0];
    if (d >= 9 * 5 * 5) return false;
    out->pb = d / (9 * 5);
    d -= out->pb * 9 * 5;
    out->lp = d / 9;
    out->lc = d - out->lp * 9;
    /* LZMA1 permits lc up to 8 and lp up to 4. The lc+lp <= 4 limit
     * belongs to LZMA2; LzmaDec allocates the complete LZMA1 model. */
    uint32_t ds = (uint32_t)props[1] | ((uint32_t)props[2] << 8) | ((uint32_t)props[3] << 16) | ((uint32_t)props[4] << 24);
    if (ds > XX_LZMA_MAX_DICT_SIZE) return false;
    out->dict_size = ds;
    return true;
}

/* =========================================================================
 * Output helpers (Direct Dictionary Output)
 * ========================================================================= */

typedef struct {
    xx_io_device *dev;
    uint8_t *mem;
    size_t mem_cap;
    size_t mem_written;
    uint64_t total_written;
    bool error;
    xx_pd_struct *pd;
} lzma_out;

static bool flush_direct(lzma_out *o, const uint8_t *src, size_t count)
{
    if (count == 0) return true;
    if (o->dev) {
        size_t done = 0;
        while (done < count) {
            if (o->pd && xx_pd_is_stopped(o->pd)) {
                o->error = true;
                return false;
            }
            ssize_t amount = xx_io_write(o->dev, src + done, count - done);
            if (amount <= 0 || (size_t)amount > count - done) {
                o->error = true;
                return false;
            }
            done += (size_t)amount;
        }
    } else if (o->mem) {
        if (o->mem_written > o->mem_cap || count > o->mem_cap - o->mem_written) {
            o->error = true;
            return false;
        }
        xx_rt_memcpy(o->mem + o->mem_written, src, count);
        o->mem_written += count;
    } else {
        /* Discard sink (dry run / test mode) */
    }
    o->total_written += count;
    return true;
}

/* =========================================================================
 * Decoder state lifecycle
 * ========================================================================= */

static bool lzma_dict_flush(lzma_decoder *dec, lzma_out *o)
{
    while (dec->dec.dicPos > dec->dict_flush_pos) {
        size_t start = (size_t)dec->dict_flush_pos;
        size_t end = (size_t)dec->dec.dicPos;
        size_t count = end - start;
        if (count == 0) break;
        if (!flush_direct(o, dec->dec.dic + start, count)) return false;
        dec->dict_flush_pos += count;
    }
    return true;
}

/* The window need not hold more than the whole output: a stream may claim a
 * dictionary of up to 1 GiB, whatever its size. */
static SRes lzma_allocate(CLzmaDec *p, unsigned lclppb, uint32_t dict_size, uint64_t output_max)
{
    Byte raw_props[LZMA_PROPS_SIZE];
    if (dict_size > output_max) dict_size = (uint32_t)output_max;
    raw_props[0] = (Byte)lclppb;
    raw_props[1] = (Byte)(dict_size);
    raw_props[2] = (Byte)(dict_size >> 8);
    raw_props[3] = (Byte)(dict_size >> 16);
    raw_props[4] = (Byte)(dict_size >> 24);
    return LzmaDec_Allocate(p, raw_props, LZMA_PROPS_SIZE, &g_xx_sz_alloc);
}

lzma_decoder *lzma_dec_create(const lzma_props *props, uint64_t output_max)
{
    lzma_decoder *dec = (lzma_decoder *)xx_mem_alloc(sizeof(lzma_decoder));
    if (!dec) {
        xx_io_note_alloc_failure();
        return NULL;
    }
    xx_rt_memset(dec, 0, sizeof(*dec));

    LzmaDec_Construct(&dec->dec);
    SRes res = lzma_allocate(&dec->dec, (unsigned)((props->pb * 5 + props->lp) * 9 + props->lc), props->dict_size, output_max);
    if (res != SZ_OK) {
        if (res == SZ_ERROR_MEM) xx_io_note_alloc_failure();
        LzmaDec_Free(&dec->dec, &g_xx_sz_alloc);
        xx_mem_free(dec);
        return NULL;
    }
    LzmaDec_Init(&dec->dec);
    return dec;
}

void lzma_dec_free(lzma_decoder *dec)
{
    if (!dec) return;
    LzmaDec_Free(&dec->dec, &g_xx_sz_alloc);
    xx_mem_free(dec);
}

/* =========================================================================
 * LZMA block decompression
 * ========================================================================= */

/* Output is handed over in steps that double from the first to the largest
 * size: soon at the start, where a caller may only want to look at the data
 * and refuses the rest, in large pieces later. */
#define LZMA_FIRST_STEP ((size_t)64U * 1024U)
#define LZMA_LAST_STEP ((size_t)1024U * 1024U)

static bool lzma_decode_block(lzma_range_dec *rd, lzma_decoder *dec, int64_t uncomp_size, lzma_out *out, xx_pd_struct *pd)
{
    CLzmaDec *p = &dec->dec;
    size_t step = LZMA_FIRST_STEP;
    int64_t total_out = 0;
    bool finished_with_mark = false;

    while (uncomp_size < 0 || total_out < uncomp_size) {
        if (rd->error || out->error || (pd && xx_pd_is_stopped(pd))) return false;

        /* Dictionary wrap-around */
        if (p->dicPos == p->dicBufSize) {
            if (!lzma_dict_flush(dec, out)) return false;
            p->dicPos = 0;
            dec->dict_flush_pos = 0;
        }

        size_t dic_limit = p->dicBufSize;
        if (dic_limit - p->dicPos > step) dic_limit = p->dicPos + step;
        if (uncomp_size >= 0) {
            int64_t rem = uncomp_size - total_out;
            size_t span = dic_limit - p->dicPos;
            if ((uint64_t)rem < (uint64_t)span) {
                dic_limit = p->dicPos + (size_t)rem;
            }
        }

        /* Even at input EOF the SDK can retain a match or range-coder bytes.
         * Let it finish those using an empty input span, then check its status.
         * Input exhaustion alone does not terminate an unknown-size stream. */
        if (rd->ibuf_pos >= rd->ibuf_len && !rd_refill(rd) && rd->error) return false;

        SizeT in_size = rd->ibuf_len - rd->ibuf_pos;
        ELzmaStatus status;
        SizeT cur_dic_pos = p->dicPos;
        /* dic_limit bounds one dictionary span, not the whole stream. END
         * would wrongly require an end marker at every ring-buffer boundary.
         * Known-size streams may omit the marker; unknown-size streams must
         * explicitly report FINISHED_WITH_MARK below. */
        SRes res = LzmaDec_DecodeToDic(p, dic_limit, rd->ibuf + rd->ibuf_pos, &in_size, LZMA_FINISH_ANY, &status);
        rd->ibuf_pos += in_size;

        size_t produced = p->dicPos - cur_dic_pos;
        total_out += produced;

        if (p->dicPos - dec->dict_flush_pos >= step) {
            if (!lzma_dict_flush(dec, out)) return false;
            if (step < LZMA_LAST_STEP) step *= 2U;
        }

        if (res != SZ_OK) return false;
        if (status == LZMA_STATUS_FINISHED_WITH_MARK) {
            finished_with_mark = true;
            break;
        }
        if (uncomp_size >= 0 && total_out >= uncomp_size) break;
        if (status == LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK && (uncomp_size >= 0 && total_out == uncomp_size)) break;
        if (in_size == 0 && produced == 0) return false;
    }

    if (!lzma_dict_flush(dec, out)) return false;
    rd->range = p->range;
    rd->code = p->code;
    return !rd->error && !out->error && (uncomp_size >= 0 || finished_with_mark);
}

/* After the last byte of a known size: whether the stream ends there. */
static bool lzma_ends_here(lzma_range_dec *rd, CLzmaDec *p)
{
    for (;;) {
        SizeT in_size;
        ELzmaStatus status;
        if (rd->ibuf_pos >= rd->ibuf_len && !rd_refill(rd) && rd->error) return false;
        in_size = rd->ibuf_len - rd->ibuf_pos;
        /* Without room for output only an end marker can still be decoded. */
        if (LzmaDec_DecodeToDic(p, p->dicPos, rd->ibuf + rd->ibuf_pos, &in_size, LZMA_FINISH_END, &status) != SZ_OK) return false;
        rd->ibuf_pos += in_size;
        if (status == LZMA_STATUS_FINISHED_WITH_MARK || status == LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK) return true;
        if (in_size == 0) return false;
    }
}

/* =========================================================================
 * Public LZMA decompression entry point
 * ========================================================================= */

static bool lzma_decompress(lzma_range_dec *rd, const lzma_props *props, int64_t uncomp_size, bool strict, xx_io_device *dst_dev, uint8_t *mem_dst, size_t mem_cap,
                            size_t *out_written, xx_pd_struct *pd)
{
    /* Every stream starts with a zero byte. Text files often pass for an LZMA
     * header, so look at it before the window, up to 1 GiB, is allocated. */
    if (uncomp_size != 0 && (rd->ibuf_pos < rd->ibuf_len || rd_refill(rd)) && rd->ibuf[rd->ibuf_pos] != 0U) return false;

    lzma_decoder *dec = lzma_dec_create(props, uncomp_size >= 0 ? (uint64_t)uncomp_size : mem_dst ? (uint64_t)mem_cap : UINT64_MAX);
    if (!dec) return false;

    lzma_out out;
    xx_rt_memset(&out, 0, sizeof(out));
    out.dev = dst_dev;
    out.mem = mem_dst;
    out.mem_cap = mem_cap;
    out.pd = pd;

    bool ok = lzma_decode_block(rd, dec, uncomp_size, &out, pd);
    if (ok && uncomp_size >= 0) ok = (int64_t)out.total_written == uncomp_size && (!strict || lzma_ends_here(rd, &dec->dec));

    /* What was decoded before the end of a cut stream, or before damage,
     * still reaches the output. */
    if (!ok && !out.error && !(pd && xx_pd_is_stopped(pd))) (void)lzma_dict_flush(dec, &out);
    if (out_written) *out_written = ok ? (size_t)out.total_written : 0;

    lzma_dec_free(dec);
    return ok && !out.error;
}

bool xx_lzma_decompress_stream(lzma_range_dec *rd, const lzma_props *props, int64_t uncomp_size, xx_io_device *dst_dev, uint8_t *mem_dst, size_t mem_cap,
                               size_t *out_written, xx_pd_struct *pd)
{
    return lzma_decompress(rd, props, uncomp_size, false, dst_dev, mem_dst, mem_cap, out_written, pd);
}

bool xx_lzma_decompress_stream_strict(lzma_range_dec *rd, const lzma_props *props, int64_t uncomp_size, xx_io_device *dst_dev, uint8_t *mem_dst, size_t mem_cap,
                                      size_t *out_written, xx_pd_struct *pd)
{
    return lzma_decompress(rd, props, uncomp_size, true, dst_dev, mem_dst, mem_cap, out_written, pd);
}

/* =========================================================================
 * LZMA2 decompression
 * ========================================================================= */

static bool lzma2_mt_write(void *context, const uint8_t *data, size_t size)
{
    return flush_direct((lzma_out *)context, data, size);
}

/* Decode in parallel what the stream allows (xx_lzma_mt.inc) and leave the
 * range decoder at the unit the sequential decoder continues with.  False
 * when the stream is finished or has failed; *ok then says which. */
static bool lzma2_decode_units(lzma_range_dec *rd, uint8_t props2_byte, lzma_out *out, xx_pd_struct *pd, bool *ok)
{
    xx_lzma2_mt_source source;
    xx_lzma2_mt_result result;
    uint64_t resume = 0U;
    unsigned threads;
    *ok = false;
    /* Only a stream whose bytes can be read from any offset, and that has
     * not been read from yet. */
    if (rd->ibuf || rd->error || rd->eof || rd->remaining <= 0) return true;
    if (rd->dev) {
        /* A device that knows its size and holds the whole stream: one that
         * can be read at any offset, and read again. */
        int64_t total;
        if (!rd->rewindable || rd->dev_offset < 0) return true;
        total = xx_io_total_size(rd->dev);
        if (total < rd->dev_offset || total - rd->dev_offset < rd->remaining) return true;
    } else if (!rd->mem || rd->mem_pos > rd->mem_size || (uint64_t)rd->remaining > (uint64_t)(rd->mem_size - rd->mem_pos)) {
        return true;
    }
    threads = xx_lzma_mt_threads();
    if (threads < 2U) return true;
    xx_rt_memset(&source, 0, sizeof(source));
    source.device = rd->dev;
    source.offset = rd->dev ? rd->dev_offset : 0;
    source.memory = rd->dev ? NULL : rd->mem + rd->mem_pos;
    source.size = (uint64_t)rd->remaining;
    result = xx_lzma2_mt_decode(&source, props2_byte, threads, xx_lzma_mt_memory(), lzma2_mt_write, out, pd, &resume);
    if (result == XX_LZMA2_MT_FAILED || resume > (uint64_t)rd->remaining) return false;
    /* Walking the units moved the device; put the input where decoding
     * continues. */
    if (rd->dev) {
        if (xx_io_seek64(rd->dev, rd->dev_offset + (int64_t)resume, SEEK_SET) != 0) return false;
    } else {
        rd->mem_pos += (size_t)resume;
    }
    rd->remaining -= (int64_t)resume;
    if (result == XX_LZMA2_MT_FINISHED) {
        /* The whole stream is decoded and the reader stands after its end
         * marker, where the sequential decoder would leave it. */
        *ok = true;
        return false;
    }
    return true;
}

bool xx_lzma2_decompress_stream(lzma_range_dec *rd, uint8_t props2_byte, xx_io_device *dst_dev, uint8_t *mem_dst, size_t mem_cap, size_t *out_written, xx_pd_struct *pd)
{
    uint32_t dict_size;
    if (out_written) *out_written = 0;
    if (!rd || (!dst_dev && !mem_dst && mem_cap != 0)) return false;
    if (rd->remaining == 0 && rd->ibuf_pos >= rd->ibuf_len) return false;
    /* A property beyond the decoder's dictionary cap is invalid input, not
     * an allocation failure. */
    if (!xx_lzma2_parse_property(props2_byte, &dict_size)) return false;

    lzma_out out;
    xx_rt_memset(&out, 0, sizeof(out));
    out.dev = dst_dev;
    out.mem = mem_dst;
    out.mem_cap = mem_cap;
    out.pd = pd;

    bool ok = false;
    if (!lzma2_decode_units(rd, props2_byte, &out, pd, &ok)) {
        if (out_written) *out_written = ok ? (size_t)out.total_written : 0;
        return ok && !out.error;
    }

    CLzma2Dec dec;
    Lzma2Dec_Construct(&dec);

    SRes res = lzma_allocate(&dec.decoder, LZMA2_LCLP_MAX, dict_size, mem_dst ? (uint64_t)mem_cap : UINT64_MAX);
    if (res != SZ_OK) {
        if (res == SZ_ERROR_MEM) xx_io_note_alloc_failure();
        Lzma2Dec_Free(&dec, &g_xx_sz_alloc);
        return false;
    }

    Lzma2Dec_Init(&dec);

    size_t dict_flush_pos = 0;
    size_t step = LZMA_FIRST_STEP;

    while (!ok) {
        if (rd->error || out.error || (pd && xx_pd_is_stopped(pd))) goto cleanup;

        if (dec.decoder.dicPos == dec.decoder.dicBufSize) {
            if (dec.decoder.dicPos > dict_flush_pos) {
                if (!flush_direct(&out, dec.decoder.dic + dict_flush_pos, dec.decoder.dicPos - dict_flush_pos)) goto cleanup;
            }
            dec.decoder.dicPos = 0;
            dict_flush_pos = 0;
        }
        SizeT dicPos = dec.decoder.dicPos;
        SizeT dicLimit = dec.decoder.dicBufSize;
        if (dicLimit - dicPos > step) dicLimit = dicPos + step;

        /* As above: at input EOF the SDK can still hold the rest of a match
         * that the last step cut off. */
        if (rd->ibuf_pos >= rd->ibuf_len && !rd_refill(rd) && rd->error) break;

        SizeT inCur = rd->ibuf_len - rd->ibuf_pos;
        ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
        res = Lzma2Dec_DecodeToDic(&dec, dicLimit, rd->ibuf + rd->ibuf_pos, &inCur, LZMA_FINISH_ANY, &status);
        rd->ibuf_pos += inCur;

        size_t produced = dec.decoder.dicPos - dicPos;

        if (dec.decoder.dicPos - dict_flush_pos >= step) {
            if (!flush_direct(&out, dec.decoder.dic + dict_flush_pos, dec.decoder.dicPos - dict_flush_pos)) goto cleanup;
            dict_flush_pos = dec.decoder.dicPos;
            if (step < LZMA_LAST_STEP) step *= 2U;
        }

        if (res != SZ_OK) {
            /* What was decoded before the damage still reaches the output: a
             * reader of a cut stream recovers its data from it. */
            if (dec.decoder.dicPos > dict_flush_pos) (void)flush_direct(&out, dec.decoder.dic + dict_flush_pos, dec.decoder.dicPos - dict_flush_pos);
            goto cleanup;
        }

        if (status == LZMA_STATUS_FINISHED_WITH_MARK) {
            ok = true;
            break;
        }

        if (inCur == 0 && produced == 0) {
            if (rd->ibuf_pos >= rd->ibuf_len && rd->eof) {
                break;
            }
        }
    }

    if (dec.decoder.dicPos > dict_flush_pos) {
        if (!flush_direct(&out, dec.decoder.dic + dict_flush_pos, dec.decoder.dicPos - dict_flush_pos)) goto cleanup;
        dict_flush_pos = dec.decoder.dicPos;
    }

cleanup:
    if (out.error) ok = false;
    if (out_written) *out_written = ok ? (size_t)out.total_written : 0;
    Lzma2Dec_Free(&dec, &g_xx_sz_alloc);
    return ok;
}

#include "xx_lzma_mt.inc"
