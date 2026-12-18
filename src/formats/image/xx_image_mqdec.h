/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * The MQ arithmetic decoder shared by the JPEG 2000 (ITU-T T.800 Annex C) and
 * JBIG2 (ITU-T T.88 Annex E) codecs: the two standards define the same
 * decoder and the same 47-state probability table.  Header-only, no state
 * outside the caller's structures.
 *
 * A context is one byte: (state index << 1) | MPS.  Reads past the end of the
 * data act as if the data were followed by 0xFF 0xFF (the "marker" case of
 * the standards: the decoder is fed 1 bits), so a truncated segment never
 * reads out of bounds.
 */

#ifndef XX_IMAGE_MQDEC_H
#define XX_IMAGE_MQDEC_H

#include <stddef.h>
#include <stdint.h>

typedef struct xx_mqdec {
    const uint8_t *bp;  /* current byte */
    const uint8_t *end; /* one past the last byte */
    uint32_t a;
    uint32_t c;
    int ct;
} xx_mqdec;

/* Qe, NMPS, NLPS, SWITCH for the 47 states */
static const uint16_t xx_mq_qe[47] = {0x5601, 0x3401, 0x1801, 0x0AC1, 0x0521, 0x0221, 0x5601, 0x5401, 0x4801, 0x3801, 0x3001, 0x2401, 0x1C01, 0x1601, 0x5601, 0x5401,
                                      0x5101, 0x4801, 0x3801, 0x3401, 0x3001, 0x2801, 0x2401, 0x2201, 0x1C01, 0x1801, 0x1601, 0x1401, 0x1201, 0x1101, 0x0AC1, 0x09C1,
                                      0x08A1, 0x0521, 0x0441, 0x02A1, 0x0221, 0x0141, 0x0111, 0x0085, 0x0049, 0x0025, 0x0015, 0x0009, 0x0005, 0x0001, 0x5601};
static const uint8_t xx_mq_nmps[47] = {1,  2,  3,  4,  5,  38, 7,  8,  9,  10, 11, 12, 13, 29, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24,
                                       25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 45, 46};
static const uint8_t xx_mq_nlps[47] = {1,  6,  9,  12, 29, 33, 6,  14, 14, 14, 17, 18, 20, 21, 14, 14, 15, 16, 17, 18, 19, 19, 20, 21,
                                       22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 46};
static const uint8_t xx_mq_switch[47] = {1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

static inline uint32_t xx_mq_byte(const xx_mqdec *m, const uint8_t *p)
{
    return p < m->end ? *p : 0xFFU;
}

static inline void xx_mq_bytein(xx_mqdec *m)
{
    if (xx_mq_byte(m, m->bp) == 0xFF) {
        if (m->bp >= m->end || xx_mq_byte(m, m->bp + 1) > 0x8F) {
            m->c += 0xFF00;
            m->ct = 8;
        } else {
            ++m->bp;
            m->c += xx_mq_byte(m, m->bp) << 9;
            m->ct = 7;
        }
    } else {
        ++m->bp;
        m->c += xx_mq_byte(m, m->bp) << 8;
        m->ct = 8;
    }
}

static inline void xx_mq_init(xx_mqdec *m, const uint8_t *data, size_t size)
{
    m->bp = data;
    m->end = data + size;
    m->c = xx_mq_byte(m, m->bp) << 16;
    xx_mq_bytein(m);
    m->c <<= 7;
    m->ct -= 7;
    m->a = 0x8000;
}

static inline int xx_mq_decode(xx_mqdec *m, uint8_t *cx)
{
    uint32_t state = (uint32_t)(*cx >> 1), qe = xx_mq_qe[state];
    int d = *cx & 1;
    m->a -= qe;
    if ((m->c >> 16) < qe) {
        /* LPS sub-interval, with conditional exchange */
        if (m->a < qe) {
            *cx = (uint8_t)((xx_mq_nmps[state] << 1) | d);
        } else {
            int mps = d ^ xx_mq_switch[state];
            d ^= 1;
            *cx = (uint8_t)((xx_mq_nlps[state] << 1) | mps);
        }
        m->a = qe;
    } else {
        m->c -= qe << 16;
        if (m->a & 0x8000) return d;
        if (m->a < qe) {
            int mps = d ^ xx_mq_switch[state];
            d ^= 1;
            *cx = (uint8_t)((xx_mq_nlps[state] << 1) | mps);
        } else {
            *cx = (uint8_t)((xx_mq_nmps[state] << 1) | d);
        }
    }
    do {
        if (m->ct == 0) xx_mq_bytein(m);
        m->a <<= 1;
        m->c <<= 1;
        --m->ct;
    } while (m->a < 0x8000);
    return d;
}

#endif /* XX_IMAGE_MQDEC_H */
