/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_ogre_mesh_extractor.c - search raw data for ogre_mesh.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the ogre_mesh reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/ogre_mesh/xx_ogre_mesh.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_OGRE_MESH};

static Abstractformat *xx_ogre_mesh_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_ogre_mesh, reader, xx_ogre_mesh_create, window)

static void xx_ogre_mesh_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_ogre_mesh, xx_ogre_mesh_free, format)

static const uint8_t anchor_bytes[] = {0x00, 0x10, 0x5b, 0x4d, 0x65, 0x73, 0x68, 0x53, 0x65, 0x72, 0x69, 0x61, 0x6c,
                                       0x69, 0x7a, 0x65, 0x72, 0x5f, 0x76, 0x31, 0x2e, 0x31, 0x30, 0x30, 0x5d, 0x0a};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_ogre_mesh_search_open, xx_ogre_mesh_search_close, false};

static xx_format_search_state *xx_ogre_mesh_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_ogre_mesh_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_ogre_mesh_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(ogre_mesh, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
