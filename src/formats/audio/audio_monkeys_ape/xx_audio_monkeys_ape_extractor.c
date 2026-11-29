/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_audio_monkeys_ape_extractor.c - search raw data for audio_monkeys_ape.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the audio_monkeys_ape reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/audio_monkeys_ape/xx_audio_monkeys_ape.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_AUDIO_MONKEYS_APE};

static Abstractformat *xx_audio_monkeys_ape_search_open(xx_io_device *window)
{
    xx_audio_monkeys_ape *reader = xx_audio_monkeys_ape_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_audio_monkeys_ape_search_close(Abstractformat *format)
{
    /* The format is the first member, so this is the reader itself. */
    xx_audio_monkeys_ape_free((xx_audio_monkeys_ape *)format);
}

static const uint8_t anchor_0[] = {0x4d, 0x41, 0x43, 0x20};
static const xx_format_search_anchor anchors[] = {{anchor_0, sizeof(anchor_0), 0}};

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_audio_monkeys_ape_search_open, xx_audio_monkeys_ape_search_close, false};

static xx_format_search_state *xx_audio_monkeys_ape_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_audio_monkeys_ape_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_audio_monkeys_ape_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(audio_monkeys_ape, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
