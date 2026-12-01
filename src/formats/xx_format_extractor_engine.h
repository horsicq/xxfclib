/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_format_extractor_engine.h - the raw-data search every per-format
 * extractor runs.
 *
 * Internal. Included only by src/formats/xx_format_extractor.c and by the
 * per-format src/formats/<name>/xx_<name>_extractor.c files; nothing here is
 * part of the public API.
 *
 * A per-format file describes its format -- which file types it answers to,
 * which bytes to scan for, and how to open its reader -- and uses that
 * descriptor to start a search. The engine then owns the search state:
 *
 *   1. Scan the device for any anchor. A match at device offset p for an
 *      anchor that sits `offset` bytes into the format is a candidate format
 *      start at p - offset.
 *   2. Open the format's reader on a view of the device that begins at the
 *      candidate. If the reader refuses it, that is the end of it: most
 *      chance anchor matches stop here, after a header read.
 *   3. Otherwise ask the reader for its size, and give the detector the same
 *      view. The candidate is a find only if the detector names one of the
 *      format's types -- so a search uses exactly the prefilters, probes and
 *      ordering that xx_format_get_file_type_device() does.
 *   4. Resume the scan after the find, or one byte later when its size is
 *      not known.
 *
 * A format with no anchors has no signature that can be found inside other
 * data; it is looked for at offset 0 only.
 */

#ifndef XX_FORMAT_EXTRACTOR_ENGINE_H
#define XX_FORMAT_EXTRACTOR_ENGINE_H

#include "xxfclib/formats/xx_format.h"
#include "xxfclib/formats/xx_format_extractor.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes that occur a fixed distance into every instance of a format.
 * The public xx_format_anchor (Abstractextractor.anchors). */
typedef xx_format_anchor xx_format_search_anchor;

/** Everything the engine needs to know about one format. */
typedef struct xx_format_search_desc {
    const xx_file_type_t *types; /**< Detector types that count as a find */
    size_t type_count;
    const xx_format_search_anchor *anchors; /**< NULL: offset 0 only */
    size_t anchor_count;
    /** Construct the format's reader on @p window, which starts at the
     *  candidate. NULL when it cannot be constructed. Required. */
    Abstractformat *(*open)(xx_io_device *window);
    /** Release what @p open returned. Required. */
    void (*close)(Abstractformat *format);
    /** The reader validates a more specific subtype than the default
     * detector reports. Trust its file_type after successful validation. */
    bool reader_classifies;
} xx_format_search_desc;

/** Deepest anchor the engine accepts (offset + size), in bytes. */
#define XX_FORMAT_SEARCH_MAX_LOOKAHEAD (1024U * 1024U)

/** Return the sole declared type without inspecting the device, or validate
 * and classify a multi-type format at an absolute offset. Preserves the cursor;
 * returns UNKNOWN when a multi-type format cannot be classified. */
xx_file_type_t xx_format_search_file_type(const xx_format_search_desc *desc, xx_io_device *device, int64_t base_address, bool is_mapped);

/** Read a validated reader's version at an absolute offset. Returns an owned
 * UTF-8 string (xx_str_free), empty when unversioned, or NULL on failure.
 * Preserves the device cursor and closes the temporary reader and view. */
char *xx_format_search_get_version(const xx_format_search_desc *desc, xx_io_device *device, int64_t base_address, bool is_mapped);

/** Validate and classify one absolute offset without scanning for candidates.
 * Preserves the device cursor; returns false if it cannot be restored. */
bool xx_format_search_fast_detect(const xx_format_search_desc *desc, xx_io_device *device, int64_t base_address, bool is_mapped);
/** Signature rules plus native descriptor anchors, without reader probes. */
int xx_format_search_signature(const xx_format_search_desc *desc, xx_io_device *device, int64_t base_address, bool is_mapped);

/** Measure a validated format at an absolute offset, or return -1 when the
 * extent is unknown, invalid, or outside the device. Preserves its cursor. */
int64_t xx_format_search_size(const xx_format_search_desc *desc, xx_io_device *device, int64_t base_address, bool is_mapped);

/** The search's test of one candidate start (reader, detector, size), at an
 * absolute offset. Preserves the device cursor; false when it cannot. */
bool xx_format_search_probe_at(const xx_format_search_desc *desc, xx_io_device *device, int64_t base_address, bool is_mapped, xx_pd_struct *pd, xx_file_type_t *type,
                               int64_t *size);

xx_format_search_state *xx_format_search_create(const xx_format_search_desc *desc, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd);
const xx_format_search_info *xx_format_search_current(xx_format_search_state *state);
bool xx_format_search_find_next(xx_format_search_state *state, xx_pd_struct *pd);
void xx_format_search_free(xx_format_search_state *state);

/* Only the constructor needs the format's descriptor. The remaining
 * callbacks operate on the search state and are shared by all formats. */
const xx_format_search_info *xx_format_extractor_current(xx_format_extractor *self, xx_format_search_state *state);
bool xx_format_extractor_next(xx_format_extractor *self, xx_format_search_state *state, xx_pd_struct *pd);
void xx_format_extractor_free_search(xx_format_extractor *self, xx_format_search_state *state);

/* Descriptor-binding body for legacy search constructors. Keep the original
 * declaration, linkage and callback type at the use site. The original search-constructor
 * parameter names (self, device, options, pd) are intentional. */
#define XX_FORMAT_SEARCH_CREATE_BODY(descriptor) \
    { \
        (void)self; \
        return xx_format_search_create(&(descriptor), device, options, pd); \
    }

/* Parameter-spelling variant for legacy search constructors.
 * Keep declarations and descriptors at the use site; retain the original search-constructor macro. */
#define XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(descriptor, extractor, device, options, progress) \
    { \
        (void)extractor; \
        return xx_format_search_create(&(descriptor), device, options, progress); \
    }

/* Reader adapter: preserve base zero, allocation failure, and the format member. */
#define XX_FORMAT_READER_OPEN_BODY(Type, reader, create_fn, device) \
    { Type *reader = create_fn(device, 0); \
      return reader ? &reader->format : NULL; }

/* The format is the first member; retain the concrete typed free callback. */
#define XX_FORMAT_READER_CLOSE_BODY(Type, free_fn, format) \
    { free_fn((Type *)format); }

#define XX_FORMAT_SEARCH_CALLBACKS(create_search)               \
    {                                                           \
        .create_format_search = (create_search),                \
        .get_current_format_info = xx_format_extractor_current, \
        .format_search_find_next = xx_format_extractor_next,    \
        .free_format_search = xx_format_extractor_free_search   \
    }

const xx_format_search_info *xx_abstract_search_current(Abstractextractor *self, xx_format_search_state *state);
bool xx_abstract_search_next(Abstractextractor *self, xx_format_search_state *state, xx_pd_struct *pd);
void xx_abstract_search_free(Abstractextractor *self, xx_format_search_state *state);

#ifdef __cplusplus
}
#endif

#endif /* XX_FORMAT_EXTRACTOR_ENGINE_H */
