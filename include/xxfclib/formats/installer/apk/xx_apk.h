/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/**
 * @file xx_apk.h
 * @brief Android package format implemented as a ZIP-derived format.
 */

#ifndef XXFCLIB_FORMAT_APK_H
#define XXFCLIB_FORMAT_APK_H

#include "xxfclib/formats/archive/zip/xx_zip.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xx_apk xx_apk;
typedef struct xx_apk xx_apk_t;

typedef struct xx_apk_native_library_info {
    const char *entry_name; /* lib/<abi>/<name> */
    const char *abi;
    const char *name; /* Exact filename, e.g. libzjni.so. */
} xx_apk_native_library_info;

/**
 * @brief APK format object.
 *
 * The embedded xx_zip object must remain first: all inherited archive,
 * packing, extraction, and data-structure callbacks operate on it directly.
 */
struct xx_apk {
    xx_zip zip;
    char *manifest_text;
    char *package_name;
    char *launcher_activity;
    void *dex_analysis;
    void *native_analysis;
};

XXFC_API void xx_apk_init(xx_apk *apk, xx_io_device *dev, int64_t base_address);
XXFC_API xx_apk *xx_apk_create(xx_io_device *dev, int64_t base_address);
XXFC_API void xx_apk_free(xx_apk *apk);
XXFC_API void xx_apk_destroy(xx_apk *apk);

XXFC_API bool xx_apk_check_is_valid(Abstractformat *self, xx_pd_struct *pd);
XXFC_API bool xx_apk_handle_base_info(Abstractformat *self, xx_pd_struct *pd);
XXFC_API bool xx_apk_analyze(xx_apk *apk, xx_pd_struct *pd);
XXFC_API const char *xx_apk_get_manifest(const xx_apk *apk);
XXFC_API char *xx_apk_manifest_record(const xx_apk *apk, const char *key);
/* Manifest metadata is prepared by xx_apk_analyze. Returned UTF-8 strings
 * are borrowed until destruction; empty strings mean unavailable metadata.
 * Incomplete legacy XML trees can have decoded text but no metadata.
 * Android attributes are identified by namespace URI. Launcher matching
 * requires MAIN and LAUNCHER in the same closed intent-filter; aliases use
 * their targetActivity. Relative names are expanded against the package. */
XXFC_API const char *xx_apk_get_package_name(const xx_apk *apk);
XXFC_API const char *xx_apk_get_launcher_activity(const xx_apk *apk);
/* Retrieve the selected launcher Activity's theme, with application theme
 * fallback. Returns false if manifest metadata cannot be resolved; theme 0
 * means no app-declared theme. */
XXFC_API bool xx_apk_get_launcher_theme(xx_apk *apk, uint32_t *theme_id);
/* Bounded resource lookup and binary XML traversal. Strings passed to the
 * visitor are borrowed and valid only until the callback returns. */
typedef struct xx_apk_xml_attribute {
    const char *name;
    const char *namespace_uri;
    uint8_t type;
    uint32_t data;
    const char *text;
} xx_apk_xml_attribute;
typedef bool (*xx_apk_xml_visitor)(void *context, bool start, const char *name,
                                   const xx_apk_xml_attribute *attributes, size_t count);
XXFC_API bool xx_apk_visit_binary_xml(const uint8_t *bytes, size_t size, xx_apk_xml_visitor visitor, void *context);
/* Resource selection supports an optional two-letter language/region, an
 * exact density, and an SDK level. Unsupported qualifiers are excluded;
 * among matching candidates the most specific locale, then exact density,
 * then highest compatible SDK are selected. Zero fields use defaults. */
typedef struct xx_apk_resource_config {
    char language[3];
    char region[3];
    uint16_t density;
    uint16_t sdk_version;
} xx_apk_resource_config;
XXFC_API bool xx_apk_resolve_resource_string_for_config(xx_apk *apk, uint32_t id, const xx_apk_resource_config *config,
                                                         char *out, size_t capacity);
XXFC_API bool xx_apk_resolve_resource_string(xx_apk *apk, uint32_t id, char *out, size_t capacity);
/* A resolved Android Res_value. For type 3 (string), data is its global
 * string-pool index and text receives UTF-8. Reference values are followed;
 * attribute references (type 2) remain typed and can be resolved against an
 * explicit theme using the style lookup. Numeric values remain unmodified. */
typedef struct xx_apk_resource_value {
    uint8_t type;
    uint32_t data;
} xx_apk_resource_value;
/* Decode a TYPE_DIMENSION packed value in px, dp or sp to fractional pixels.
 * density and scaled_density are positive finite pixel multipliers for dp and
 * sp; both must be supplied even when the value uses px. Negative dimensions
 * are preserved. Other units and malformed values are rejected. */
