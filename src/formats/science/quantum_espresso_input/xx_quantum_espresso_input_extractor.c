/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://www.quantum-espresso.org/Doc/INPUT_PW.html */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/quantum_espresso_input/xx_quantum_espresso_input.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_QUANTUM_ESPRESSO_INPUT};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_quantum_espresso_input *r = xx_quantum_espresso_input_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_quantum_espresso_input_free((xx_quantum_espresso_input *)f);
}
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_quantum_espresso_input_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(quantum_espresso_input, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
