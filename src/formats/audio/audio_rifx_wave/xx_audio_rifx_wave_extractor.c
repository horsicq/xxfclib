/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Validated RIFX/WAVE signature search. */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/audio_rifx_wave/xx_audio_rifx_wave.h"
#ifndef AUDIO_RIFX_WAVE
#define XX_FILE_TYPE_AUDIO_RIFX_WAVE ((xx_file_type_t)1513)
#endif
static const xx_file_type_t types[] = {XX_FILE_TYPE_AUDIO_RIFX_WAVE};
static const uint8_t magic[] = {0x52, 0x49, 0x46, 0x58};
static const xx_format_search_anchor anchors[] = {{magic, sizeof(magic), 0}};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_audio_rifx_wave, r, xx_audio_rifx_wave_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_audio_rifx_wave, xx_audio_rifx_wave_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_audio_rifx_wave_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(audio_rifx_wave, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