XXFC_API bool xx_apk_dimension_to_pixels(const xx_apk_resource_value *value, double density,
                                          double scaled_density, double *pixels);
/* Convert a positive density multiplier to nearest resource-selection DPI;
 * zero and Android's reserved density constants are never returned. */
XXFC_API bool xx_apk_density_to_dpi(double density, uint16_t *dpi);


XXFC_API bool xx_apk_resolve_resource_value_for_config(xx_apk *apk, uint32_t id, const xx_apk_resource_config *config,
                                                        xx_apk_resource_value *value, char *text, size_t capacity);
XXFC_API bool xx_apk_resolve_style_attribute_for_config(xx_apk *apk, uint32_t style_id, uint32_t attribute_id,
                                                         const xx_apk_resource_config *config,
                                                         xx_apk_resource_value *value, char *text, size_t capacity);
/* Resolve a color or a compiled XML state-list whose item colors/drawables
 * are colors, references, or theme attributes. The first matching item wins.
 * Unsupported item shapes, state attributes or resource types fail explicitly. */
#define XX_APK_COLOR_STATE_ENABLED UINT32_C(1)
#define XX_APK_COLOR_STATE_PRESSED UINT32_C(2)
#define XX_APK_COLOR_STATE_CHECKED UINT32_C(4)
XXFC_API bool xx_apk_resolve_color_for_state(xx_apk *apk, uint32_t resource_id, const xx_apk_resource_config *config,
                                              uint32_t theme_id, uint32_t states, uint32_t *argb);
/* Cache up to 128 root classes.dex/classesN.dex names in numeric order.
 * N is >=2 without leading zeroes. Duplicate numbers fail atomically.
 * Resource-only APKs and archives missing classes.dex may have an inventory;
 * requiring the primary DEX is the consumer's policy. Inventory names are
 * owned independently of the inherited ZIP inspection cache, until APK
 * destruction. Before analysis count is zero; an invalid index returns NULL. */
XXFC_API bool xx_apk_analyze_dex(xx_apk *apk, xx_pd_struct *pd);
XXFC_API size_t xx_apk_get_dex_count(const xx_apk *apk);
XXFC_API const char *xx_apk_get_dex_name(const xx_apk *apk, size_t index);
/* Automatically prepares inventory, then verifies decoded size and ZIP CRC.
 * Output data is owned: release with xx_mem_free. Both packed and unpacked
 * sizes must fit limit. Outputs are NULL/0 on failure; no archive path opens. */
XXFC_API bool xx_apk_read_dex(xx_apk *apk, size_t index, size_t limit, uint8_t **data, size_t *size, xx_pd_struct *pd);

/* Inventory portable lib/<abi>/lib<name>.so members in ABI/name order.
 * ABI components contain ASCII letters/digits/_/- (up to 63 bytes); library
 * filenames additionally permit dots (up to 255 bytes). Other paths are
 * ignored. Up to 1024 libraries and 64 ABIs are cached; duplicate member
 * paths fail atomically. Empty inventories are valid. Strings and records
 * are borrowed until APK destruction, independently of ZIP cache cleanup. */
XXFC_API bool xx_apk_analyze_native_libraries(xx_apk *apk, xx_pd_struct *pd);
XXFC_API size_t xx_apk_get_native_library_count(const xx_apk *apk);
XXFC_API const xx_apk_native_library_info *xx_apk_get_native_library(const xx_apk *apk, size_t index);
XXFC_API size_t xx_apk_get_native_abi_count(const xx_apk *apk);
XXFC_API const char *xx_apk_get_native_abi(const xx_apk *apk, size_t index);
/* Exact ABI and filename lookup; never opens an archive-supplied path.
 * Auto-analyzes inventory and verifies ZIP decoded size/CRC. Both packed and
 * unpacked sizes must fit limit. Outputs are NULL/0 on failure; owned data
 * is released with xx_mem_free. This extracts bytes, without loading ELF. */
XXFC_API bool xx_apk_read_native_library(xx_apk *apk, const char *abi, const char *name, size_t limit, uint8_t **data, size_t *size, xx_pd_struct *pd);

static inline Abstractformat *xx_apk_to_format(xx_apk *apk)
{
    return apk ? &apk->zip.format : NULL;
}

static inline const Abstractformat *xx_apk_to_format_const(const xx_apk *apk)
{
    return apk ? &apk->zip.format : NULL;
}

static inline xx_zip *xx_apk_to_zip(xx_apk *apk)
{
    return apk ? &apk->zip : NULL;
}

static inline const xx_zip *xx_apk_to_zip_const(const xx_apk *apk)
{
    return apk ? &apk->zip : NULL;
}

#ifdef __cplusplus
}
#endif

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_apk_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_apk_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_apk_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_apk_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_apk_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif /* XXFCLIB_FORMAT_APK_H */
