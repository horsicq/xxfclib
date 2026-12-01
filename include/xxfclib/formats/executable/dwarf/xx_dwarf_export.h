/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XXFCLIB_DWARF_EXPORT_H
#define XXFCLIB_DWARF_EXPORT_H

#include "xxfclib/xxfc_defs.h"
#include "xxfclib/formats/executable/dwarf/xx_dwarf.h"
#include "xxfclib/data/xx_pd.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reconstructs source declarations from the DWARF type information and writes
 * them out as headers: C, C++, Rust, Go, Pascal and a C fallback for every
 * other language. The output language follows DW_AT_language of the
 * compilation unit; a file built from several languages produces one header
 * per language. All output is UTF-8 with CRLF line endings, exactly like the
 * Qt original writing through QIODevice::Text on Windows.
 *
 * By default the declarations are read through the xx_dwarf reader
 * (relocations applied, repeated sections concatenated): the output is
 * CORRECT. With options.bQtCompat set — and the file opened through
 * xx_dwarf_open_unrelocated() — the exporter reproduces xdwarfdump before the
 * relocation fix byte for byte: strp/strx/ref values are re-read from the
 * stored section bytes, so relocatable objects keep the bytes stored in the
 * file (usually 0, which collapses every name to the first .debug_str entry,
 * the producer string). */

typedef enum xx_dwarf_export_lang_e {
    XX_DWARF_EXPORT_LANG_UNKNOWN = 0,
    XX_DWARF_EXPORT_LANG_C,
    XX_DWARF_EXPORT_LANG_CPP,
    XX_DWARF_EXPORT_LANG_RUST,
    XX_DWARF_EXPORT_LANG_GO,
    XX_DWARF_EXPORT_LANG_PASCAL,
    XX_DWARF_EXPORT_LANG_FORTRAN,
    XX_DWARF_EXPORT_LANG_ADA,
    XX_DWARF_EXPORT_LANG_JAVA,
    XX_DWARF_EXPORT_LANG_DLANG,
    XX_DWARF_EXPORT_LANG_SWIFT,
    XX_DWARF_EXPORT_LANG_OBJC,
    XX_DWARF_EXPORT_LANG_OBJCPP,
    XX_DWARF_EXPORT_LANG_ASSEMBLER
} xx_dwarf_export_lang_t;

typedef struct xx_dwarf_export_options {
    bool bTypes;             /* structures, unions, classes, enumerations, typedefs */
    bool bFunctions;         /* function prototypes */
    bool bVariables;         /* global variables */
    bool bOffsetComments;    /* member offsets/sizes as trailing comments */
    bool bLocationComments;  /* declaration file and line as trailing comments */
    bool bIncludeGuard;      /* #ifndef guard (C/C++ only) */
    bool bAnonymousTypes;    /* kept for parity with the Qt options; never read */
    bool bQtCompat;          /* read attribute values like xdwarfdump before the
                              * relocation fix: the caller opens the file with
                              * xx_dwarf_open_unrelocated() and the exporter
                              * re-reads strp/strx/ref values from the stored
                              * section bytes; false (default): values come from
                              * the reader (relocations applied) */
    xx_dwarf_export_lang_t langForced; /* LANG_UNKNOWN: take the language from the units */
} xx_dwarf_export_options_t;

typedef struct xx_dwarf_export_result {
    bool bIsValid;
    char **listFileNames;   /* malloc'ed UTF-8 paths, one per written file */
    size_t fileNameCount;
    xx_dwarf_export_lang_t *listLanguages;
    size_t languageCount;
    uint64_t nNumberOfTypes;
    uint64_t nNumberOfFunctions;
    uint64_t nNumberOfVariables;
    char *sErrorString; /* malloc'ed, NULL when there is no error */
} xx_dwarf_export_result_t;

XXFC_API void xx_dwarf_export_default_options(xx_dwarf_export_options_t *options);

/* The DW_LANG_* value of a unit's root DIE mapped to an export language. */
XXFC_API xx_dwarf_export_lang_t xx_dwarf_export_dwarf_language_to_lang(uint64_t nDwarfLanguage);
/* "C", "C++", "Rust", "Go", "Pascal", "Fortran", "Ada", "Java", "D", "Swift",
 * "Objective-C", "Objective-C++", "Assembler", "Unknown". */
XXFC_API const char *xx_dwarf_export_lang_to_string(xx_dwarf_export_lang_t lang);
/* The suffix appended to the base name for a multi-language file: "c", "cpp",
 * "rust", "go", "pascal", "fortran", "ada", "java", "d", "swift", "objc",
 * "objcpp", "asm", "unknown". */
XXFC_API const char *xx_dwarf_export_lang_to_id(xx_dwarf_export_lang_t lang);
/* ".h", ".rs", ".go", ".pas", ".f90", ".ads", ".java", ".di", ".swift". */
XXFC_API const char *xx_dwarf_export_lang_to_extension(xx_dwarf_export_lang_t lang);
/* C, C++, ObjC, ObjC++, Assembler and Unknown share the C declarator emitter. */
XXFC_API bool xx_dwarf_export_is_c_like(xx_dwarf_export_lang_t lang);

XXFC_API void xx_dwarf_export_result_init(xx_dwarf_export_result_t *result);
XXFC_API void xx_dwarf_export_result_free(xx_dwarf_export_result_t *result);

/* Source languages present in the .debug_info units, in unit order, first
 * occurrence kept. Returns the number of languages; when langs is NULL or
 * capacity is too small only the count is returned. */
XXFC_API size_t xx_dwarf_export_get_languages(const xx_dwarf *dwarf, xx_dwarf_export_lang_t *langs, size_t capacity, xx_pd_struct *pd);

/* Renders the declarations of every unit written in lang as one buffer. The
 * text is UTF-8 with "\n" line endings (the Qt exportToString equivalent);
 * writing it as a file converts every "\n" to "\r\n" like QIODevice::Text.
 * Returns a malloc'ed buffer of out_size bytes (NULL on failure; empty export
 * yields an empty non-NULL buffer). */
XXFC_API char *xx_dwarf_export_to_string(const xx_dwarf *dwarf, xx_dwarf_export_lang_t lang, const xx_dwarf_export_options_t *options, xx_pd_struct *pd, size_t *out_size);

/* Writes the UTF-8/CRLF text of one language to an io device (device must be
 * positioned where the text goes; nothing is seeked). */
XXFC_API bool xx_dwarf_export_to_device(const xx_dwarf *dwarf, xx_dwarf_export_lang_t lang, const xx_dwarf_export_options_t *options, xx_io_device *device, xx_pd_struct *pd);

/* Writes one header per language, byte for byte like the Qt exportToFiles.
 * base_file_name is used without its extension: "types" produces "types.h",
 * "types_rust.rs", ...; a single language keeps the plain name. The directory
 * part is made absolute the way QFileInfo::absolutePath does ('/' separators).
 * Error strings match the Qt tool word for word ("No file loaded",
 * "The file contains no DWARF debug information", "Cannot write file: <path>",
 * "Nothing to export"). */
XXFC_API bool xx_dwarf_export_to_files(const xx_dwarf *dwarf, const char *base_file_name, const xx_dwarf_export_options_t *options, xx_dwarf_export_result_t *result, xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_DWARF_EXPORT_H */
