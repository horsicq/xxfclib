/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * A C port of XDWARFExport (xdwarfexport.cpp): reconstructs source
 * declarations from DWARF debug information and writes them out byte for
 * byte like the Qt tool `xdwarfdump --export`. The logic, the order of
 * decisions and the output text mirror the Qt original function by
 * function; the reader is the format-neutral xx_dwarf.
 *
 * Qt reads DWARF strings byte by byte as Latin-1 QChars; this port keeps
 * every name as a byte string in which each byte is one Latin-1 character
 * (U+0000..U+00FF) and encodes to UTF-8 only when the text is written out,
 * which reproduces the oracle's double-encoded UTF-8 names exactly.
 */

#include "xxfclib/formats/executable/dwarf/xx_dwarf_export.h"

#include "xxfclib/io/xx_io.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define GETCWD _getcwd
#else
#include <unistd.h>
#define GETCWD getcwd
#endif

/* A type reference chain deeper than this is a malformed or circular file */
#define XDEXP_MAX_RECURSION 64
/* Anonymous unions/structs nest, but not without bound */
#define XDEXP_MAX_INDENT 32

/* ------------------------------------------------------------------ */
/* Growable byte string (one byte per Latin-1 character, like the      */
/* QString the Qt exporter builds its text in)                         */
/* ------------------------------------------------------------------ */

typedef struct xdexp_buffer {
    char *data;
    size_t len;
    size_t cap;
    bool oom;
} xdexp_buffer_t;

static bool xdexp_buffer_reserve(xdexp_buffer_t *buf, size_t extra)
{
    size_t needed;
    size_t new_cap;
    char *new_data;

    if (buf->oom) {
        return false;
    }
    needed = buf->len + extra + 1;
    if (needed <= buf->cap) {
        return true;
    }
    new_cap = buf->cap ? buf->cap : 256;
    while (new_cap < needed) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = needed;
            break;
        }
        new_cap *= 2;
    }
    new_data = (char *)realloc(buf->data, new_cap);
    if (!new_data) {
        buf->oom = true;
        return false;
    }
    buf->data = new_data;
    buf->cap = new_cap;
    return true;
}

static void xdexp_buffer_putn(xdexp_buffer_t *buf, const char *s, size_t n)
{
    if (!xdexp_buffer_reserve(buf, n)) {
        return;
    }
    if (n) {
        memcpy(buf->data + buf->len, s, n);
    }
    buf->len += n;
    buf->data[buf->len] = '\0';
}

static void xdexp_buffer_puts(xdexp_buffer_t *buf, const char *s)
{
    xdexp_buffer_putn(buf, s, strlen(s));
}

static void xdexp_buffer_putc(xdexp_buffer_t *buf, char c)
{
    xdexp_buffer_putn(buf, &c, 1);
}

static void xdexp_buffer_put_u64_dec(xdexp_buffer_t *buf, uint64_t value)
{
    char tmp[24];
    int pos = (int)sizeof(tmp);

    tmp[--pos] = '\0';
    do {
        tmp[--pos] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value);

    xdexp_buffer_putn(buf, tmp + pos, sizeof(tmp) - 1 - (size_t)pos);
}

static void xdexp_buffer_put_u64_hex(xdexp_buffer_t *buf, uint64_t value)
{
    char tmp[20];
    int pos = (int)sizeof(tmp);
    static const char digits[] = "0123456789abcdef";

    tmp[--pos] = '\0';
    do {
        tmp[--pos] = digits[value & 0xfU];
        value >>= 4;
    } while (value);

    xdexp_buffer_putn(buf, tmp + pos, sizeof(tmp) - 1 - (size_t)pos);
}

static void xdexp_buffer_put_i64_dec(xdexp_buffer_t *buf, int64_t value)
{
    uint64_t magnitude;

    if (value < 0) {
        xdexp_buffer_putc(buf, '-');
        magnitude = (uint64_t)(-(value + 1)) + 1U;
    } else {
        magnitude = (uint64_t)value;
    }
    xdexp_buffer_put_u64_dec(buf, magnitude);
}

/* printf-style append; only used with fixed format strings and %s/%u/%llu. */
static void xdexp_buffer_printf(xdexp_buffer_t *buf, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    while (*format) {
        if ((format[0] == '%') && (format[1] == 's')) {
            const char *s = va_arg(args, const char *);
            xdexp_buffer_puts(buf, s ? s : "");
            format += 2;
        } else if ((format[0] == '%') && (format[1] == 'c')) {
            xdexp_buffer_putc(buf, (char)va_arg(args, int));
            format += 2;
        } else if (!strncmp(format, "%llu", 4)) {
            xdexp_buffer_put_u64_dec(buf, va_arg(args, uint64_t));
            format += 4;
        } else {
            xdexp_buffer_putc(buf, *format);
            format++;
        }
    }
    va_end(args);
}

/* _indent(n): 4 spaces per level, capped; n <= 0 prints nothing */
static void xdexp_buffer_put_indent(xdexp_buffer_t *buf, int32_t nIndent)
{
    int32_t count;

    if (nIndent <= 0) {
        return;
    }
    if (nIndent > XDEXP_MAX_INDENT) {
        nIndent = XDEXP_MAX_INDENT;
    }
    for (count = 0; count < nIndent * 4; count++) {
        xdexp_buffer_putc(buf, ' ');
    }
}

static void xdexp_buffer_init(xdexp_buffer_t *buf)
{
    memset(buf, 0, sizeof(*buf));
}

static void xdexp_buffer_free(xdexp_buffer_t *buf)
{
    free(buf->data);
    memset(buf, 0, sizeof(*buf));
}

/* ------------------------------------------------------------------ */
/* String set (the QSet<QString> of emitted types/functions/variables) */
/* ------------------------------------------------------------------ */

typedef struct xdexp_set {
    char **slots;
    size_t capacity; /* power of two, 0 when empty */
    size_t count;
    bool oom;
} xdexp_set_t;

static uint64_t xdexp_hash_bytes(const char *s, size_t n)
{
    uint64_t hash = UINT64_C(1469598103934665603);
    size_t i;

    for (i = 0; i < n; i++) {
        hash ^= (unsigned char)s[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static bool xdexp_set_grow(xdexp_set_t *set)
{
    size_t new_capacity = set->capacity ? set->capacity * 2 : 256;
    char **new_slots = (char **)calloc(new_capacity, sizeof(char *));
    size_t i;

    if (!new_slots) {
        set->oom = true;
        return false;
    }
    for (i = 0; i < set->capacity; i++) {
        char *entry = set->slots[i];
        size_t slot;

        if (!entry) {
            continue;
        }
        slot = (size_t)xdexp_hash_bytes(entry, strlen(entry)) & (new_capacity - 1);
        while (new_slots[slot]) {
            slot = (slot + 1) & (new_capacity - 1);
        }
        new_slots[slot] = entry;
    }
    free(set->slots);
    set->slots = new_slots;
    set->capacity = new_capacity;
    return true;
}

/* Returns true when the string was inserted, false when it was already
 * present (or on out of memory; the context then aborts the export). */
static bool xdexp_set_insert(xdexp_set_t *set, const char *s, size_t n)
{
    size_t slot;

    if (set->oom) {
        return false;
    }
    if ((set->count + 1) * 10 >= set->capacity * 7) {
        if (!xdexp_set_grow(set)) {
            return false;
        }
    }
    slot = (size_t)xdexp_hash_bytes(s, n) & (set->capacity - 1);
    for (;;) {
        char *entry = set->slots[slot];
        if (!entry) {
            entry = (char *)malloc(n + 1);
            if (!entry) {
                set->oom = true;
                return false;
            }
            memcpy(entry, s, n);
            entry[n] = '\0';
            set->slots[slot] = entry;
            set->count++;
            return true;
        }
        if ((strlen(entry) == n) && !memcmp(entry, s, n)) {
            return false;
        }
        slot = (slot + 1) & (set->capacity - 1);
    }
}

static bool xdexp_set_contains(xdexp_set_t *set, const char *s, size_t n)
{
    size_t slot;

    if (!set->capacity) {
        return false;
    }
    slot = (size_t)xdexp_hash_bytes(s, n) & (set->capacity - 1);
    for (;;) {
        char *entry = set->slots[slot];
        if (!entry) {
            return false;
        }
        if ((strlen(entry) == n) && !memcmp(entry, s, n)) {
            return true;
        }
        slot = (slot + 1) & (set->capacity - 1);
    }
}

static void xdexp_set_remove(xdexp_set_t *set, const char *s, size_t n)
{
    size_t slot;

    if (!set->capacity) {
        return;
    }
    slot = (size_t)xdexp_hash_bytes(s, n) & (set->capacity - 1);
    for (;;) {
        char *entry = set->slots[slot];
        if (!entry) {
            return;
        }
        if ((strlen(entry) == n) && !memcmp(entry, s, n)) {
            free(entry);
            set->slots[slot] = NULL;
            set->count--;
            return;
        }
        slot = (slot + 1) & (set->capacity - 1);
    }
}

static void xdexp_set_free(xdexp_set_t *set)
{
    size_t i;

    for (i = 0; i < set->capacity; i++) {
        free(set->slots[i]);
    }
    free(set->slots);
    memset(set, 0, sizeof(*set));
}

/* ------------------------------------------------------------------ */
/* Latin-1 character tables                                            */
/*                                                                     */
/* QChar::isLetterOrNumber() is true for Unicode categories L* and N*; */
/* the names that can reach it were decoded per byte as Latin-1, so    */
/* U+0000..U+00FF is all that matters. U+00B7 (middle dot) is Po and   */
/* becomes '_', U+00C2 stays, U+00B2/U+00B3/U+00B9/U+00BC..U+00BE are  */
/* No and stay, U+00AA/U+00BA are Lo and stay.                         */
/* ------------------------------------------------------------------ */

static bool xdexp_is_latin1_letter_or_number(uint8_t c)
{
    if ((c >= '0') && (c <= '9')) return true;  /* Nd */
    if ((c >= 'A') && (c <= 'Z')) return true;  /* Lu */
    if ((c >= 'a') && (c <= 'z')) return true;  /* Ll */
    switch (c) {
        case 0xaa: /* FEMININE ORDINAL INDICATOR, Lo */
        case 0xb2: /* SUPERSCRIPT TWO, No */
        case 0xb3: /* SUPERSCRIPT THREE, No */
        case 0xb5: /* MICRO SIGN, Ll */
        case 0xb9: /* SUPERSCRIPT ONE, No */
        case 0xba: /* MASCULINE ORDINAL INDICATOR, Lo */
        case 0xbc: /* VULGAR FRACTION ONE QUARTER, No */
        case 0xbd: /* VULGAR FRACTION ONE HALF, No */
        case 0xbe: /* VULGAR FRACTION THREE QUARTERS, No */
            return true;
        default: break;
    }
    if (c >= 0xc0) return true; /* C0-FF except D7 and F7 are letters; D7/F7 are Sm */
    return false;
}

/* QString::toUpper() for the Latin-1 range: a-z, E0-F6, F8-FE uppercase,
 * 0xDF (sharp s) has no simple uppercase mapping and stays. The two
 * mappings that leave Latin-1 (micro sign -> U+039C, 0xFF -> U+0178) are
 * handled by xdexp_guard_from_basename, the only place an uppercased name
 * is emitted. */
static uint8_t xdexp_latin1_to_upper(uint8_t c)
{
    if ((c >= 'a') && (c <= 'z')) {
        return (uint8_t)(c - 'a' + 'A');
    }
    if (((c >= 0xe0) && (c <= 0xf6)) || ((c >= 0xf8) && (c <= 0xfe))) {
        return (uint8_t)(c - 0x20);
    }
    return c;
}

static bool xdexp_is_latin1_digit(uint8_t c)
{
    return (c >= '0') && (c <= '9');
}

/* QString::trimmed(): removes QChar::isSpace() whitespace at both ends.
 * For Latin-1 that is ' ', \t, \n, \v, \f, \r, U+0085 and U+00A0. */
static bool xdexp_is_trim_char(uint8_t c)
{
    switch (c) {
        case ' ':
        case '\t':
        case '\n':
        case '\v':
        case '\f':
        case '\r':
        case 0x85:
        case 0xa0:
            return true;
        default:
            return false;
    }
}

/* ------------------------------------------------------------------ */
/* Export context (the private CONTEXT of the Qt exporter)             */
/* ------------------------------------------------------------------ */

typedef struct xdexp_context {
    xx_dwarf_export_lang_t lang;
    xx_dwarf_export_options_t options;
    const xx_dwarf *dwarf;
    /* the .debug_info DIEs of the selected units, in stream order
     * (ascending section offset); positions in this array are used
     * everywhere the Qt code uses indexes into listDies */
    const xx_dwarf_die **dies;
    size_t die_count;
    uint64_t *die_offsets; /* parallel to dies, for binary search */
    size_t *roots;
    size_t root_count;
    /* children positions per die, in stream order */
    size_t **children;
    size_t *child_counts;
    /* type unit signatures: signature -> offset of the type DIE */
    uint64_t *signatures;
    uint64_t *signature_offsets;
    size_t signature_count;
    xdexp_set_t emitted;
    xdexp_set_t in_progress;
    bool oom;
    uint64_t n_types;
    uint64_t n_functions;
    uint64_t n_variables;
    /* The Qt reader before the relocation fix never applied container
     * relocations: it read values as stored. In bQtCompat mode (the file
     * opened with xx_dwarf_open_unrelocated()) the exporter re-reads the raw
     * bytes of strp/strx/ref attributes (data_offset/data_size point into the
     * section) with the container endianness. In the default mode these
     * caches stay NULL and every value comes from the reader. */
    const uint8_t *info_data;
    uint64_t info_size;
    const uint8_t *str_data;
    uint64_t str_size;
    const uint8_t *strx_data;
    uint64_t strx_size;
    const uint8_t *linestr_data;
    uint64_t linestr_size;
    bool big_endian;
} xdexp_context_t;

/* ------------------------------------------------------------------ */
/* Raw value re-reads (Qt reads values unrelocated)                    */
/* ------------------------------------------------------------------ */

static uint64_t xdexp_raw_uint(const uint8_t *data, uint64_t size, uint64_t offset, unsigned width, bool big_endian)
{
    uint64_t result = 0;
    unsigned i;

    if (!data || (width == 0) || (width > 8) || (offset > size) || (width > size - offset)) {
        return 0;
    }
    if (big_endian) {
        for (i = 0; i < width; i++) {
            result = (result << 8) | data[offset + i];
        }
    } else {
        for (i = 0; i < width; i++) {
            result |= (uint64_t)data[offset + i] << (8 * i);
        }
    }
    return result;
}

static uint64_t xdexp_raw_uleb(const uint8_t *data, uint64_t size, uint64_t offset, unsigned *width_out)
{
    uint64_t result = 0;
    unsigned shift = 0;
    unsigned i;

    if (width_out) {
        *width_out = 0;
    }
    for (i = 0; (offset + i < size) && (i < 10); i++) {
        uint8_t byte = data[offset + i];
        result |= (uint64_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) {
            if (width_out) {
                *width_out = i + 1;
            }
            return result;
        }
        shift += 7;
    }
    return 0;
}

static int64_t xdexp_raw_sleb(const uint8_t *data, uint64_t size, uint64_t offset, unsigned *width_out)
{
    /* accumulated unsigned: a signed shift into bit 63 is undefined */
    uint64_t result = 0;
    unsigned shift = 0;
    unsigned i;

    if (width_out) {
        *width_out = 0;
    }
    for (i = 0; (offset + i < size) && (i < 10); i++) {
        uint8_t byte = data[offset + i];
        result |= (uint64_t)(byte & 0x7f) << shift;
        shift += 7;
        if (!(byte & 0x80)) {
            if ((shift < 64) && (byte & 0x40)) {
                result |= UINT64_MAX << shift;
            }
            if (width_out) {
                *width_out = i + 1;
            }
            return (int64_t)result;
        }
    }
    return 0;
}

/* Chooses the endianness the stored .debug_info lengths decode with. */
static bool xdexp_sniff_big_endian(const xx_dwarf *dwarf)
{
    uint64_t size = 0;
    const uint8_t *data = xx_dwarf_get_section_data(dwarf, XX_DWARF_SECTION_INFO, &size);
    uint64_t length_le;
    uint64_t length_be;

    if (!data || (size < 8)) {
        return false;
    }
    length_le = xdexp_raw_uint(data, size, 0, 4, false);
    length_be = xdexp_raw_uint(data, size, 0, 4, true);
    if (length_le == UINT64_C(0xffffffff)) {
        /* DWARF64: the real length is the next 8 bytes */
        length_le = xdexp_raw_uint(data, size, 4, 8, false);
        length_be = xdexp_raw_uint(data, size, 4, 8, true);
        if (length_le <= size - 12) {
            return false;
        }
        if (length_be <= size - 12) {
            return true;
        }
        return false;
    }
    if (length_le <= size - 4) {
        return false;
    }
    if (length_be <= size - 4) {
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Attribute access (Qt findAttribute/isAttributePresent semantics:    */
/* the first matching attribute wins). Default mode: values come from  */
/* the reader (string_value/unsigned_value/signed_value, relocations   */
/* applied). bQtCompat mode: values are re-read from the stored        */
/* (unrelocated) bytes the way the pre-fix Qt reader saw them.         */
/* ------------------------------------------------------------------ */

static const xx_dwarf_attribute *xdexp_find_attribute(const xx_dwarf *dwarf, const xx_dwarf_die *die, uint64_t name)
{
    return xx_dwarf_find_die_attribute(dwarf, die, name);
}

static bool xdexp_has_attribute(const xx_dwarf *dwarf, const xx_dwarf_die *die, uint64_t name)
{
    return xdexp_find_attribute(dwarf, die, name) != NULL;
}

static uint64_t xdexp_uint_attribute(xdexp_context_t *context, const xx_dwarf_die *die, uint64_t name, uint64_t default_value);
static uint64_t xdexp_str_offsets_base(xdexp_context_t *context, const xx_dwarf_attribute *attribute);

/* The stored bytes of the attribute value inside .debug_info (the
 * exporter never looks at .debug_types DIEs). */
static const uint8_t *xdexp_attr_raw_bytes(xdexp_context_t *context, const xx_dwarf_attribute *attribute, unsigned *width_out)
{
    *width_out = (unsigned)attribute->data_size;
    if ((attribute->section != XX_DWARF_SECTION_INFO) || !context->info_data || (attribute->data_offset > context->info_size) ||
        (attribute->data_size > context->info_size - attribute->data_offset)) {
        *width_out = 0;
        return NULL;
    }
    return context->info_data + attribute->data_offset;
}

/* The string at offset of .debug_str as the Qt reader returns it. The
 * result points into the section and is NUL-terminated; NULL when the
 * offset is outside the section or no NUL terminates the bytes. */
static const char *xdexp_raw_string(xdexp_context_t *context, uint64_t offset, size_t *length_out)
{
    const uint8_t *data = context->str_data;
    uint64_t size = context->str_size;
    uint64_t end;

    *length_out = 0;
    if (!data || (offset >= size)) {
        return NULL;
    }
    end = offset;
    while ((end < size) && (data[end] != 0)) {
        end++;
    }
    if (end == size) {
        return NULL; /* unterminated: treat as unreadable rather than unsafe */
    }
    *length_out = (size_t)(end - offset);
    return (const char *)data + offset;
}

/* The string of an attribute. Default mode: the reader-resolved
 * string_value (NULL when the attribute holds no string; callers treat that
 * as ""). bQtCompat mode: the string the pre-fix Qt reader resolved from the
 * stored bytes. */
static const char *xdexp_attr_string(xdexp_context_t *context, const xx_dwarf_attribute *attribute, size_t *length_out)
{
    const xx_dwarf_unit *unit;
    const uint8_t *raw;
    unsigned width;
    uint64_t offset;

    *length_out = 0;

    if (!context->options.bQtCompat) {
        if (attribute->string_value) {
            *length_out = strlen(attribute->string_value);
            return attribute->string_value;
        }
        return NULL;
    }

    switch (attribute->form) {
        case XX_DW_FORM_STRP:
        case XX_DW_FORM_GNU_STRP_ALT: /* Qt resolves both through getString() */
            raw = xdexp_attr_raw_bytes(context, attribute, &width);
            if (raw) {
                offset = xdexp_raw_uint(raw, width, 0, width, context->big_endian);
                return xdexp_raw_string(context, offset, length_out);
            }
            break;

        case XX_DW_FORM_LINE_STRP:
            raw = xdexp_attr_raw_bytes(context, attribute, &width);
            if (raw && context->linestr_data) {
                uint64_t string_offset = xdexp_raw_uint(raw, width, 0, width, context->big_endian);
                const uint8_t *data = context->linestr_data;
                uint64_t size = context->linestr_size;
                uint64_t end;
                if (string_offset < size) {
                    end = string_offset;
                    while ((end < size) && (data[end] != 0)) {
                        end++;
                    }
                    if (end < size) {
                        *length_out = (size_t)(end - string_offset);
                        return (const char *)data + string_offset;
                    }
                }
                return NULL;
            }
            break;

        case XX_DW_FORM_STRX:
        case XX_DW_FORM_GNU_STR_INDEX:
        case XX_DW_FORM_STRX1:
        case XX_DW_FORM_STRX2:
        case XX_DW_FORM_STRX3:
        case XX_DW_FORM_STRX4: {
            uint64_t index = attribute->unsigned_value;
            uint64_t base;
            uint64_t entry;
            uint64_t entry_size;

            unit = xx_dwarf_get_unit(context->dwarf, attribute->unit_index);
            if (!unit) {
                break;
            }
            base = xdexp_str_offsets_base(context, attribute);
            entry_size = unit->offset_size;
            if (index > (UINT64_MAX - base) / entry_size) {
                return NULL;
            }
            entry = base + index * entry_size;
            if (!context->strx_data || (entry > context->strx_size) || (entry_size > context->strx_size - entry)) {
                return NULL;
            }
            offset = xdexp_raw_uint(context->strx_data + entry, (unsigned)entry_size, 0, (unsigned)entry_size, context->big_endian);
            return xdexp_raw_string(context, offset, length_out);
        }

        case XX_DW_FORM_STRING:
        default:
            break;
    }

    if (attribute->string_value) {
        *length_out = strlen(attribute->string_value);
        return attribute->string_value;
    }
    return NULL;
}

/* The unsigned value of an attribute.
 * Qt semantics: sdata/implicit_const set nSValue and nValue = (quint64)nSValue,
 * so a uint attribute read of a signed form yields the wrapped signed value.
 * Default mode: the reader's decoded values follow the same rule. */
static uint64_t xdexp_attr_uint(xdexp_context_t *context, const xx_dwarf_attribute *attribute)
{
    const uint8_t *raw;
    unsigned width;

    if (!context->options.bQtCompat) {
        if (attribute->kind == XX_DWARF_VALUE_SIGNED) {
            return (uint64_t)attribute->signed_value;
        }
        return attribute->unsigned_value;
    }

    switch (attribute->form) {
        case XX_DW_FORM_IMPLICIT_CONST:
            return (uint64_t)attribute->signed_value;

        case XX_DW_FORM_SDATA: {
            int64_t value = xdexp_raw_sleb(context->info_data, context->info_size, attribute->data_offset, NULL);
            return (uint64_t)value;
        }

        case XX_DW_FORM_UDATA: {
            uint64_t value = xdexp_raw_uleb(context->info_data, context->info_size, attribute->data_offset, NULL);
            return value;
        }

        case XX_DW_FORM_FLAG_PRESENT:
            return 1;

        case XX_DW_FORM_DATA16:
        case XX_DW_FORM_BLOCK:
        case XX_DW_FORM_BLOCK1:
        case XX_DW_FORM_BLOCK2:
        case XX_DW_FORM_BLOCK4:
        case XX_DW_FORM_EXPRLOC:
            /* the Qt reader keeps these in baValue only; its nValue stays 0 */
            return 0;

        case XX_DW_FORM_DATA1:
        case XX_DW_FORM_DATA2:
        case XX_DW_FORM_DATA4:
        case XX_DW_FORM_DATA8:
        case XX_DW_FORM_FLAG:
        case XX_DW_FORM_ADDR:
        case XX_DW_FORM_SEC_OFFSET:
            raw = xdexp_attr_raw_bytes(context, attribute, &width);
            if (raw) {
                return xdexp_raw_uint(raw, width, 0, width, context->big_endian);
            }
            return attribute->unsigned_value;

        default:
            return attribute->unsigned_value;
    }
}

static uint64_t xdexp_uint_attribute(xdexp_context_t *context, const xx_dwarf_die *die, uint64_t name, uint64_t default_value)
{
    const xx_dwarf_attribute *attribute = xdexp_find_attribute(context->dwarf, die, name);

    if (!attribute) {
        return default_value;
    }
    return xdexp_attr_uint(context, attribute);
}

/* DW_AT_str_offsets_base as the Qt reader computes it: the attribute of
 * the unit root when present, else 8/16 for DWARF32/64. */
static uint64_t xdexp_str_offsets_base(xdexp_context_t *context, const xx_dwarf_attribute *attribute)
{
    const xx_dwarf_unit *unit = xx_dwarf_get_unit(context->dwarf, attribute->unit_index);
    const xx_dwarf_die *root;

    if (!unit || (unit->die_count == 0)) {
        return 0;
    }
    root = xx_dwarf_get_die(context->dwarf, unit->die_index);
    if (root && xdexp_has_attribute(context->dwarf, root, XX_DW_AT_STR_OFFSETS_BASE)) {
        return xdexp_uint_attribute(context, root, XX_DW_AT_STR_OFFSETS_BASE, 0);
    }
    return (unit->offset_size == 8) ? 16 : 8;
}

/* The reference target of an attribute as a section offset. Default mode:
 * the reader-normalized offset (ref1..ref_udata: unit-relative already added
 * to the unit offset; ref_addr: absolute). bQtCompat mode: computed from the
 * stored bytes the way the pre-fix Qt reader computed it. */
static int64_t xdexp_attr_ref_offset(xdexp_context_t *context, const xx_dwarf_attribute *attribute)
{
    const xx_dwarf_unit *unit = xx_dwarf_get_unit(context->dwarf, attribute->unit_index);
    const uint8_t *raw;
    unsigned width;

    if (!context->options.bQtCompat) {
        return (int64_t)attribute->unsigned_value;
    }

    switch (attribute->form) {
        case XX_DW_FORM_REF1:
        case XX_DW_FORM_REF2:
        case XX_DW_FORM_REF4:
        case XX_DW_FORM_REF8:
            raw = xdexp_attr_raw_bytes(context, attribute, &width);
            if (raw && unit) {
                return (int64_t)(unit->offset + xdexp_raw_uint(raw, width, 0, width, context->big_endian));
            }
            return (int64_t)attribute->unsigned_value;

        case XX_DW_FORM_REF_UDATA:
            /* a ULEB cannot be relocated: the stored bytes are the value */
            return (int64_t)attribute->unsigned_value;

        case XX_DW_FORM_REF_ADDR:
            raw = xdexp_attr_raw_bytes(context, attribute, &width);
            if (raw) {
                return (int64_t)xdexp_raw_uint(raw, width, 0, width, context->big_endian);
            }
            return (int64_t)attribute->unsigned_value;

        default:
            return (int64_t)attribute->unsigned_value;
    }
}

/* The bytes of a string attribute (Latin-1 per-byte decoded in Qt); NULL
 * when the attribute is absent or holds no string. */
static const char *xdexp_string_attribute(xdexp_context_t *context, const xx_dwarf_die *die, uint64_t name)
{
    const xx_dwarf_attribute *attribute = xdexp_find_attribute(context->dwarf, die, name);
    size_t length;

    if (!attribute) {
        return NULL;
    }
    return xdexp_attr_string(context, attribute, &length);
}

/* ------------------------------------------------------------------ */
/* DIE lookup                                                          */
/* ------------------------------------------------------------------ */

/* Position of the DIE at section offset, or SIZE_MAX (the Qt
 * mapOffsetToIndex contains only the selected .debug_info DIEs, so a
 * reference into .debug_types resolves to nothing). */
static size_t xdexp_position_by_offset(const xdexp_context_t *context, int64_t offset)
{
    size_t low = 0;
    size_t high;

    if (offset < 0) {
        return SIZE_MAX;
    }
    high = context->die_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (context->die_offsets[middle] < (uint64_t)offset) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    if ((low < context->die_count) && (context->die_offsets[low] == (uint64_t)offset)) {
        return low;
    }
    return SIZE_MAX;
}

/* DW_AT_type as a DIE offset. DW_FORM_ref_sig8 carries a type unit
 * signature instead, looked up in the context's signature map. */
static int64_t xdexp_resolve_type_offset(xdexp_context_t *context, const xx_dwarf_die *die)
{
    const xx_dwarf_attribute *attribute;

    if (!xdexp_has_attribute(context->dwarf, die, XX_DW_AT_TYPE)) {
        return -1;
    }
    attribute = xdexp_find_attribute(context->dwarf, die, XX_DW_AT_TYPE);

    if (attribute->form == XX_DW_FORM_REF_SIG8) {
        size_t i;

        for (i = 0; i < context->signature_count; i++) {
            if (context->signatures[i] == attribute->unsigned_value) {
                return (int64_t)context->signature_offsets[i];
            }
        }
        return -1;
    }

    return xdexp_attr_ref_offset(context, attribute);
}

/* ------------------------------------------------------------------ */
/* Names                                                               */
/* ------------------------------------------------------------------ */

/* _sanitize: keep Unicode letter/number characters and '_', replace every
 * other character with '_'; empty result becomes "_unnamed"; a leading
 * digit of the result gets a '_' prepended. Works per Latin-1 byte. */
static void xdexp_sanitize(const char *name, size_t length, xdexp_buffer_t *result)
{
    size_t i;

    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }

    for (i = 0; i < length; i++) {
        uint8_t c = (uint8_t)name[i];
        xdexp_buffer_putc(result, (xdexp_is_latin1_letter_or_number(c) || (c == '_')) ? (char)c : '_');
    }

    if (result->len == 0) {
        xdexp_buffer_puts(result, "_unnamed");
    }

    if (!result->oom && (result->len > 0) && xdexp_is_latin1_digit((uint8_t)result->data[0])) {
        if (xdexp_buffer_reserve(result, 1)) {
            memmove(result->data + 1, result->data, result->len + 1);
            result->data[0] = '_';
            result->len++;
        }
    }
}

static void xdexp_sanitize_cstr(const char *name, xdexp_buffer_t *result)
{
    xdexp_sanitize(name ? name : "", name ? strlen(name) : 0, result);
}

/* The synthetic name of an unnamed DIE: _anon_<kind>_<lowercase hex offset> */
static void xdexp_anonymous_name(const xx_dwarf_die *die, xdexp_buffer_t *result)
{
    const char *kind = "type";

    if (die->tag == XX_DW_TAG_STRUCTURE_TYPE) {
        kind = "struct";
    } else if (die->tag == XX_DW_TAG_UNION_TYPE) {
        kind = "union";
    } else if (die->tag == XX_DW_TAG_CLASS_TYPE) {
        kind = "class";
    } else if (die->tag == XX_DW_TAG_ENUMERATION_TYPE) {
        kind = "enum";
    }

    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }
    xdexp_buffer_printf(result, "_anon_%s_", kind);
    xdexp_buffer_put_u64_hex(result, die->offset);
}

/* _dieName: DW_AT_name, DW_AT_linkage_name as the fallback for code DIEs
 * only, then the synthetic anonymous name. */
static void xdexp_die_name(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *result)
{
    const char *name = xdexp_string_attribute(context, die, XX_DW_AT_NAME);
    size_t length = name ? strlen(name) : 0;

    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }

    if (length == 0) {
        bool is_code = (die->tag == XX_DW_TAG_SUBPROGRAM) || (die->tag == XX_DW_TAG_VARIABLE);

        if (is_code) {
            name = xdexp_string_attribute(context, die, XX_DW_AT_LINKAGE_NAME);
            length = name ? strlen(name) : 0;
        }
    }

    if (length) {
        xdexp_buffer_putn(result, name, length);
    } else {
        xdexp_anonymous_name(die, result);
    }
}

/* _cTypeName: the sanitized identifier a type is emitted under */
static void xdexp_c_type_name(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *result)
{
    xdexp_buffer_t name;

    xdexp_buffer_init(&name);
    xdexp_die_name(context, die, &name);
    xdexp_sanitize(name.data ? name.data : "", name.len, result);
    xdexp_buffer_free(&name);
}

/* QString::toUpper() over the Latin-1 bytes of a buffer, in place. */
static void xdexp_buffer_to_upper(xdexp_buffer_t *buf)
{
    size_t i;

    for (i = 0; i < buf->len; i++) {
        buf->data[i] = (char)xdexp_latin1_to_upper((uint8_t)buf->data[i]);
    }
}

/* ------------------------------------------------------------------ */
/* Comment helpers                                                     */
/* ------------------------------------------------------------------ */

static const char *xdexp_comment_begin(xx_dwarf_export_lang_t lang)
{
    if (lang == XX_DWARF_EXPORT_LANG_PASCAL) return "{ ";
    if (lang == XX_DWARF_EXPORT_LANG_FORTRAN) return "! ";
    if (lang == XX_DWARF_EXPORT_LANG_ADA) return "-- ";
    return "// ";
}

static const char *xdexp_comment_end(xx_dwarf_export_lang_t lang)
{
    if (lang == XX_DWARF_EXPORT_LANG_PASCAL) return " }";
    return "";
}

/* _locationComment (bLocationComments is off on the CLI, so this only
 * ever produces an empty string; ported for parity). */
static void xdexp_location_comment(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *result)
{
    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }

    if (!context->options.bLocationComments) {
        return;
    }
    if (!xdexp_has_attribute(context->dwarf, die, XX_DW_AT_DECL_LINE)) {
        return;
    }
    xdexp_buffer_printf(result, "  %sline %llu, file %llu%s", xdexp_comment_begin(context->lang),
                        xdexp_uint_attribute(context, die, XX_DW_AT_DECL_LINE, 0), xdexp_uint_attribute(context, die, XX_DW_AT_DECL_FILE, 0),
                        xdexp_comment_end(context->lang));
}

/* ------------------------------------------------------------------ */
/* C declarator builder                                                */
/* ------------------------------------------------------------------ */

static bool xdexp_needs_declarator_grouping(const char *declarator, size_t length)
{
    /* A leading pointer/reference, or a pointer-to-member "C::*", binds
     * looser than a postfix (params)/[dim]. */
    if (length && ((declarator[0] == '*') || (declarator[0] == '&'))) {
        return true;
    }
    if (length >= 3) {
        size_t i;
        for (i = 0; i + 2 < length; i++) {
            if ((declarator[i] == ':') && (declarator[i + 1] == ':') && (declarator[i + 2] == '*')) {
                return true;
            }
        }
    }
    return false;
}

/* Removes QChar::isSpace() whitespace at both ends, like QString::trimmed(). */
static void xdexp_trimmed_range(const char *text, size_t length, size_t *start, size_t *end)
{
    size_t first = 0;
    size_t last = length;

    while ((first < last) && xdexp_is_trim_char((uint8_t)text[first])) {
        first++;
    }
    while ((last > first) && xdexp_is_trim_char((uint8_t)text[last - 1])) {
        last--;
    }
    *start = first;
    *end = last;
}

static void xdexp_c_parameters(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *result);

/* The recursive type -> declaration-text function. */
static void xdexp_c_declaration(xdexp_context_t *context, int64_t type_offset, const char *declarator, size_t declarator_length, int32_t recursion,
                                xdexp_buffer_t *result)
{
    size_t position;
    const xx_dwarf_die *die;
    xdexp_buffer_t name;

    if (recursion > XDEXP_MAX_RECURSION) {
        xdexp_buffer_puts(result, "void /* recursion */ ");
        xdexp_buffer_putn(result, declarator, declarator_length);
        return;
    }

    position = xdexp_position_by_offset(context, type_offset);
    if (position == SIZE_MAX) {
        /* No DW_AT_type means void in C */
        xdexp_buffer_puts(result, "void");
        if (declarator_length) {
            xdexp_buffer_putc(result, ' ');
            xdexp_buffer_putn(result, declarator, declarator_length);
        }
        return;
    }
    die = context->dies[position];
    xdexp_buffer_init(&name);

    switch (die->tag) {
        case XX_DW_TAG_BASE_TYPE:
        case XX_DW_TAG_UNSPECIFIED_TYPE: {
            /* Base type names such as "long unsigned int" are valid C as
             * they stand: raw, never sanitized. */
            xdexp_die_name(context, die, &name);
            xdexp_buffer_putn(result, name.data ? name.data : "", name.len);
            if (declarator_length) {
                xdexp_buffer_putc(result, ' ');
                xdexp_buffer_putn(result, declarator, declarator_length);
            }
            break;
        }

        case XX_DW_TAG_TYPEDEF: {
            xdexp_c_type_name(context, die, &name);
            xdexp_buffer_putn(result, name.data ? name.data : "", name.len);
            if (declarator_length) {
                xdexp_buffer_putc(result, ' ');
                xdexp_buffer_putn(result, declarator, declarator_length);
            }
            break;
        }

        case XX_DW_TAG_STRUCTURE_TYPE:
        case XX_DW_TAG_UNION_TYPE:
        case XX_DW_TAG_CLASS_TYPE:
        case XX_DW_TAG_ENUMERATION_TYPE: {
            const char *keyword = "";
            bool has_keyword = true;

            if (die->tag == XX_DW_TAG_STRUCTURE_TYPE) {
                keyword = "struct";
            } else if (die->tag == XX_DW_TAG_UNION_TYPE) {
                keyword = "union";
            } else if (die->tag == XX_DW_TAG_ENUMERATION_TYPE) {
                keyword = "enum";
            } else if (context->lang == XX_DWARF_EXPORT_LANG_C) {
                keyword = "struct"; /* C has no class keyword */
            } else {
                keyword = "class";
            }

            xdexp_c_type_name(context, die, &name);
            if (has_keyword) {
                xdexp_buffer_puts(result, keyword);
                xdexp_buffer_putc(result, ' ');
            }
            xdexp_buffer_putn(result, name.data ? name.data : "", name.len);
            if (declarator_length) {
                xdexp_buffer_putc(result, ' ');
                xdexp_buffer_putn(result, declarator, declarator_length);
            }
            break;
        }

        case XX_DW_TAG_POINTER_TYPE:
        case XX_DW_TAG_REFERENCE_TYPE:
        case XX_DW_TAG_RVALUE_REFERENCE_TYPE: {
            xdexp_buffer_t inner;
            char marker;

            xdexp_buffer_init(&inner);
            if (die->tag == XX_DW_TAG_POINTER_TYPE) {
                marker = '*';
            } else if (die->tag == XX_DW_TAG_REFERENCE_TYPE) {
                marker = '&';
            } else {
                marker = 0; /* "&&" handled below */
            }
            if (marker) {
                xdexp_buffer_putc(&inner, marker);
            } else {
                xdexp_buffer_puts(&inner, "&&");
            }
            xdexp_buffer_putn(&inner, declarator, declarator_length);
            xdexp_c_declaration(context, xdexp_resolve_type_offset(context, die), inner.data ? inner.data : "", inner.len, recursion + 1, result);
            xdexp_buffer_free(&inner);
            break;
        }

        case XX_DW_TAG_CONST_TYPE:
        case XX_DW_TAG_VOLATILE_TYPE:
        case XX_DW_TAG_RESTRICT_TYPE:
        case XX_DW_TAG_ATOMIC_TYPE: {
            const char *qualifier = "const";
            int64_t inner_offset;
            size_t inner_position;
            const xx_dwarf_die *inner_die;
            xdexp_buffer_t combined;
            xdexp_buffer_t inner;

            if (die->tag == XX_DW_TAG_VOLATILE_TYPE) {
                qualifier = "volatile";
            } else if (die->tag == XX_DW_TAG_RESTRICT_TYPE) {
                /* restrict is a C keyword; C++ compilers spell it __restrict */
                qualifier = (context->lang == XX_DWARF_EXPORT_LANG_C) ? "restrict" : "__restrict";
            } else if (die->tag == XX_DW_TAG_ATOMIC_TYPE) {
                qualifier = "_Atomic";
            }

            inner_offset = xdexp_resolve_type_offset(context, die);
            inner_position = xdexp_position_by_offset(context, inner_offset);
            inner_die = (inner_position != SIZE_MAX) ? context->dies[inner_position] : NULL;

            xdexp_buffer_init(&combined);
            xdexp_buffer_init(&inner);

            /* "int * const p" when the qualifier applies to a pointer,
             * "const int p" when it applies to the pointed-to type */
            if (inner_die && (inner_die->tag == XX_DW_TAG_POINTER_TYPE)) {
                size_t start;
                size_t end;

                xdexp_buffer_printf(&combined, "%s ", qualifier);
                xdexp_buffer_putn(&combined, declarator, declarator_length);
                xdexp_trimmed_range(combined.data ? combined.data : "", combined.len, &start, &end);
                xdexp_c_declaration(context, inner_offset, combined.data + start, end - start, recursion + 1, result);
            } else {
                size_t qualifier_length = strlen(qualifier);

                xdexp_c_declaration(context, inner_offset, declarator, declarator_length, recursion + 1, &inner);

                /* Some producers nest the same qualifier twice */
                if ((inner.len >= qualifier_length + 1) && !strncmp(inner.data ? inner.data : "", qualifier, qualifier_length) &&
                    (inner.data[qualifier_length] == ' ')) {
                    xdexp_buffer_putn(result, inner.data ? inner.data : "", inner.len);
                } else {
                    xdexp_buffer_printf(result, "%s ", qualifier);
                    xdexp_buffer_putn(result, inner.data ? inner.data : "", inner.len);
                }
            }
            xdexp_buffer_free(&combined);
            xdexp_buffer_free(&inner);
            break;
        }

        case XX_DW_TAG_ARRAY_TYPE: {
            xdexp_buffer_t inner_declarator;
            size_t i;
            size_t child_count = context->child_counts[position];
            const size_t *children = context->children[position];

            xdexp_buffer_init(&inner_declarator);
            xdexp_buffer_putn(&inner_declarator, declarator, declarator_length);

            /* A pointer/reference/member-pointer to an array needs
             * parentheses: int (*p)[4] */
            if (xdexp_needs_declarator_grouping(inner_declarator.data ? inner_declarator.data : "", inner_declarator.len)) {
                xdexp_buffer_putc(&inner_declarator, ')');
                memmove(inner_declarator.data + 1, inner_declarator.data, inner_declarator.len);
                inner_declarator.data[0] = '(';
                inner_declarator.len++;
                inner_declarator.data[inner_declarator.len] = '\0';
            }

            {
                bool any_dimension = false;
                for (i = 0; i < child_count; i++) {
                    const xx_dwarf_die *child = context->dies[children[i]];
                    if ((child->tag != XX_DW_TAG_SUBRANGE_TYPE) && (child->tag != XX_DW_TAG_GENERIC_SUBRANGE)) {
                        continue;
                    }
                    any_dimension = true;
                    xdexp_buffer_putc(&inner_declarator, '[');
                    if (xdexp_has_attribute(context->dwarf, child, XX_DW_AT_COUNT)) {
                        xdexp_buffer_put_u64_dec(&inner_declarator, xdexp_uint_attribute(context, child, XX_DW_AT_COUNT, 0));
                    } else if (xdexp_has_attribute(context->dwarf, child, XX_DW_AT_UPPER_BOUND)) {
                        xdexp_buffer_put_u64_dec(&inner_declarator, xdexp_uint_attribute(context, child, XX_DW_AT_UPPER_BOUND, 0) + 1U);
                    }
                    /* else: flexible array member, empty between the brackets */
                    xdexp_buffer_putc(&inner_declarator, ']');
                }
                if (!any_dimension) {
                    xdexp_buffer_puts(&inner_declarator, "[]");
                }
            }

            xdexp_c_declaration(context, xdexp_resolve_type_offset(context, die), inner_declarator.data ? inner_declarator.data : "", inner_declarator.len, recursion + 1,
                                result);
            xdexp_buffer_free(&inner_declarator);
            break;
        }

        case XX_DW_TAG_SUBROUTINE_TYPE: {
            xdexp_buffer_t inner_declarator;
            xdexp_buffer_t parameters;

            xdexp_buffer_init(&inner_declarator);
            xdexp_buffer_init(&parameters);
            xdexp_buffer_putn(&inner_declarator, declarator, declarator_length);

            /* int (*f)(void), void (C::*m)(int) */
            if (xdexp_needs_declarator_grouping(inner_declarator.data ? inner_declarator.data : "", inner_declarator.len)) {
                xdexp_buffer_putc(&inner_declarator, ')');
                memmove(inner_declarator.data + 1, inner_declarator.data, inner_declarator.len);
                inner_declarator.data[0] = '(';
                inner_declarator.len++;
                inner_declarator.data[inner_declarator.len] = '\0';
            }

            xdexp_c_parameters(context, die, &parameters);
            xdexp_buffer_putc(&inner_declarator, '(');
            xdexp_buffer_putn(&inner_declarator, parameters.data ? parameters.data : "", parameters.len);
            xdexp_buffer_putc(&inner_declarator, ')');

            xdexp_c_declaration(context, xdexp_resolve_type_offset(context, die), inner_declarator.data ? inner_declarator.data : "", inner_declarator.len, recursion + 1,
                                result);
            xdexp_buffer_free(&inner_declarator);
            xdexp_buffer_free(&parameters);
            break;
        }

        case XX_DW_TAG_PTR_TO_MEMBER_TYPE: {
            int64_t containing_offset = -1;
            size_t containing_position = SIZE_MAX;
            xdexp_buffer_t scope;
            xdexp_buffer_t inner_declarator;

            if (xdexp_has_attribute(context->dwarf, die, XX_DW_AT_CONTAINING_TYPE)) {
                containing_offset = xdexp_attr_ref_offset(context, xdexp_find_attribute(context->dwarf, die, XX_DW_AT_CONTAINING_TYPE));
                containing_position = xdexp_position_by_offset(context, containing_offset);
            }

            xdexp_buffer_init(&scope);
            if (containing_position != SIZE_MAX) {
                /* The scope must match the sanitized name the class is
                 * defined under (Box<int> is emitted as Box_int_) */
                xdexp_c_type_name(context, context->dies[containing_position], &scope);
            } else {
                xdexp_buffer_puts(&scope, "_unknown");
            }

            xdexp_buffer_init(&inner_declarator);
            xdexp_buffer_putn(&inner_declarator, scope.data ? scope.data : "", scope.len);
            xdexp_buffer_puts(&inner_declarator, "::*");
            xdexp_buffer_putn(&inner_declarator, declarator, declarator_length);

            xdexp_c_declaration(context, xdexp_resolve_type_offset(context, die), inner_declarator.data ? inner_declarator.data : "", inner_declarator.len, recursion + 1,
                                result);
            xdexp_buffer_free(&scope);
            xdexp_buffer_free(&inner_declarator);
            break;
        }

        default: {
            /* Any other tag: fall back to whatever name it carries */
            xdexp_die_name(context, die, &name);
            xdexp_buffer_putn(result, name.data ? name.data : "", name.len);
            if (declarator_length) {
                xdexp_buffer_putc(result, ' ');
                xdexp_buffer_putn(result, declarator, declarator_length);
            }
            break;
        }
    }

    xdexp_buffer_free(&name);
}

/* _cParameters: formal_parameter children in order. Zero parameters render
 * as "void" for C and as "" for every other language. */
static void xdexp_c_parameters(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *result)
{
    size_t position = xdexp_position_by_offset(context, (int64_t)die->offset);
    size_t child_count = (position != SIZE_MAX) ? context->child_counts[position] : 0;
    const size_t *children = (position != SIZE_MAX) ? context->children[position] : NULL;
    size_t i;
    size_t kept = 0;
    bool is_variadic = false;

    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }

    for (i = 0; i < child_count; i++) {
        const xx_dwarf_die *child = context->dies[children[i]];
        const char *raw_name;
        xdexp_buffer_t declaration;

        if (child->tag == XX_DW_TAG_UNSPECIFIED_PARAMETERS) {
            is_variadic = true;
            continue;
        }
        if (child->tag != XX_DW_TAG_FORMAL_PARAMETER) {
            continue;
        }

        raw_name = xdexp_string_attribute(context, child, XX_DW_AT_NAME);

        /* An artificial parameter is the implicit this */
        if (xdexp_has_attribute(context->dwarf, child, XX_DW_AT_ARTIFICIAL) && (!raw_name || !raw_name[0])) {
            continue;
        }

        xdexp_buffer_init(&declaration);

        if (kept) {
            xdexp_buffer_puts(result, ", ");
        }
        kept++;

        if ((!raw_name) || (!raw_name[0])) {
            /* Unnamed parameters are numbered */
            xdexp_buffer_printf(&declaration, "_a%llu", (uint64_t)(kept - 1));
        } else {
            xdexp_buffer_t sanitized;
            xdexp_buffer_init(&sanitized);
            xdexp_sanitize_cstr(raw_name, &sanitized);
            xdexp_buffer_putn(&declaration, sanitized.data ? sanitized.data : "", sanitized.len);
            xdexp_buffer_free(&sanitized);
        }

        xdexp_c_declaration(context, xdexp_resolve_type_offset(context, child), declaration.data ? declaration.data : "", declaration.len, 0, result);
        xdexp_buffer_free(&declaration);
    }

    if (is_variadic) {
        if (kept == 0) {
            xdexp_buffer_puts(result, "...");
            return;
        }
        xdexp_buffer_puts(result, ", ...");
    }

    if (kept == 0) {
        if (context->lang == XX_DWARF_EXPORT_LANG_C) {
            xdexp_buffer_puts(result, "void");
        }
    }
}

/* ------------------------------------------------------------------ */
/* C-like emission                                                     */
/* ------------------------------------------------------------------ */

static void xdexp_emit_c_type(xdexp_context_t *context, size_t position, xdexp_buffer_t *text, int32_t indent, int32_t recursion);
static void xdexp_emit_dependency(xdexp_context_t *context, int64_t type_offset, xdexp_buffer_t *text, int32_t indent, int32_t recursion, bool through_pointer);

/* "<tag decimal>:<name>", the dedup key of a type */
static void xdexp_type_key(const xx_dwarf_die *die, const char *name, size_t name_length, xdexp_buffer_t *result)
{
    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }
    xdexp_buffer_put_u64_dec(result, die->tag);
    xdexp_buffer_putc(result, ':');
    xdexp_buffer_putn(result, name, name_length);
}

/* Emits what type_offset needs before it can be used. Tagged types are
 * only pulled in when held by value (a pointer is covered by the forward
 * declarations), but typedefs are always needed: C cannot forward declare
 * one. */
static void xdexp_emit_dependency(xdexp_context_t *context, int64_t type_offset, xdexp_buffer_t *text, int32_t indent, int32_t recursion, bool through_pointer)
{
    size_t position;
    const xx_dwarf_die *die;

    if (recursion > XDEXP_MAX_RECURSION) {
        return;
    }

    position = xdexp_position_by_offset(context, type_offset);
    if (position == SIZE_MAX) {
        return;
    }
    die = context->dies[position];

    switch (die->tag) {
        case XX_DW_TAG_POINTER_TYPE:
        case XX_DW_TAG_REFERENCE_TYPE:
        case XX_DW_TAG_RVALUE_REFERENCE_TYPE:
        case XX_DW_TAG_PTR_TO_MEMBER_TYPE:
            xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, die), text, indent, recursion + 1, true);
            return;

        case XX_DW_TAG_SUBROUTINE_TYPE: {
            size_t i;
            size_t child_count = context->child_counts[position];
            const size_t *children = context->children[position];

            /* The return type only needs a forward declaration, but every
             * parameter type has to be declared as well */
            xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, die), text, indent, recursion + 1, true);

            for (i = 0; i < child_count; i++) {
                const xx_dwarf_die *child = context->dies[children[i]];
                if (child->tag == XX_DW_TAG_FORMAL_PARAMETER) {
                    xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, child), text, indent, recursion + 1, true);
                }
            }
            return;
        }

        case XX_DW_TAG_CONST_TYPE:
        case XX_DW_TAG_VOLATILE_TYPE:
        case XX_DW_TAG_RESTRICT_TYPE:
        case XX_DW_TAG_ATOMIC_TYPE:
        case XX_DW_TAG_ARRAY_TYPE:
            xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, die), text, indent, recursion + 1, through_pointer);
            return;

        case XX_DW_TAG_TYPEDEF:
            /* The target is resolved first even when the typedef is already out */
            xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, die), text, indent, recursion + 1, through_pointer);
            xdexp_emit_c_type(context, position, text, indent, recursion + 1);
            return;

        case XX_DW_TAG_STRUCTURE_TYPE:
        case XX_DW_TAG_UNION_TYPE:
        case XX_DW_TAG_CLASS_TYPE:
        case XX_DW_TAG_ENUMERATION_TYPE:
            if (!through_pointer) {
                xdexp_emit_c_type(context, position, text, indent, recursion + 1);
            }
            return;

        default:
            return;
    }
}

/* Declares the return and parameter types of a subprogram before its
 * prototype. A declaration tolerates incomplete tagged types, so only
 * typedefs are forced. */
static void xdexp_emit_signature_dependencies(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *text, int32_t indent)
{
    size_t position = xdexp_position_by_offset(context, (int64_t)die->offset);
    size_t child_count = (position != SIZE_MAX) ? context->child_counts[position] : 0;
    const size_t *children = (position != SIZE_MAX) ? context->children[position] : NULL;
    size_t i;

    xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, die), text, indent, 0, true);

    for (i = 0; i < child_count; i++) {
        const xx_dwarf_die *child = context->dies[children[i]];
        if (child->tag == XX_DW_TAG_FORMAL_PARAMETER) {
            xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, child), text, indent, 0, true);
        }
    }
}

static void xdexp_emit_c_typedef(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *text, int32_t indent)
{
    xdexp_buffer_t name;
    xdexp_buffer_t declaration;
    xdexp_buffer_t location;

    xdexp_buffer_init(&name);
    xdexp_buffer_init(&declaration);
    xdexp_buffer_init(&location);

    /* The alias is the sanitized DIE name */
    {
        xdexp_buffer_t raw;
        xdexp_buffer_init(&raw);
        xdexp_die_name(context, die, &raw);
        xdexp_sanitize(raw.data ? raw.data : "", raw.len, &name);
        xdexp_buffer_free(&raw);
    }

    xdexp_c_declaration(context, xdexp_resolve_type_offset(context, die), name.data ? name.data : "", name.len, 0, &declaration);
    xdexp_location_comment(context, die, &location);

    xdexp_buffer_put_indent(text, indent);
    xdexp_buffer_puts(text, "typedef ");
    xdexp_buffer_putn(text, declaration.data ? declaration.data : "", declaration.len);
    xdexp_buffer_putc(text, ';');
    xdexp_buffer_putn(text, location.data ? location.data : "", location.len);
    xdexp_buffer_putc(text, '\n');

    xdexp_buffer_free(&name);
    xdexp_buffer_free(&declaration);
    xdexp_buffer_free(&location);
}

static void xdexp_emit_c_enumeration(xdexp_context_t *context, size_t position, xdexp_buffer_t *text, int32_t indent)
{
    const xx_dwarf_die *die = context->dies[position];
    size_t child_count = context->child_counts[position];
    const size_t *children = context->children[position];
    size_t i;
    xdexp_buffer_t tag;
    xdexp_buffer_t location;

    xdexp_buffer_init(&tag);
    xdexp_buffer_init(&location);

    /* _cTagName: keyword + sanitized name */
    {
        const char *keyword = "enum";
        xdexp_buffer_t name;
        xdexp_buffer_init(&name);
        xdexp_c_type_name(context, die, &name);
        xdexp_buffer_puts(&tag, keyword);
        xdexp_buffer_putc(&tag, ' ');
        xdexp_buffer_putn(&tag, name.data ? name.data : "", name.len);
        xdexp_buffer_free(&name);
    }

    xdexp_location_comment(context, die, &location);

    xdexp_buffer_put_indent(text, indent);
    xdexp_buffer_putn(text, tag.data ? tag.data : "", tag.len);
    xdexp_buffer_puts(text, " {");
    xdexp_buffer_putn(text, location.data ? location.data : "", location.len);
    xdexp_buffer_putc(text, '\n');

    for (i = 0; i < child_count; i++) {
        const xx_dwarf_die *child = context->dies[children[i]];
        const xx_dwarf_attribute *value;
        xdexp_buffer_t entry_name;

        if (child->tag != XX_DW_TAG_ENUMERATOR) {
            continue;
        }

        xdexp_buffer_init(&entry_name);
        {
            xdexp_buffer_t raw;
            xdexp_buffer_init(&raw);
            xdexp_die_name(context, child, &raw);
            xdexp_sanitize(raw.data ? raw.data : "", raw.len, &entry_name);
            xdexp_buffer_free(&raw);
        }

        value = xdexp_find_attribute(context->dwarf, child, XX_DW_AT_CONST_VALUE);

        xdexp_buffer_put_indent(text, indent + 1);
        xdexp_buffer_putn(text, entry_name.data ? entry_name.data : "", entry_name.len);
        xdexp_buffer_puts(text, " = ");
        if (value && (value->kind == XX_DWARF_VALUE_SIGNED)) {
            xdexp_buffer_put_i64_dec(text, value->signed_value);
        } else {
            xdexp_buffer_put_u64_dec(text, value ? value->unsigned_value : 0);
        }
        xdexp_buffer_puts(text, ",\n");
        xdexp_buffer_free(&entry_name);
    }

    xdexp_buffer_put_indent(text, indent);
    xdexp_buffer_puts(text, "};\n\n");

    xdexp_buffer_free(&tag);
    xdexp_buffer_free(&location);
}

/* True when the type is used by value but its definition is not available */
static bool xdexp_is_incomplete_value_type(xdexp_context_t *context, int64_t type_offset, int32_t recursion)
{
    size_t position;
    const xx_dwarf_die *die;

    if (recursion > XDEXP_MAX_RECURSION) {
        return false;
    }

    position = xdexp_position_by_offset(context, type_offset);
    if (position == SIZE_MAX) {
        /* The referenced DIE is not in this file: nothing can be said */
        return true;
    }
    die = context->dies[position];

    switch (die->tag) {
        case XX_DW_TAG_CONST_TYPE:
        case XX_DW_TAG_VOLATILE_TYPE:
        case XX_DW_TAG_RESTRICT_TYPE:
        case XX_DW_TAG_ATOMIC_TYPE:
        case XX_DW_TAG_TYPEDEF:
        case XX_DW_TAG_ARRAY_TYPE:
            return xdexp_is_incomplete_value_type(context, xdexp_resolve_type_offset(context, die), recursion + 1);

        case XX_DW_TAG_STRUCTURE_TYPE:
        case XX_DW_TAG_UNION_TYPE:
        case XX_DW_TAG_CLASS_TYPE:
            return xdexp_has_attribute(context->dwarf, die, XX_DW_AT_DECLARATION);

        default:
            return false;
    }
}

static void xdexp_emit_c_variable(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *text, int32_t indent, bool is_member, int64_t fallback_size)
{
    xdexp_buffer_t name;
    xdexp_buffer_t declaration;
    xdexp_buffer_t prefix;
    xdexp_buffer_t suffix;
    xdexp_buffer_t comment;
    int64_t type_offset;

    xdexp_buffer_init(&name);
    xdexp_buffer_init(&declaration);
    xdexp_buffer_init(&prefix);
    xdexp_buffer_init(&suffix);
    xdexp_buffer_init(&comment);

    {
        xdexp_buffer_t raw;
        xdexp_buffer_init(&raw);
        xdexp_die_name(context, die, &raw);
        xdexp_sanitize(raw.data ? raw.data : "", raw.len, &name);
        xdexp_buffer_free(&raw);
    }

    type_offset = xdexp_resolve_type_offset(context, die);

    /* A member whose type is not described in this file would not compile:
     * a byte array of the layout gap keeps the offsets of the members
     * behind it correct. */
    if (is_member && (fallback_size > 0) && xdexp_is_incomplete_value_type(context, type_offset, 0)) {
        xdexp_buffer_t original;
        xdexp_buffer_t original_trimmed;
        size_t start;
        size_t end;

        xdexp_buffer_init(&original);
        xdexp_buffer_init(&original_trimmed);
        xdexp_c_declaration(context, type_offset, "", 0, 0, &original);
        xdexp_trimmed_range(original.data ? original.data : "", original.len, &start, &end);

        xdexp_buffer_put_indent(text, indent);
        xdexp_buffer_puts(text, "unsigned char ");
        xdexp_buffer_putn(text, name.data ? name.data : "", name.len);
        xdexp_buffer_putc(text, '[');
        xdexp_buffer_put_i64_dec(text, fallback_size);
        xdexp_buffer_puts(text, "];  ");
        xdexp_buffer_puts(text, xdexp_comment_begin(context->lang));
        xdexp_buffer_putn(text, (original.data ? original.data : "") + start, end - start);
        xdexp_buffer_puts(text, " is incomplete");
        xdexp_buffer_puts(text, xdexp_comment_end(context->lang));
        xdexp_buffer_putc(text, '\n');

        xdexp_buffer_free(&original);
        xdexp_buffer_free(&original_trimmed);
        goto done;
    }

    xdexp_c_declaration(context, type_offset, name.data ? name.data : "", name.len, 0, &declaration);

    if (is_member) {
        /* A member with a location is an instance field; without one it is static */
        if (!xdexp_has_attribute(context->dwarf, die, XX_DW_AT_DATA_MEMBER_LOCATION) && xdexp_has_attribute(context->dwarf, die, XX_DW_AT_DECLARATION)) {
            xdexp_buffer_puts(&prefix, "static ");
        }

        if (xdexp_has_attribute(context->dwarf, die, XX_DW_AT_BIT_SIZE)) {
            xdexp_buffer_printf(&suffix, " : %llu", xdexp_uint_attribute(context, die, XX_DW_AT_BIT_SIZE, 0));
        }
    } else {
        xdexp_buffer_puts(&prefix, "extern ");
        context->n_variables++;
    }

    if (context->options.bOffsetComments && is_member && xdexp_has_attribute(context->dwarf, die, XX_DW_AT_DATA_MEMBER_LOCATION)) {
        xdexp_buffer_printf(&comment, "  %s+0x", xdexp_comment_begin(context->lang));
        xdexp_buffer_put_u64_hex(&comment, xdexp_uint_attribute(context, die, XX_DW_AT_DATA_MEMBER_LOCATION, 0));
        xdexp_buffer_puts(&comment, xdexp_comment_end(context->lang));
    }

    if (comment.len == 0) {
        xdexp_location_comment(context, die, &comment);
    }

    xdexp_buffer_put_indent(text, indent);
    xdexp_buffer_putn(text, prefix.data ? prefix.data : "", prefix.len);
    xdexp_buffer_putn(text, declaration.data ? declaration.data : "", declaration.len);
    xdexp_buffer_putn(text, suffix.data ? suffix.data : "", suffix.len);
    xdexp_buffer_putc(text, ';');
    xdexp_buffer_putn(text, comment.data ? comment.data : "", comment.len);
    xdexp_buffer_putc(text, '\n');

done:
    xdexp_buffer_free(&name);
    xdexp_buffer_free(&declaration);
    xdexp_buffer_free(&prefix);
    xdexp_buffer_free(&suffix);
    xdexp_buffer_free(&comment);
}

static void xdexp_emit_c_function(xdexp_context_t *context, const xx_dwarf_die *die, xdexp_buffer_t *text, int32_t indent, bool is_member)
{
    const char *raw_name;
    bool is_destructor;
    bool is_constructor = false;
    xdexp_buffer_t name;
    xdexp_buffer_t parameters;
    xdexp_buffer_t prefix;
    xdexp_buffer_t suffix;
    xdexp_buffer_t declaration;
    xdexp_buffer_t location;

    /* Compiler-generated helpers are not part of the interface */
    if (xdexp_has_attribute(context->dwarf, die, XX_DW_AT_ARTIFICIAL)) {
        return;
    }

    raw_name = xdexp_string_attribute(context, die, XX_DW_AT_NAME);
    if ((!raw_name) || (!raw_name[0])) {
        return;
    }

    is_destructor = raw_name[0] == '~';

    xdexp_buffer_init(&name);
    xdexp_buffer_init(&parameters);
    xdexp_buffer_init(&prefix);
    xdexp_buffer_init(&suffix);
    xdexp_buffer_init(&declaration);
    xdexp_buffer_init(&location);

    if (is_destructor) {
        xdexp_buffer_t rest;
        xdexp_buffer_init(&rest);
        xdexp_sanitize_cstr(raw_name + 1, &rest);
        xdexp_buffer_putc(&name, '~');
        xdexp_buffer_putn(&name, rest.data ? rest.data : "", rest.len);
        xdexp_buffer_free(&rest);
    } else {
        xdexp_sanitize_cstr(raw_name, &name);
    }

    xdexp_c_parameters(context, die, &parameters);

    if (is_member) {
        /* A constructor or destructor is named after its class and has no
         * return type. For a template the DIE carries the base name while
         * the class is the instantiation, so both spellings are compared. */
        size_t parent_position = (die->parent_index != XX_DWARF_INDEX_NONE) ? xdexp_position_by_offset(context, (int64_t)context->dies[die->parent_index]->offset) : SIZE_MAX;

        if (parent_position != SIZE_MAX) {
            const xx_dwarf_die *parent = context->dies[parent_position];
            xdexp_buffer_t parent_raw;
            xdexp_buffer_t parent_base;
            xdexp_buffer_t parent_name;
            xdexp_buffer_t plain;
            const char *less_than;
            bool matches_class;

            xdexp_buffer_init(&parent_raw);
            xdexp_buffer_init(&parent_base);
            xdexp_buffer_init(&parent_name);
            xdexp_buffer_init(&plain);

            xdexp_die_name(context, parent, &parent_raw);
            xdexp_c_type_name(context, parent, &parent_name);

            /* sParentRaw.section('<', 0, 0): up to the first '<' */
            less_than = memchr(parent_raw.data ? parent_raw.data : "", '<', parent_raw.len);
            xdexp_buffer_putn(&parent_base, parent_raw.data ? parent_raw.data : "", less_than ? (size_t)(less_than - parent_raw.data) : parent_raw.len);

            if (is_destructor) {
                xdexp_buffer_puts(&plain, raw_name + 1);
            } else {
                xdexp_buffer_puts(&plain, raw_name);
            }

            matches_class = ((plain.len == parent_raw.len) && !memcmp(plain.data ? plain.data : "", parent_raw.data ? parent_raw.data : "", plain.len)) ||
                            ((plain.len == parent_base.len) && !memcmp(plain.data ? plain.data : "", parent_base.data ? parent_base.data : "", plain.len));

            is_constructor = (!is_destructor) && matches_class;
            is_destructor = is_destructor && matches_class;

            if (is_constructor) {
                name.len = 0;
                if (name.data) {
                    name.data[0] = '\0';
                }
                xdexp_buffer_putn(&name, parent_name.data ? parent_name.data : "", parent_name.len);
            } else if (is_destructor) {
                xdexp_buffer_t new_name;
                xdexp_buffer_init(&new_name);
                xdexp_buffer_putc(&new_name, '~');
                xdexp_buffer_putn(&new_name, parent_name.data ? parent_name.data : "", parent_name.len);
                xdexp_buffer_free(&name);
                name = new_name;
            }

            xdexp_buffer_free(&parent_raw);
            xdexp_buffer_free(&parent_base);
            xdexp_buffer_free(&parent_name);
            xdexp_buffer_free(&plain);
        }

        if (xdexp_has_attribute(context->dwarf, die, XX_DW_AT_VIRTUALITY)) {
            xdexp_buffer_puts(&prefix, "virtual ");
        }

        /* Without an implicit this the member is static; some producers
         * omit DW_AT_object_pointer, so an artificial formal parameter
         * counts too */
        if (!is_constructor && !is_destructor) {
            bool has_this = xdexp_has_attribute(context->dwarf, die, XX_DW_AT_OBJECT_POINTER);
            size_t position;
            size_t child_count;
            const size_t *children;
            size_t i;

            if (!has_this) {
                position = xdexp_position_by_offset(context, (int64_t)die->offset);
                child_count = (position != SIZE_MAX) ? context->child_counts[position] : 0;
                children = (position != SIZE_MAX) ? context->children[position] : NULL;

                for (i = 0; i < child_count; i++) {
                    const xx_dwarf_die *child = context->dies[children[i]];
                    if ((child->tag == XX_DW_TAG_FORMAL_PARAMETER) && xdexp_has_attribute(context->dwarf, child, XX_DW_AT_ARTIFICIAL)) {
                        has_this = true;
                        break;
                    }
                }
            }

            if (!has_this) {
                xdexp_buffer_puts(&prefix, "static ");
            }
        }

        if (xdexp_uint_attribute(context, die, XX_DW_AT_VIRTUALITY, 0) == XX_DW_VIRTUALITY_PURE_VIRTUAL) {
            xdexp_buffer_puts(&suffix, " = 0");
        }

        if (is_constructor || is_destructor) {
            xdexp_buffer_putn(&declaration, name.data ? name.data : "", name.len);
            xdexp_buffer_putc(&declaration, '(');
            xdexp_buffer_putn(&declaration, parameters.data ? parameters.data : "", parameters.len);
            xdexp_buffer_putc(&declaration, ')');
        } else {
            xdexp_buffer_t inner;
            xdexp_buffer_init(&inner);
            xdexp_buffer_putn(&inner, name.data ? name.data : "", name.len);
            xdexp_buffer_putc(&inner, '(');
            xdexp_buffer_putn(&inner, parameters.data ? parameters.data : "", parameters.len);
            xdexp_buffer_putc(&inner, ')');
            xdexp_c_declaration(context, xdexp_resolve_type_offset(context, die), inner.data ? inner.data : "", inner.len, 0, &declaration);
            xdexp_buffer_free(&inner);
        }
    } else {
        xdexp_buffer_t inner;
        xdexp_buffer_puts(&prefix, "extern ");
        xdexp_buffer_init(&inner);
        xdexp_buffer_putn(&inner, name.data ? name.data : "", name.len);
        xdexp_buffer_putc(&inner, '(');
        xdexp_buffer_putn(&inner, parameters.data ? parameters.data : "", parameters.len);
        xdexp_buffer_putc(&inner, ')');
        xdexp_c_declaration(context, xdexp_resolve_type_offset(context, die), inner.data ? inner.data : "", inner.len, 0, &declaration);
        xdexp_buffer_free(&inner);
        context->n_functions++;
    }

    xdexp_location_comment(context, die, &location);

    xdexp_buffer_put_indent(text, indent);
    xdexp_buffer_putn(text, prefix.data ? prefix.data : "", prefix.len);
    xdexp_buffer_putn(text, declaration.data ? declaration.data : "", declaration.len);
    xdexp_buffer_putn(text, suffix.data ? suffix.data : "", suffix.len);
    xdexp_buffer_putc(text, ';');
    xdexp_buffer_putn(text, location.data ? location.data : "", location.len);
    xdexp_buffer_putc(text, '\n');

    xdexp_buffer_free(&name);
    xdexp_buffer_free(&parameters);
    xdexp_buffer_free(&prefix);
    xdexp_buffer_free(&suffix);
    xdexp_buffer_free(&declaration);
    xdexp_buffer_free(&location);
}

static void xdexp_emit_c_structure(xdexp_context_t *context, size_t position, xdexp_buffer_t *text, int32_t indent)
{
    const xx_dwarf_die *die = context->dies[position];
    size_t child_count = context->child_counts[position];
    const size_t *children = context->children[position];
    uint64_t byte_size;
    size_t i;
    xdexp_buffer_t tag;
    xdexp_buffer_t inheritance;
    xdexp_buffer_t size_comment;
    xdexp_buffer_t location;

    xdexp_buffer_init(&tag);
    xdexp_buffer_init(&inheritance);
    xdexp_buffer_init(&size_comment);
    xdexp_buffer_init(&location);

    /* _cTagName */
    {
        const char *keyword = NULL;
        xdexp_buffer_t name;
        xdexp_buffer_init(&name);

        if (die->tag == XX_DW_TAG_STRUCTURE_TYPE) {
            keyword = "struct";
        } else if (die->tag == XX_DW_TAG_UNION_TYPE) {
            keyword = "union";
        } else if (die->tag == XX_DW_TAG_ENUMERATION_TYPE) {
            keyword = "enum";
        } else if (die->tag == XX_DW_TAG_CLASS_TYPE) {
            keyword = (context->lang == XX_DWARF_EXPORT_LANG_C) ? "struct" : "class"; /* C has no class keyword */
        }

        xdexp_c_type_name(context, die, &name);
        if (keyword) {
            xdexp_buffer_puts(&tag, keyword);
            xdexp_buffer_putc(&tag, ' ');
        }
        xdexp_buffer_putn(&tag, name.data ? name.data : "", name.len);
        xdexp_buffer_free(&name);
    }

    byte_size = xdexp_uint_attribute(context, die, XX_DW_AT_BYTE_SIZE, 0);

    /* Base classes (omitted entirely for LANG_C, as in the Qt code) */
    if (context->lang != XX_DWARF_EXPORT_LANG_C) {
        bool has_bases = false;

        for (i = 0; i < child_count; i++) {
            const xx_dwarf_die *child = context->dies[children[i]];
            const char *access;
            xdexp_buffer_t base;
            const char *base_text;
            size_t base_length;
            size_t skip = 0;

            if (child->tag != XX_DW_TAG_INHERITANCE) {
                continue;
            }

            access = "public"; /* DW_AT_accessibility defaults to public */
            {
                uint64_t accessibility = xdexp_uint_attribute(context, child, XX_DW_AT_ACCESSIBILITY, XX_DW_ACCESS_PUBLIC);
                if (accessibility == XX_DW_ACCESS_PRIVATE) {
                    access = "private";
                } else if (accessibility == XX_DW_ACCESS_PROTECTED) {
                    access = "protected";
                }
            }

            xdexp_buffer_init(&base);
            xdexp_c_declaration(context, xdexp_resolve_type_offset(context, child), "", 0, 0, &base);
            base_text = base.data ? base.data : "";
            base_length = base.len;

            /* The base name is written without the struct/class keyword:
             * sBase.remove(QRegularExpression("^(struct|class|union)\\s+")) */
            if ((base_length > 7) && !strncmp(base_text, "struct ", 7)) {
                skip = 7;
            } else if ((base_length > 6) && !strncmp(base_text, "class ", 6)) {
                skip = 6;
            } else if ((base_length > 6) && !strncmp(base_text, "union ", 6)) {
                skip = 6;
            }
            base_text += skip;
            base_length -= skip;

            if (has_bases) {
                xdexp_buffer_puts(&inheritance, ", ");
            }
            has_bases = true;

            if (xdexp_has_attribute(context->dwarf, child, XX_DW_AT_VIRTUALITY)) {
                xdexp_buffer_printf(&inheritance, "virtual %s ", access);
            } else {
                xdexp_buffer_printf(&inheritance, "%s ", access);
            }
            xdexp_buffer_putn(&inheritance, base_text, base_length);
            xdexp_buffer_free(&base);
        }
    }

    if (context->options.bOffsetComments && byte_size) {
        xdexp_buffer_printf(&size_comment, "  %ssize 0x", xdexp_comment_begin(context->lang));
        xdexp_buffer_put_u64_hex(&size_comment, byte_size);
        xdexp_buffer_printf(&size_comment, " (%llu)%s", byte_size, xdexp_comment_end(context->lang));
    }

    xdexp_location_comment(context, die, &location);

    if (xdexp_has_attribute(context->dwarf, die, XX_DW_AT_DECLARATION)) {
        /* An incomplete type: the forward declaration block already covers
         * it, unless it is nested deeper than unit scope */
        if (die->depth != 1) {
            xdexp_buffer_put_indent(text, indent);
            xdexp_buffer_putn(text, tag.data ? tag.data : "", tag.len);
            xdexp_buffer_puts(text, ";  ");
            xdexp_buffer_puts(text, xdexp_comment_begin(context->lang));
            xdexp_buffer_puts(text, "incomplete");
            xdexp_buffer_puts(text, xdexp_comment_end(context->lang));
            xdexp_buffer_puts(text, "\n\n");
        }
        goto done;
    }

    xdexp_buffer_put_indent(text, indent);
    xdexp_buffer_putn(text, tag.data ? tag.data : "", tag.len);
    if (inheritance.len) {
        xdexp_buffer_puts(text, " : ");
        xdexp_buffer_putn(text, inheritance.data ? inheritance.data : "", inheritance.len);
    }
    xdexp_buffer_puts(text, " {");
    xdexp_buffer_putn(text, size_comment.data ? size_comment.data : "", size_comment.len);
    xdexp_buffer_putn(text, location.data ? location.data : "", location.len);
    xdexp_buffer_putc(text, '\n');

    for (i = 0; i < child_count; i++) {
        const xx_dwarf_die *child = context->dies[children[i]];

        if (child->tag == XX_DW_TAG_MEMBER) {
            /* The span up to the next member (or to the end of the
             * structure) is the size available to this one */
            int64_t fallback_size = 0;

            if (xdexp_has_attribute(context->dwarf, child, XX_DW_AT_DATA_MEMBER_LOCATION)) {
                int64_t this_offset = (int64_t)xdexp_uint_attribute(context, child, XX_DW_AT_DATA_MEMBER_LOCATION, 0);
                int64_t next_offset = (int64_t)byte_size;
                size_t j;

                for (j = i + 1; j < child_count; j++) {
                    const xx_dwarf_die *next = context->dies[children[j]];
                    if ((next->tag == XX_DW_TAG_MEMBER) && xdexp_has_attribute(context->dwarf, next, XX_DW_AT_DATA_MEMBER_LOCATION)) {
                        next_offset = (int64_t)xdexp_uint_attribute(context, next, XX_DW_AT_DATA_MEMBER_LOCATION, 0);
                        break;
                    }
                }

                if (next_offset > this_offset) {
                    fallback_size = next_offset - this_offset;
                }
            }

            xdexp_emit_c_variable(context, child, text, indent + 1, true, fallback_size);
        } else if ((child->tag == XX_DW_TAG_SUBPROGRAM) && (context->lang != XX_DWARF_EXPORT_LANG_C) && context->options.bFunctions) {
            xdexp_emit_c_function(context, child, text, indent + 1, true);
        }
    }

    xdexp_buffer_put_indent(text, indent);
    xdexp_buffer_puts(text, "};\n\n");

done:
    xdexp_buffer_free(&tag);
    xdexp_buffer_free(&inheritance);
    xdexp_buffer_free(&size_comment);
    xdexp_buffer_free(&location);
}

/* _emitCType: dedup on "<tag>:<sanitized name>", cycle guard, dependencies
 * first, then the definition; every emission counts as a type (including
 * incomplete markers; hoisted typedefs do not pass through here and are
 * not counted). */
static void xdexp_emit_c_type(xdexp_context_t *context, size_t position, xdexp_buffer_t *text, int32_t indent, int32_t recursion)
{
    const xx_dwarf_die *die = context->dies[position];
    xdexp_buffer_t name;
    xdexp_buffer_t key;

    if (recursion > XDEXP_MAX_RECURSION) {
        return;
    }

    xdexp_buffer_init(&name);
    xdexp_buffer_init(&key);

    xdexp_c_type_name(context, die, &name);
    xdexp_type_key(die, name.data ? name.data : "", name.len, &key);

    if (xdexp_set_contains(&context->emitted, key.data ? key.data : "", key.len)) {
        goto done;
    }
    if (xdexp_set_contains(&context->in_progress, key.data ? key.data : "", key.len)) {
        /* A cycle is fine: the forward declarations cover it */
        goto done;
    }

    xdexp_set_insert(&context->in_progress, key.data ? key.data : "", key.len);

    if (die->tag == XX_DW_TAG_TYPEDEF) {
        xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, die), text, indent, recursion, false);
    } else if (die->tag == XX_DW_TAG_ENUMERATION_TYPE) {
        /* Nothing to pull in */
    } else {
        size_t child_count = context->child_counts[position];
        const size_t *children = context->children[position];
        size_t i;

        /* Members held by value must exist before this definition */
        for (i = 0; i < child_count; i++) {
            const xx_dwarf_die *child = context->dies[children[i]];

            if ((child->tag == XX_DW_TAG_MEMBER) || (child->tag == XX_DW_TAG_INHERITANCE)) {
                xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, child), text, indent, recursion, false);
            } else if (child->tag == XX_DW_TAG_SUBPROGRAM) {
                /* Member function signatures name types too */
                xdexp_emit_signature_dependencies(context, child, text, indent);
            }
        }
    }

    xdexp_set_remove(&context->in_progress, key.data ? key.data : "", key.len);
    xdexp_set_insert(&context->emitted, key.data ? key.data : "", key.len);

    if (die->tag == XX_DW_TAG_TYPEDEF) {
        xdexp_emit_c_typedef(context, die, text, indent);
    } else if (die->tag == XX_DW_TAG_ENUMERATION_TYPE) {
        xdexp_emit_c_enumeration(context, position, text, indent);
    } else {
        xdexp_emit_c_structure(context, position, text, indent);
    }

    context->n_types++;

done:
    xdexp_buffer_free(&name);
    xdexp_buffer_free(&key);
}

/* _emitCForwardDeclarations: every struct/union/class at unit scope, then
 * the hoisted tag-typedefs; deduped by full line text / type key. */
static void xdexp_emit_c_forward_declarations(xdexp_context_t *context, xdexp_buffer_t *text)
{
    xdexp_set_t seen;
    xdexp_buffer_t declarations;
    xdexp_buffer_t typedefs;
    size_t i;

    memset(&seen, 0, sizeof(seen));
    xdexp_buffer_init(&declarations);
    xdexp_buffer_init(&typedefs);

    for (i = 0; i < context->die_count; i++) {
        const xx_dwarf_die *die = context->dies[i];
        xdexp_buffer_t line;
        const char *keyword = NULL;

        if ((die->tag != XX_DW_TAG_STRUCTURE_TYPE) && (die->tag != XX_DW_TAG_UNION_TYPE) && (die->tag != XX_DW_TAG_CLASS_TYPE)) {
            continue;
        }
        /* Only types declared at unit scope can be forward declared */
        if (die->depth != 1) {
            continue;
        }

        if (die->tag == XX_DW_TAG_STRUCTURE_TYPE) {
            keyword = "struct";
        } else if (die->tag == XX_DW_TAG_UNION_TYPE) {
            keyword = "union";
        } else if (die->tag == XX_DW_TAG_CLASS_TYPE) {
            keyword = (context->lang == XX_DWARF_EXPORT_LANG_C) ? "struct" : "class";
        }

        xdexp_buffer_init(&line);
        xdexp_buffer_puts(&line, keyword);
        xdexp_buffer_putc(&line, ' ');
        {
            xdexp_buffer_t name;
            xdexp_buffer_init(&name);
            xdexp_c_type_name(context, die, &name);
            xdexp_buffer_putn(&line, name.data ? name.data : "", name.len);
            xdexp_buffer_free(&name);
        }
        xdexp_buffer_putc(&line, ';');

        /* deduped by full line text */
        if (xdexp_set_insert(&seen, line.data ? line.data : "", line.len)) {
            xdexp_buffer_putn(&declarations, line.data ? line.data : "", line.len);
            xdexp_buffer_putc(&declarations, '\n');
        }
        xdexp_buffer_free(&line);
    }

    /* Tag typedefs (typedef struct X Y;) are hoisted next to the forward
     * declarations; the alias key is marked emitted so the main pass does
     * not write it a second time. Not counted in the type total. */
    for (i = 0; i < context->die_count; i++) {
        const xx_dwarf_die *die = context->dies[i];
        size_t target_position;
        const xx_dwarf_die *target;
        xdexp_buffer_t name;
        xdexp_buffer_t key;

        if (die->tag != XX_DW_TAG_TYPEDEF) {
            continue;
        }
        if (die->depth != 1) {
            continue;
        }

        target_position = xdexp_position_by_offset(context, xdexp_resolve_type_offset(context, die));
        if (target_position == SIZE_MAX) {
            continue;
        }
        target = context->dies[target_position];

        /* Only a named aggregate tag can be forward declared */
        if ((target->tag != XX_DW_TAG_STRUCTURE_TYPE) && (target->tag != XX_DW_TAG_UNION_TYPE) && (target->tag != XX_DW_TAG_CLASS_TYPE)) {
            continue;
        }
        if (target->depth != 1) {
            continue;
        }
        if (!xdexp_has_attribute(context->dwarf, target, XX_DW_AT_NAME)) {
            continue;
        }

        xdexp_buffer_init(&name);
        xdexp_buffer_init(&key);
        xdexp_c_type_name(context, die, &name);
        xdexp_type_key(die, name.data ? name.data : "", name.len, &key);

        if (!xdexp_set_contains(&context->emitted, key.data ? key.data : "", key.len)) {
            xdexp_set_insert(&context->emitted, key.data ? key.data : "", key.len);
            xdexp_emit_c_typedef(context, die, &typedefs, 0);
        }

        xdexp_buffer_free(&name);
        xdexp_buffer_free(&key);
    }

    if ((declarations.len == 0) && (typedefs.len == 0)) {
        xdexp_set_free(&seen);
        xdexp_buffer_free(&declarations);
        xdexp_buffer_free(&typedefs);
        return;
    }

    xdexp_buffer_puts(text, xdexp_comment_begin(context->lang));
    xdexp_buffer_puts(text, "Forward declarations");
    xdexp_buffer_puts(text, xdexp_comment_end(context->lang));
    xdexp_buffer_putc(text, '\n');

    xdexp_buffer_putn(text, declarations.data ? declarations.data : "", declarations.len);
    xdexp_buffer_putn(text, typedefs.data ? typedefs.data : "", typedefs.len);
    xdexp_buffer_putc(text, '\n');

    xdexp_set_free(&seen);
    xdexp_buffer_free(&declarations);
    xdexp_buffer_free(&typedefs);
}

/* sScopePath is the "::"-terminated namespace prefix, used to key functions
 * and variables by their fully qualified name (stable across units). */
static void xdexp_emit_c_scope(xdexp_context_t *context, size_t parent_position, const char *scope_path, size_t scope_path_length, xdexp_buffer_t *text, int32_t indent)
{
    size_t child_count;
    const size_t *children;
    size_t i;

    if (indent > XDEXP_MAX_INDENT) {
        return;
    }
    if (parent_position == SIZE_MAX) {
        return;
    }

    child_count = context->child_counts[parent_position];
    children = context->children[parent_position];

    /* Pass one: every type of this scope */
    if (context->options.bTypes) {
        for (i = 0; i < child_count; i++) {
            const xx_dwarf_die *die = context->dies[children[i]];

            if ((die->tag == XX_DW_TAG_STRUCTURE_TYPE) || (die->tag == XX_DW_TAG_UNION_TYPE) || (die->tag == XX_DW_TAG_CLASS_TYPE) ||
                (die->tag == XX_DW_TAG_ENUMERATION_TYPE) || (die->tag == XX_DW_TAG_TYPEDEF)) {
                xdexp_emit_c_type(context, children[i], text, indent, 0);
            }
        }
    }

    /* Pass two: namespaces, functions and variables */
    for (i = 0; i < child_count; i++) {
        const xx_dwarf_die *die = context->dies[children[i]];

        if (die->tag == XX_DW_TAG_NAMESPACE) {
            xdexp_buffer_t raw_name;
            xdexp_buffer_t name;
            xdexp_buffer_t body;
            xdexp_buffer_t new_scope;
            size_t start;
            size_t end;

            xdexp_buffer_init(&raw_name);
            xdexp_buffer_init(&name);
            xdexp_buffer_init(&body);
            xdexp_buffer_init(&new_scope);

            xdexp_die_name(context, die, &raw_name);
            xdexp_sanitize(raw_name.data ? raw_name.data : "", raw_name.len, &name);

            /* Rendered to the side first: a namespace whose members were
             * all emitted by an earlier unit would otherwise leave an
             * empty block */
            xdexp_buffer_putn(&new_scope, scope_path, scope_path_length);
            xdexp_buffer_putn(&new_scope, name.data ? name.data : "", name.len);
            xdexp_buffer_puts(&new_scope, "::");

            xdexp_emit_c_scope(context, children[i], new_scope.data ? new_scope.data : "", new_scope.len, &body, indent + 1);

            /* QString::trimmed() != "" */
            xdexp_trimmed_range(body.data ? body.data : "", body.len, &start, &end);
            if (end > start) {
                xdexp_buffer_put_indent(text, indent);
                xdexp_buffer_puts(text, "namespace ");
                xdexp_buffer_putn(text, name.data ? name.data : "", name.len);
                xdexp_buffer_puts(text, " {\n");
                xdexp_buffer_putn(text, body.data ? body.data : "", body.len);
                xdexp_buffer_put_indent(text, indent);
                xdexp_buffer_puts(text, "}  ");
                xdexp_buffer_puts(text, xdexp_comment_begin(context->lang));
                xdexp_buffer_puts(text, "namespace ");
                xdexp_buffer_putn(text, name.data ? name.data : "", name.len);
                xdexp_buffer_puts(text, xdexp_comment_end(context->lang));
                xdexp_buffer_puts(text, "\n\n");
            }

            xdexp_buffer_free(&raw_name);
            xdexp_buffer_free(&name);
            xdexp_buffer_free(&body);
            xdexp_buffer_free(&new_scope);
        } else if (die->tag == XX_DW_TAG_SUBPROGRAM) {
            if (context->options.bFunctions) {
                const char *raw_name = xdexp_string_attribute(context, die, XX_DW_AT_NAME);
                xdexp_buffer_t key;
                xdexp_buffer_t parameters;

                xdexp_buffer_init(&key);
                xdexp_buffer_init(&parameters);

                /* C keys by name alone (no overloading); C++ folds the
                 * parameter list in so overloads stay distinct */
                xdexp_buffer_puts(&key, "fn:");
                xdexp_buffer_putn(&key, scope_path, scope_path_length);
                if (raw_name) {
                    xdexp_buffer_puts(&key, raw_name);
                }
                if (context->lang != XX_DWARF_EXPORT_LANG_C) {
                    xdexp_c_parameters(context, die, &parameters);
                    xdexp_buffer_putc(&key, '(');
                    xdexp_buffer_putn(&key, parameters.data ? parameters.data : "", parameters.len);
                    xdexp_buffer_putc(&key, ')');
                }

                if (raw_name && raw_name[0] && !xdexp_set_contains(&context->emitted, key.data ? key.data : "", key.len)) {
                    xdexp_set_insert(&context->emitted, key.data ? key.data : "", key.len);
                    xdexp_emit_signature_dependencies(context, die, text, indent);
                    xdexp_emit_c_function(context, die, text, indent, false);
                }

                xdexp_buffer_free(&key);
                xdexp_buffer_free(&parameters);
            }
        } else if (die->tag == XX_DW_TAG_VARIABLE) {
            if (context->options.bVariables && xdexp_has_attribute(context->dwarf, die, XX_DW_AT_EXTERNAL)) {
                const char *raw_name = xdexp_string_attribute(context, die, XX_DW_AT_NAME);
                xdexp_buffer_t key;

                xdexp_buffer_init(&key);
                xdexp_buffer_puts(&key, "var:");
                xdexp_buffer_putn(&key, scope_path, scope_path_length);
                if (raw_name) {
                    xdexp_buffer_puts(&key, raw_name);
                }

                if (raw_name && raw_name[0] && !xdexp_set_contains(&context->emitted, key.data ? key.data : "", key.len)) {
                    xdexp_set_insert(&context->emitted, key.data ? key.data : "", key.len);
                    xdexp_emit_dependency(context, xdexp_resolve_type_offset(context, die), text, indent, 0, true);
                    xdexp_emit_c_variable(context, die, text, indent, false, 0);
                }

                xdexp_buffer_free(&key);
            }
        }
    }
}

static void xdexp_emit_c_like(xdexp_context_t *context, xdexp_buffer_t *text)
{
    size_t i;

    if (context->options.bTypes) {
        xdexp_emit_c_forward_declarations(context, text);
    }

    for (i = 0; i < context->root_count; i++) {
        xdexp_emit_c_scope(context, context->roots[i], "", 0, text, 0);
    }
}

/* ------------------------------------------------------------------ */
/* Foreign emission (Rust, Go, Pascal)                                 */
/* ------------------------------------------------------------------ */

/* _arrayCount: the first subrange dimension (-1 when unknown) */
static int64_t xdexp_array_count(xdexp_context_t *context, size_t position)
{
    size_t child_count = context->child_counts[position];
    const size_t *children = context->children[position];
    size_t i;

    for (i = 0; i < child_count; i++) {
        const xx_dwarf_die *child = context->dies[children[i]];

        if ((child->tag != XX_DW_TAG_SUBRANGE_TYPE) && (child->tag != XX_DW_TAG_GENERIC_SUBRANGE)) {
            continue;
        }

        if (xdexp_has_attribute(context->dwarf, child, XX_DW_AT_COUNT)) {
            return (int64_t)xdexp_uint_attribute(context, child, XX_DW_AT_COUNT, 0);
        }
        if (xdexp_has_attribute(context->dwarf, child, XX_DW_AT_UPPER_BOUND)) {
            return (int64_t)(xdexp_uint_attribute(context, child, XX_DW_AT_UPPER_BOUND, 0) + 1U);
        }
        return -1;
    }

    return -1;
}

/* _foreignBaseType needs formatted results for Rust i%/u%; handled by the
 * caller through this expanded helper writing into a buffer. Returns false
 * when the caller must fall back to the sanitized DIE name. */
static bool xdexp_foreign_base_type_ex(xdexp_context_t *context, uint64_t encoding, uint64_t byte_size, xdexp_buffer_t *result)
{
    xx_dwarf_export_lang_t lang = context->lang;
    bool is_signed = (encoding == XX_DW_ATE_SIGNED) || (encoding == XX_DW_ATE_SIGNED_CHAR);
    bool is_unsigned = (encoding == XX_DW_ATE_UNSIGNED) || (encoding == XX_DW_ATE_UNSIGNED_CHAR);

    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }

    if (lang == XX_DWARF_EXPORT_LANG_RUST) {
        if (encoding == XX_DW_ATE_BOOLEAN) {
            xdexp_buffer_puts(result, "bool");
            return true;
        }
        if (encoding == XX_DW_ATE_FLOAT) {
            xdexp_buffer_puts(result, (byte_size == 4) ? "f32" : "f64");
            return true;
        }
        if (is_signed) {
            xdexp_buffer_printf(result, "i%llu", byte_size * 8U);
            return true;
        }
        if (is_unsigned) {
            xdexp_buffer_printf(result, "u%llu", byte_size * 8U);
            return true;
        }
        if (byte_size) {
            xdexp_buffer_printf(result, "[u8; %llu]", byte_size);
            return true;
        }
        xdexp_buffer_puts(result, "()");
        return true;
    }

    if (lang == XX_DWARF_EXPORT_LANG_GO) {
        if (encoding == XX_DW_ATE_BOOLEAN) {
            xdexp_buffer_puts(result, "bool");
            return true;
        }
        if (encoding == XX_DW_ATE_FLOAT) {
            xdexp_buffer_puts(result, (byte_size == 4) ? "float32" : "float64");
            return true;
        }
        if (is_signed) {
            xdexp_buffer_printf(result, "int%llu", byte_size * 8U);
            return true;
        }
        if (is_unsigned) {
            xdexp_buffer_printf(result, "uint%llu", byte_size * 8U);
            return true;
        }
        if (byte_size) {
            xdexp_buffer_printf(result, "[%llu]byte", byte_size);
            return true;
        }
        xdexp_buffer_puts(result, "struct{}");
        return true;
    }

    if (lang == XX_DWARF_EXPORT_LANG_PASCAL) {
        if (encoding == XX_DW_ATE_BOOLEAN) {
            xdexp_buffer_puts(result, "Boolean");
            return true;
        }
        if (encoding == XX_DW_ATE_FLOAT) {
            xdexp_buffer_puts(result, (byte_size == 4) ? "Single" : "Double");
            return true;
        }
        if (is_signed) {
            if (byte_size == 1) {
                xdexp_buffer_puts(result, "ShortInt");
                return true;
            }
            if (byte_size == 2) {
                xdexp_buffer_puts(result, "SmallInt");
                return true;
            }
            if (byte_size == 4) {
                xdexp_buffer_puts(result, "LongInt");
                return true;
            }
            if (byte_size == 8) {
                xdexp_buffer_puts(result, "Int64");
                return true;
            }
        }
        if (is_unsigned) {
            if (byte_size == 1) {
                xdexp_buffer_puts(result, "Byte");
                return true;
            }
            if (byte_size == 2) {
                xdexp_buffer_puts(result, "Word");
                return true;
            }
            if (byte_size == 4) {
                xdexp_buffer_puts(result, "LongWord");
                return true;
            }
            if (byte_size == 8) {
                xdexp_buffer_puts(result, "UInt64");
                return true;
            }
        }
        xdexp_buffer_puts(result, "Pointer");
        return true;
    }

    return false;
}

static void xdexp_foreign_type_name(xdexp_context_t *context, int64_t type_offset, int32_t recursion, xdexp_buffer_t *result)
{
    size_t position;
    const xx_dwarf_die *die;
    xdexp_buffer_t name;

    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }

    if (recursion > XDEXP_MAX_RECURSION) {
        xdexp_buffer_puts(result, "/* recursion */");
        return;
    }

    position = xdexp_position_by_offset(context, type_offset);
    if (position == SIZE_MAX) {
        if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
            xdexp_buffer_puts(result, "core::ffi::c_void");
        } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
            xdexp_buffer_puts(result, "struct{}");
        } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
            xdexp_buffer_puts(result, "Pointer");
        } else {
            xdexp_buffer_puts(result, "void");
        }
        return;
    }
    die = context->dies[position];
    xdexp_buffer_init(&name);

    switch (die->tag) {
        case XX_DW_TAG_BASE_TYPE: {
            uint64_t encoding = xdexp_uint_attribute(context, die, XX_DW_AT_ENCODING, 0);
            uint64_t byte_size = xdexp_uint_attribute(context, die, XX_DW_AT_BYTE_SIZE, 0);

            if (xdexp_foreign_base_type_ex(context, encoding, byte_size, result)) {
                break;
            }
            xdexp_die_name(context, die, &name);
            xdexp_sanitize(name.data ? name.data : "", name.len, result);
            break;
        }

        case XX_DW_TAG_TYPEDEF:
        case XX_DW_TAG_STRUCTURE_TYPE:
        case XX_DW_TAG_UNION_TYPE:
        case XX_DW_TAG_CLASS_TYPE:
        case XX_DW_TAG_ENUMERATION_TYPE:
            xdexp_die_name(context, die, &name);
            xdexp_sanitize(name.data ? name.data : "", name.len, result);
            break;

        case XX_DW_TAG_CONST_TYPE:
        case XX_DW_TAG_VOLATILE_TYPE:
        case XX_DW_TAG_RESTRICT_TYPE:
        case XX_DW_TAG_ATOMIC_TYPE:
            xdexp_foreign_type_name(context, xdexp_resolve_type_offset(context, die), recursion + 1, result);
            break;

        case XX_DW_TAG_POINTER_TYPE:
        case XX_DW_TAG_REFERENCE_TYPE:
        case XX_DW_TAG_RVALUE_REFERENCE_TYPE: {
            xdexp_buffer_t inner;
            xdexp_buffer_init(&inner);
            xdexp_foreign_type_name(context, xdexp_resolve_type_offset(context, die), recursion + 1, &inner);

            if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
                xdexp_buffer_printf(result, "*mut %s", inner.data ? inner.data : "");
            } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
                xdexp_buffer_printf(result, "*%s", inner.data ? inner.data : "");
            } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
                xdexp_buffer_printf(result, "^%s", inner.data ? inner.data : "");
            } else {
                xdexp_buffer_printf(result, "%s *", inner.data ? inner.data : "");
            }
            xdexp_buffer_free(&inner);
            break;
        }

        case XX_DW_TAG_ARRAY_TYPE: {
            xdexp_buffer_t inner;
            int64_t count;
            int64_t clamped;

            xdexp_buffer_init(&inner);
            xdexp_foreign_type_name(context, xdexp_resolve_type_offset(context, die), recursion + 1, &inner);
            count = xdexp_array_count(context, position);
            clamped = (count < 0) ? 0 : count;

            if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
                xdexp_buffer_printf(result, "[%s; %llu]", inner.data ? inner.data : "", (uint64_t)clamped);
            } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
                xdexp_buffer_printf(result, "[%llu]%s", (uint64_t)clamped, inner.data ? inner.data : "");
            } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
                int64_t top = (count < 1) ? 0 : (count - 1);
                xdexp_buffer_printf(result, "array[0..%llu] of %s", (uint64_t)top, inner.data ? inner.data : "");
            } else {
                xdexp_buffer_printf(result, "%s[%llu]", inner.data ? inner.data : "", (uint64_t)clamped);
            }
            xdexp_buffer_free(&inner);
            break;
        }

        case XX_DW_TAG_SUBROUTINE_TYPE:
            if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
                xdexp_buffer_puts(result, "Option<unsafe extern \"C\" fn()>");
            } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
                xdexp_buffer_puts(result, "uintptr");
            } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
                xdexp_buffer_puts(result, "Pointer");
            } else {
                xdexp_buffer_puts(result, "void *");
            }
            break;

        default:
            xdexp_die_name(context, die, &name);
            xdexp_sanitize(name.data ? name.data : "", name.len, result);
            break;
    }

    xdexp_buffer_free(&name);
}

/* An aggregate/typedef/enum is the only thing _emitForeignType emits a
 * definition for */
static bool xdexp_is_emittable_foreign_type(const xx_dwarf_die *die)
{
    return (die->tag == XX_DW_TAG_STRUCTURE_TYPE) || (die->tag == XX_DW_TAG_UNION_TYPE) || (die->tag == XX_DW_TAG_CLASS_TYPE) ||
           (die->tag == XX_DW_TAG_ENUMERATION_TYPE) || (die->tag == XX_DW_TAG_TYPEDEF);
}

static void xdexp_emit_foreign_type(xdexp_context_t *context, size_t position, xdexp_buffer_t *text, int32_t recursion)
{
    const xx_dwarf_die *die = context->dies[position];
    size_t child_count = context->child_counts[position];
    const size_t *children = context->children[position];
    xdexp_buffer_t name;
    xdexp_buffer_t key;
    size_t i;
    bool is_union;
    uint64_t byte_size;

    if (recursion > XDEXP_MAX_RECURSION) {
        return;
    }

    xdexp_buffer_init(&name);
    xdexp_buffer_init(&key);

    {
        xdexp_buffer_t raw;
        xdexp_buffer_init(&raw);
        xdexp_die_name(context, die, &raw);
        xdexp_sanitize(raw.data ? raw.data : "", raw.len, &name);
        xdexp_buffer_free(&raw);
    }
    xdexp_type_key(die, name.data ? name.data : "", name.len, &key);

    if (xdexp_set_contains(&context->emitted, key.data ? key.data : "", key.len)) {
        goto done;
    }
    if (xdexp_set_contains(&context->in_progress, key.data ? key.data : "", key.len)) {
        goto done;
    }

    xdexp_set_insert(&context->in_progress, key.data ? key.data : "", key.len);

    /* Pascal needs a type to exist before it is named; Rust and Go do not
     * care, but emitting in dependency order reads better everywhere */
    if (die->tag == XX_DW_TAG_TYPEDEF) {
        size_t target_position = xdexp_position_by_offset(context, xdexp_resolve_type_offset(context, die));
        if (target_position != SIZE_MAX) {
            const xx_dwarf_die *target = context->dies[target_position];
            /* Only recurse when the target is itself emittable; a typedef of
             * a base type / pointer / qualifier is rendered inline */
            if (xdexp_is_emittable_foreign_type(target)) {
                xdexp_emit_foreign_type(context, target_position, text, recursion + 1);
            }
        }
    } else {
        for (i = 0; i < child_count; i++) {
            const xx_dwarf_die *child = context->dies[children[i]];
            size_t member_type_position;

            if (child->tag != XX_DW_TAG_MEMBER) {
                continue;
            }
            member_type_position = xdexp_position_by_offset(context, xdexp_resolve_type_offset(context, child));
            /* Only a member held by value forces an ordering */
            if (member_type_position != SIZE_MAX) {
                const xx_dwarf_die *member_type = context->dies[member_type_position];
                if (xdexp_is_emittable_foreign_type(member_type)) {
                    xdexp_emit_foreign_type(context, member_type_position, text, recursion + 1);
                }
            }
        }
    }

    xdexp_set_remove(&context->in_progress, key.data ? key.data : "", key.len);
    xdexp_set_insert(&context->emitted, key.data ? key.data : "", key.len);
    context->n_types++;

    if (die->tag == XX_DW_TAG_TYPEDEF) {
        xdexp_buffer_t target;
        xdexp_buffer_init(&target);
        xdexp_foreign_type_name(context, xdexp_resolve_type_offset(context, die), 0, &target);

        if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
            xdexp_buffer_printf(text, "pub type %s = %s;\n\n", name.data ? name.data : "", target.data ? target.data : "");
        } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
            xdexp_buffer_printf(text, "type %s = %s\n\n", name.data ? name.data : "", target.data ? target.data : "");
        } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
            xdexp_buffer_printf(text, "  %s = %s;\n\n", name.data ? name.data : "", target.data ? target.data : "");
        }

        xdexp_buffer_free(&target);
        goto done;
    }

    if (die->tag == XX_DW_TAG_ENUMERATION_TYPE) {
        xdexp_buffer_t entries;
        xdexp_buffer_init(&entries);

        if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
            xdexp_buffer_printf(text, "#[repr(C)]\n#[derive(Copy, Clone, Debug, PartialEq, Eq)]\npub enum %s {\n", name.data ? name.data : "");
        } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
            xdexp_buffer_printf(text, "type %s int\n\nconst (\n", name.data ? name.data : "");
        } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
            xdexp_buffer_printf(text, "  %s = (\n", name.data ? name.data : "");
        }

        for (i = 0; i < child_count; i++) {
            const xx_dwarf_die *child = context->dies[children[i]];
            const xx_dwarf_attribute *value;
            xdexp_buffer_t entry_name;

            if (child->tag != XX_DW_TAG_ENUMERATOR) {
                continue;
            }

            xdexp_buffer_init(&entry_name);
            {
                xdexp_buffer_t raw;
                xdexp_buffer_init(&raw);
                xdexp_die_name(context, child, &raw);
                xdexp_sanitize(raw.data ? raw.data : "", raw.len, &entry_name);
                xdexp_buffer_free(&raw);
            }

            value = xdexp_find_attribute(context->dwarf, child, XX_DW_AT_CONST_VALUE);

            if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
                xdexp_buffer_printf(&entries, "    %s = ", entry_name.data ? entry_name.data : "");
                if (value && (value->kind == XX_DWARF_VALUE_SIGNED)) {
                    xdexp_buffer_put_i64_dec(&entries, value->signed_value);
                } else {
                    xdexp_buffer_put_u64_dec(&entries, value ? value->unsigned_value : 0);
                }
                xdexp_buffer_putc(&entries, ',');
            } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
                xdexp_buffer_printf(&entries, "\t%s %s = ", entry_name.data ? entry_name.data : "", name.data ? name.data : "");
                if (value && (value->kind == XX_DWARF_VALUE_SIGNED)) {
                    xdexp_buffer_put_i64_dec(&entries, value->signed_value);
                } else {
                    xdexp_buffer_put_u64_dec(&entries, value ? value->unsigned_value : 0);
                }
            } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
                xdexp_buffer_printf(&entries, "    %s = ", entry_name.data ? entry_name.data : "");
                if (value && (value->kind == XX_DWARF_VALUE_SIGNED)) {
                    xdexp_buffer_put_i64_dec(&entries, value->signed_value);
                } else {
                    xdexp_buffer_put_u64_dec(&entries, value ? value->unsigned_value : 0);
                }
            }

            if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
                xdexp_buffer_puts(&entries, ",\n");
            } else {
                xdexp_buffer_putc(&entries, '\n');
            }
            xdexp_buffer_free(&entry_name);
        }

        if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
            /* entries are joined with ",\n" and there is no trailing comma:
             * strip the separator of the last entry and re-add it without */
            if (entries.len >= 2) {
                entries.len -= 2;
            }
            xdexp_buffer_putn(text, entries.data ? entries.data : "", entries.len);
            xdexp_buffer_puts(text, "\n  );\n\n");
        } else {
            if (entries.len >= 1) {
                entries.len -= 1; /* drop the last newline; join handles it */
            }
            xdexp_buffer_putn(text, entries.data ? entries.data : "", entries.len);
            if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
                xdexp_buffer_puts(text, "\n}\n\n");
            } else {
                xdexp_buffer_puts(text, "\n)\n\n");
            }
        }

        xdexp_buffer_free(&entries);
        goto done;
    }

    /* Structures, unions and classes */
    is_union = (die->tag == XX_DW_TAG_UNION_TYPE);
    byte_size = xdexp_uint_attribute(context, die, XX_DW_AT_BYTE_SIZE, 0);

    if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
        xdexp_buffer_printf(text, "#[repr(C)]\n#[derive(Copy, Clone)]\npub %s %s {", is_union ? "union" : "struct", name.data ? name.data : "");
        xdexp_buffer_printf(text, "  // size %llu\n", byte_size);
    } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
        xdexp_buffer_printf(text, "type %s struct { // size %llu%s\n", name.data ? name.data : "", byte_size, is_union ? ", union in the original" : "");
    } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
        xdexp_buffer_printf(text, "  %s = %s { size %llu }\n", name.data ? name.data : "", is_union ? "record case Integer of" : "record", byte_size);
    }

    for (i = 0; i < child_count; i++) {
        const xx_dwarf_die *child = context->dies[children[i]];
        xdexp_buffer_t member;
        xdexp_buffer_t member_type;
        uint64_t member_offset;

        if (child->tag != XX_DW_TAG_MEMBER) {
            continue;
        }

        xdexp_buffer_init(&member);
        xdexp_buffer_init(&member_type);
        {
            xdexp_buffer_t raw;
            xdexp_buffer_init(&raw);
            xdexp_die_name(context, child, &raw);
            xdexp_sanitize(raw.data ? raw.data : "", raw.len, &member);
            xdexp_buffer_free(&raw);
        }
        xdexp_foreign_type_name(context, xdexp_resolve_type_offset(context, child), 0, &member_type);
        /* foreign emit prints the offset unconditionally (--no-offsets
         * is ignored), value 0 when the attribute is absent */
        member_offset = xdexp_uint_attribute(context, child, XX_DW_AT_DATA_MEMBER_LOCATION, 0);

        if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
            xdexp_buffer_printf(text, "    pub %s: %s,  // +0x", member.data ? member.data : "", member_type.data ? member_type.data : "");
            xdexp_buffer_put_u64_hex(text, member_offset);
            xdexp_buffer_putc(text, '\n');
        } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
            xdexp_buffer_printf(text, "\t%s %s // +0x", member.data ? member.data : "", member_type.data ? member_type.data : "");
            xdexp_buffer_put_u64_hex(text, member_offset);
            xdexp_buffer_putc(text, '\n');
        } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
            xdexp_buffer_printf(text, "    %s: %s; { +0x", member.data ? member.data : "", member_type.data ? member_type.data : "");
            xdexp_buffer_put_u64_hex(text, member_offset);
            xdexp_buffer_puts(text, " }\n");
        }

        xdexp_buffer_free(&member);
        xdexp_buffer_free(&member_type);
    }

    if (context->lang == XX_DWARF_EXPORT_LANG_RUST) {
        xdexp_buffer_puts(text, "}\n\n");
    } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
        xdexp_buffer_puts(text, "}\n\n");
    } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
        xdexp_buffer_puts(text, "  end;\n\n");
    }

done:
    xdexp_buffer_free(&name);
    xdexp_buffer_free(&key);
}

/* _emitForeign: a single flat pass over all DIEs; no namespaces, functions
 * or variables; --no-offsets is ignored. */
static void xdexp_emit_foreign(xdexp_context_t *context, xdexp_buffer_t *text)
{
    size_t i;

    if (!context->options.bTypes) {
        return;
    }

    if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
        xdexp_buffer_puts(text, "type\n");
    }

    for (i = 0; i < context->die_count; i++) {
        const xx_dwarf_die *die = context->dies[i];

        if ((die->tag != XX_DW_TAG_STRUCTURE_TYPE) && (die->tag != XX_DW_TAG_UNION_TYPE) && (die->tag != XX_DW_TAG_CLASS_TYPE) &&
            (die->tag != XX_DW_TAG_ENUMERATION_TYPE) && (die->tag != XX_DW_TAG_TYPEDEF)) {
            continue;
        }

        if (xdexp_has_attribute(context->dwarf, die, XX_DW_AT_DECLARATION)) {
            continue;
        }

        xdexp_emit_foreign_type(context, i, text, 0);
    }
}

/* ------------------------------------------------------------------ */
/* Header and footer                                                   */
/* ------------------------------------------------------------------ */

static bool xx_dwarf_export_is_c_like_impl(xx_dwarf_export_lang_t lang)
{
    /* These share C declarator syntax, so one emitter covers them */
    return (lang == XX_DWARF_EXPORT_LANG_C) || (lang == XX_DWARF_EXPORT_LANG_CPP) || (lang == XX_DWARF_EXPORT_LANG_OBJC) || (lang == XX_DWARF_EXPORT_LANG_OBJCPP) ||
           (lang == XX_DWARF_EXPORT_LANG_ASSEMBLER) || (lang == XX_DWARF_EXPORT_LANG_UNKNOWN);
}

/* The header guard of a file: _sanitize(completeBaseName(file)).toUpper()
 * + "_H". The two Latin-1 characters whose uppercase leaves the byte range
 * (micro sign -> U+039C, 0xFF -> U+0178) are encoded as their UTF-8 here;
 * every other byte uppercases inside Latin-1. Writes UTF-8 bytes. */
static void xdexp_guard_from_basename(const char *base_name, xdexp_buffer_t *result)
{
    xdexp_buffer_t sanitized;
    size_t i;

    xdexp_buffer_init(&sanitized);
    xdexp_sanitize_cstr(base_name, &sanitized);

    result->len = 0;
    if (result->data) {
        result->data[0] = '\0';
    }

    for (i = 0; i < sanitized.len; i++) {
        uint8_t c = (uint8_t)sanitized.data[i];
        if (c == 0xb5) {
            xdexp_buffer_putn(result, "\xce\x9c", 2); /* GREEK CAPITAL LETTER MU */
        } else if (c == 0xff) {
            xdexp_buffer_putn(result, "\xc5\xb8", 2); /* LATIN CAPITAL LETTER Y WITH DIAERESIS */
        } else {
            xdexp_buffer_putc(result, (char)xdexp_latin1_to_upper(c));
        }
    }
    xdexp_buffer_puts(result, "_H");
    xdexp_buffer_free(&sanitized);
}

static void xdexp_append_header(xdexp_context_t *context, const char *guard, xdexp_buffer_t *text)
{
    const char *comment = xdexp_comment_begin(context->lang);
    const char *comment_end = xdexp_comment_end(context->lang);

    xdexp_buffer_printf(text, "%sGenerated by XDWARF from the DWARF debug information.%s\n", comment, comment_end);
    xdexp_buffer_printf(text, "%sSource language: %s%s\n", comment, xx_dwarf_export_lang_to_string(context->lang), comment_end);
    xdexp_buffer_printf(text, "%sThe declarations are reconstructed and may need review before use.%s\n", comment, comment_end);

    if (!xx_dwarf_export_is_c_like_impl(context->lang) && (context->lang != XX_DWARF_EXPORT_LANG_RUST) && (context->lang != XX_DWARF_EXPORT_LANG_GO) &&
        (context->lang != XX_DWARF_EXPORT_LANG_PASCAL)) {
        xdexp_buffer_printf(text, "%sNo native emitter for this language: the declarations below use C syntax.%s\n", comment, comment_end);
    }

    xdexp_buffer_putc(text, '\n');

    if (xx_dwarf_export_is_c_like_impl(context->lang)) {
        if (context->options.bIncludeGuard && guard[0]) {
            xdexp_buffer_printf(text, "#ifndef %s\n#define %s\n\n", guard, guard);
        }
        if (context->lang == XX_DWARF_EXPORT_LANG_CPP) {
            xdexp_buffer_puts(text, "#ifdef __cplusplus\nextern \"C++\" {\n#endif\n\n");
        }
    } else if (context->lang == XX_DWARF_EXPORT_LANG_GO) {
        /* package <name> where name = _sanitize(GUARD.toLower()); the guard
         * is never empty in file export, so the "main" fallback is dead */
        if (strlen(guard) == 0) {
            xdexp_buffer_puts(text, "package main\n\n");
        } else {
            xdexp_buffer_t lowered;
            xdexp_buffer_t package;
            size_t i;

            xdexp_buffer_init(&lowered);
            xdexp_buffer_init(&package);
            for (i = 0; guard[i]; i++) {
                uint8_t c = (uint8_t)guard[i];
                if ((c >= 'A') && (c <= 'Z')) {
                    c = (uint8_t)(c - 'A' + 'a');
                }
                xdexp_buffer_putc(&lowered, (char)c);
            }
            xdexp_sanitize(lowered.data ? lowered.data : "", lowered.len, &package);
            xdexp_buffer_printf(text, "package %s\n\n", package.data ? package.data : "");
            xdexp_buffer_free(&lowered);
            xdexp_buffer_free(&package);
        }
    } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
        xdexp_buffer_t unit;
        xdexp_buffer_init(&unit);
        xdexp_sanitize_cstr(guard, &unit);
        xdexp_buffer_printf(text, "unit %s;\n\ninterface\n\n", unit.data ? unit.data : "");
        xdexp_buffer_free(&unit);
    }
}

static void xdexp_append_footer(xdexp_context_t *context, const char *guard, xdexp_buffer_t *text)
{
    if (xx_dwarf_export_is_c_like_impl(context->lang)) {
        if (context->lang == XX_DWARF_EXPORT_LANG_CPP) {
            xdexp_buffer_puts(text, "\n#ifdef __cplusplus\n}\n#endif\n");
        }
        if (context->options.bIncludeGuard && guard[0]) {
            xdexp_buffer_printf(text, "\n#endif  %s%s%s\n", xdexp_comment_begin(context->lang), guard, xdexp_comment_end(context->lang));
        }
    } else if (context->lang == XX_DWARF_EXPORT_LANG_PASCAL) {
        xdexp_buffer_puts(text, "\nimplementation\n\nend.\n");
    }
}

/* ------------------------------------------------------------------ */
/* Context build (_buildContext)                                       */
/* ------------------------------------------------------------------ */

static void xdexp_context_free(xdexp_context_t *context)
{
    size_t i;

    free(context->dies);
    free(context->die_offsets);
    free(context->roots);
    if (context->children) {
        for (i = 0; i < context->die_count; i++) {
            free(context->children[i]);
        }
        free(context->children);
    }
    free(context->child_counts);
    free(context->signatures);
    free(context->signature_offsets);
    xdexp_set_free(&context->emitted);
    xdexp_set_free(&context->in_progress);
    memset(context, 0, sizeof(*context));
}

/* The DW_LANG_* value of a unit's root DIE (0 when absent). */
static uint64_t xdexp_unit_language(xdexp_context_t *context, const xx_dwarf_unit *unit)
{
    const xx_dwarf_die *root;

    if (unit->die_count == 0) {
        return 0;
    }
    root = xx_dwarf_get_die(context->dwarf, unit->die_index);
    if (!root) {
        return 0;
    }
    return xdexp_uint_attribute(context, root, XX_DW_AT_LANGUAGE, 0);
}

/* The type_offset field of a type unit header. Default mode: the reader's
 * unit->type_offset (relocations applied). bQtCompat mode: the value as
 * stored, re-read from the section bytes the way the pre-fix Qt reader read
 * it. */
static uint64_t xdexp_raw_type_offset(xdexp_context_t *context, const xx_dwarf_unit *unit)
{
    uint64_t position = unit->offset;
    unsigned width = (unsigned)unit->offset_size;

    if (!context->options.bQtCompat) {
        return unit->type_offset;
    }
    if ((unit->section == XX_DWARF_SECTION_INFO) && (unit->version >= 5) && (unit->unit_type != 2) && (unit->unit_type != 3)) {
        /* not a type unit */
        return unit->type_offset;
    }
    position += (width == 8) ? 12 : 4; /* initial length */
    position += 2;                     /* version */
    if (unit->section == XX_DWARF_SECTION_TYPES) {
        /* DWARF 4 type unit: abbrev_offset, address_size, signature */
        position += width + 1 + 8;
    } else {
        /* DWARF 5 type unit: unit_type, address_size, abbrev_offset, signature */
        position += 1 + 1 + width + 8;
    }
    if (!context->info_data || (position > context->info_size) || (width > context->info_size - position)) {
        return unit->type_offset;
    }
    return xdexp_raw_uint(context->info_data + position, width, 0, width, context->big_endian);
}

/* True when the unit is a type unit (DW_UT_type/split in .debug_info or a
 * DWARF 4 unit in .debug_types; the exporter only registers signatures of
 * selected .debug_info units). */
static bool xdexp_unit_is_info(const xx_dwarf_unit *unit)
{
    return unit->section == XX_DWARF_SECTION_INFO;
}

static bool xdexp_build_context(xdexp_context_t *context, const xx_dwarf *dwarf, xx_dwarf_export_lang_t lang, const xx_dwarf_export_options_t *options)
{
    uint64_t unit_count;
    uint64_t unit_index;
    uint64_t total_dies;
    size_t *selected_map; /* unit index -> 1 when selected, else 0 */
    size_t i;

    memset(context, 0, sizeof(*context));
    context->lang = lang;
    context->options = *options;
    context->dwarf = dwarf;

    if (!dwarf) {
        return false;
    }

    /* Section caches for the raw (unrelocated) value re-reads; only the
     * bQtCompat mode re-reads attribute values from the section bytes. */
    if (options->bQtCompat) {
        context->info_data = xx_dwarf_get_section_data(dwarf, XX_DWARF_SECTION_INFO, &context->info_size);
        context->str_data = xx_dwarf_get_section_data(dwarf, XX_DWARF_SECTION_STR, &context->str_size);
        context->strx_data = xx_dwarf_get_section_data(dwarf, XX_DWARF_SECTION_STR_OFFSETS, &context->strx_size);
        context->linestr_data = xx_dwarf_get_section_data(dwarf, XX_DWARF_SECTION_LINE_STR, &context->linestr_size);
        context->big_endian = xdexp_sniff_big_endian(dwarf);
    }

    unit_count = xx_dwarf_get_number_of_units(dwarf);

    /* The units of this language, in unit order. A type unit is reached
     * through its signature, not through an offset. */
    selected_map = (size_t *)calloc((size_t)unit_count ? (size_t)unit_count : 1, sizeof(size_t));
    if (!selected_map) {
        context->oom = true;
        return false;
    }

    for (unit_index = 0; unit_index < unit_count; unit_index++) {
        const xx_dwarf_unit *unit = xx_dwarf_get_unit(dwarf, unit_index);
        xx_dwarf_export_lang_t unit_lang;

        if (!xdexp_unit_is_info(unit)) {
            continue;
        }
        unit_lang = xx_dwarf_export_dwarf_language_to_lang(xdexp_unit_language(context, unit));

        if ((options->langForced != XX_DWARF_EXPORT_LANG_UNKNOWN) || (unit_lang == lang)) {
            selected_map[unit_index] = 1;

            if (unit->type_signature) {
                uint64_t *new_signatures = (uint64_t *)realloc(context->signatures, (context->signature_count + 1) * sizeof(uint64_t));
                uint64_t *new_offsets;
                if (!new_signatures) {
                    context->oom = true;
                    free(selected_map);
                    return false;
                }
                context->signatures = new_signatures;
                new_offsets = (uint64_t *)realloc(context->signature_offsets, (context->signature_count + 1) * sizeof(uint64_t));
                if (!new_offsets) {
                    context->oom = true;
                    free(selected_map);
                    return false;
                }
                context->signature_offsets = new_offsets;
                context->signatures[context->signature_count] = unit->type_signature;
                context->signature_offsets[context->signature_count] = unit->offset + xdexp_raw_type_offset(context, unit);
                context->signature_count++;
            }
        }
    }

    /* One flat pass over every DIE: the .debug_types units repeat offsets of
     * .debug_info, so only INFO-section DIEs of the selected units are kept. */
    total_dies = xx_dwarf_get_number_of_dies(dwarf);
    if (total_dies > 0) {
        context->dies = (const xx_dwarf_die **)malloc((size_t)total_dies * sizeof(xx_dwarf_die *));
        context->die_offsets = (uint64_t *)malloc((size_t)total_dies * sizeof(uint64_t));
        context->children = (size_t **)calloc((size_t)total_dies, sizeof(size_t *));
        context->child_counts = (size_t *)calloc((size_t)total_dies, sizeof(size_t));
        if ((!context->dies) || (!context->die_offsets) || (!context->children) || (!context->child_counts)) {
            context->oom = true;
            free(selected_map);
            return false;
        }
    }

    for (i = 0; i < total_dies; i++) {
        const xx_dwarf_die *die = xx_dwarf_get_die(dwarf, i);

        if (die->section != XX_DWARF_SECTION_INFO) {
            continue;
        }
        if (!selected_map[die->unit_index]) {
            continue;
        }

        context->dies[context->die_count] = die;
        context->die_offsets[context->die_count] = die->offset;
        context->die_count++;
    }

    free(selected_map);
    selected_map = NULL;

    if (context->die_count == 0) {
        return false;
    }

    /* Roots and child lists (positions into context->dies, stream order). */
    context->roots = (size_t *)malloc(context->die_count * sizeof(size_t));
    if (!context->roots) {
        context->oom = true;
        return false;
    }

    for (i = 0; i < context->die_count; i++) {
        const xx_dwarf_die *die = context->dies[i];

        if (die->depth == 0) {
            context->roots[context->root_count++] = i;
        } else if (die->parent_index != XX_DWARF_INDEX_NONE) {
            /* map the global parent index to a context position through its
             * section offset; the parent of a kept DIE is always kept */
            const xx_dwarf_die *global_parent = xx_dwarf_get_die(dwarf, die->parent_index);
            size_t parent_position = global_parent ? xdexp_position_by_offset(context, (int64_t)global_parent->offset) : SIZE_MAX;

            if (parent_position != SIZE_MAX) {
                size_t count = context->child_counts[parent_position];
                size_t *new_children = (size_t *)realloc(context->children[parent_position], (count + 1) * sizeof(size_t));
                if (!new_children) {
                    context->oom = true;
                    return false;
                }
                context->children[parent_position] = new_children;
                context->children[parent_position][count] = i;
                context->child_counts[parent_position] = count + 1;
            }
        }
    }

    return true;
}

/* ------------------------------------------------------------------ */
/* Path helpers (QFileInfo equivalents)                                */
/* ------------------------------------------------------------------ */

/* QFileInfo::absolutePath on Windows: an absolute path with '/' separators;
 * "." and ".." are cleaned. Returns a malloc'ed string. */
static char *xdexp_absolute_path(const char *path)
{
    char *combined;
    char *result;
    char **components;
    size_t count = 0;
    size_t capacity = 16;
    size_t length;
    char *cursor;
    bool is_absolute = false;
    size_t prefix = 0;
    char *cwd = NULL;

    if (!path) {
        path = "";
    }

#ifdef _WIN32
    is_absolute = (((path[0] >= 'A') && (path[0] <= 'Z')) || ((path[0] >= 'a') && (path[0] <= 'z'))) && (path[1] == ':');
    if ((path[0] == '/') || (path[0] == '\\')) {
        is_absolute = true;
    }
#else
    is_absolute = path[0] == '/';
#endif

    if (is_absolute) {
        combined = (char *)malloc(strlen(path) + 1);
        if (combined) {
            strcpy(combined, path);
        }
    } else {
        char buffer[4096];
        if (GETCWD(buffer, sizeof(buffer))) {
            cwd = buffer;
        }
        combined = (char *)malloc(strlen(path) + (cwd ? strlen(cwd) : 0) + 2);
        if (combined) {
            if (cwd) {
                strcpy(combined, cwd);
                strcat(combined, "/");
            } else {
                combined[0] = '\0';
            }
            strcat(combined, path);
        }
    }
    if (!combined) {
        return NULL;
    }

    /* split into components on '/' and '\\' */
    components = (char **)malloc(capacity * sizeof(char *));
    if (!components) {
        free(combined);
        return NULL;
    }

#ifdef _WIN32
    if (isalpha((unsigned char)combined[0]) && (combined[1] == ':')) {
        prefix = 2; /* keep the drive letter as the root */
    }
#endif

    length = strlen(combined);
    cursor = combined + prefix;
    while (*cursor) {
        char *start = cursor;
        while (*cursor && (*cursor != '/') && (*cursor != '\\')) {
            cursor++;
        }
        if (count == capacity) {
            char **grown;
            capacity *= 2;
            grown = (char **)realloc(components, capacity * sizeof(char *));
            if (!grown) {
                free(components);
                free(combined);
                return NULL;
            }
            components = grown;
        }
        components[count++] = start;
        if (*cursor) {
            *cursor = '\0';
            cursor++;
        }
    }

    /* resolve "." and ".." in place over a second index array */
    {
        size_t *kept = (size_t *)malloc((count + 1) * sizeof(size_t));
        size_t kept_count = 0;
        size_t index;

        if (!kept) {
            free(components);
            free(combined);
            return NULL;
        }
        for (index = 0; index < count; index++) {
            const char *component = components[index];
            if ((strcmp(component, ".") == 0) || (component[0] == '\0')) {
                continue;
            }
            if (strcmp(component, "..") == 0) {
                if (kept_count && (strcmp(components[kept[kept_count - 1]], "..") != 0)) {
                    kept_count--;
                } else if (!is_absolute) {
                    kept[kept_count++] = index;
                }
                continue;
            }
            kept[kept_count++] = index;
        }

        {
            size_t total = prefix + 1; /* root separator */
            size_t result_pos;
            for (index = 0; index < kept_count; index++) {
                total += strlen(components[kept[index]]) + 1;
            }
            result = (char *)malloc(total + 1);
            if (!result) {
                free(kept);
                free(components);
                free(combined);
                return NULL;
            }
            result_pos = 0;
            if (prefix) {
                result[0] = combined[0];
                result[1] = ':';
                result_pos = 2;
            }
            result[result_pos++] = '/';
            for (index = 0; index < kept_count; index++) {
                size_t component_length = strlen(components[kept[index]]);
                memcpy(result + result_pos, components[kept[index]], component_length);
                result_pos += component_length;
                if (index + 1 < kept_count) {
                    result[result_pos++] = '/';
                }
            }
            result[result_pos] = '\0';
        }
        free(kept);
    }

    free(components);
    free(combined);
    return result;
}

/* QFileInfo::fileName: the last component. */
static const char *xdexp_file_name(const char *path)
{
    const char *name = path;
    const char *cursor;

    for (cursor = path; *cursor; cursor++) {
        if ((*cursor == '/') || (*cursor == '\\')) {
            name = cursor + 1;
        }
    }
    return name;
}

/* QFileInfo::absolutePath: the directory part of the absolute path. */
static char *xdexp_directory_of(const char *path)
{
    char *absolute = xdexp_absolute_path(path);
    char *separator;

    if (!absolute) {
        return NULL;
    }
    separator = strrchr(absolute, '/');
    if (separator) {
        if (separator == absolute) {
            separator[1] = '\0'; /* keep the root "/" */
        } else {
            separator[0] = '\0';
        }
    } else {
        /* cannot happen: absolute paths always contain '/' */
        char *fallback = (char *)malloc(2);
        free(absolute);
        if (fallback) {
            strcpy(fallback, ".");
        }
        return fallback;
    }
    return absolute;
}

/* QFileInfo::completeBaseName: everything up to the last '.' of the file
 * name ("a.b.h" -> "a.b"); "" when there is no dot after position 0. */
static char *xdexp_complete_base_name(const char *path)
{
    const char *name = xdexp_file_name(path);
    const char *dot = strrchr(name, '.');
    size_t length = dot ? (size_t)(dot - name) : strlen(name);
    char *result = (char *)malloc(length + 1);

    if (!result) {
        return NULL;
    }
    memcpy(result, name, length);
    result[length] = '\0';
    return result;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void xx_dwarf_export_default_options(xx_dwarf_export_options_t *options)
{
    if (!options) {
        return;
    }
    memset(options, 0, sizeof(*options));
    options->bTypes = true;
    options->bFunctions = true;
    options->bVariables = true;
    options->bOffsetComments = true;
    options->bLocationComments = false;
    options->bIncludeGuard = true;
    options->bAnonymousTypes = true;
    options->bQtCompat = false; /* correct output; true only reproduces the pre-relocation-fix oracle */
    options->langForced = XX_DWARF_EXPORT_LANG_UNKNOWN;
}

xx_dwarf_export_lang_t xx_dwarf_export_dwarf_language_to_lang(uint64_t nDwarfLanguage)
{
    switch (nDwarfLanguage) {
        case 0x0001: /* DW_LANG_C89 */
        case 0x0002: /* DW_LANG_C */
        case 0x000c: /* DW_LANG_C99 */
        case 0x001d: /* DW_LANG_C11 */
        case 0x002c: /* DW_LANG_C17 */
            return XX_DWARF_EXPORT_LANG_C;

        case 0x0004: /* DW_LANG_C_plus_plus */
        case 0x0019: /* DW_LANG_C_plus_plus_03 */
        case 0x001a: /* DW_LANG_C_plus_plus_11 */
        case 0x0021: /* DW_LANG_C_plus_plus_14 */
        case 0x002a: /* DW_LANG_C_plus_plus_17 */
        case 0x002b: /* DW_LANG_C_plus_plus_20 */
            return XX_DWARF_EXPORT_LANG_CPP;

        case 0x0010: /* DW_LANG_ObjC */
            return XX_DWARF_EXPORT_LANG_OBJC;
        case 0x0011: /* DW_LANG_ObjC_plus_plus */
            return XX_DWARF_EXPORT_LANG_OBJCPP;

        case 0x001c: /* DW_LANG_Rust */
            return XX_DWARF_EXPORT_LANG_RUST;
        case 0x0016: /* DW_LANG_Go */
            return XX_DWARF_EXPORT_LANG_GO;
        case 0x0013: /* DW_LANG_D */
            return XX_DWARF_EXPORT_LANG_DLANG;
        case 0x001e: /* DW_LANG_Swift */
            return XX_DWARF_EXPORT_LANG_SWIFT;
        case 0x000b: /* DW_LANG_Java */
            return XX_DWARF_EXPORT_LANG_JAVA;

        case 0x0009: /* DW_LANG_Pascal83 */
        case 0xb000: /* DW_LANG_BORLAND_Delphi */
            return XX_DWARF_EXPORT_LANG_PASCAL;

        case 0x0007: /* DW_LANG_Fortran77 */
        case 0x0008: /* DW_LANG_Fortran90 */
        case 0x000e: /* DW_LANG_Fortran95 */
        case 0x0022: /* DW_LANG_Fortran03 */
        case 0x0023: /* DW_LANG_Fortran08 */
        case 0x002d: /* DW_LANG_Fortran18 */
            return XX_DWARF_EXPORT_LANG_FORTRAN;

        case 0x0003: /* DW_LANG_Ada83 */
        case 0x000d: /* DW_LANG_Ada95 */
        case 0x002e: /* DW_LANG_Ada2005 */
        case 0x002f: /* DW_LANG_Ada2012 */
            return XX_DWARF_EXPORT_LANG_ADA;

        case 0x8001: /* DW_LANG_Mips_Assembler */
        case 0x0031: /* DW_LANG_Assembly */
            return XX_DWARF_EXPORT_LANG_ASSEMBLER;

        default:
            return XX_DWARF_EXPORT_LANG_UNKNOWN;
    }
}

const char *xx_dwarf_export_lang_to_string(xx_dwarf_export_lang_t lang)
{
    switch (lang) {
        case XX_DWARF_EXPORT_LANG_C: return "C";
        case XX_DWARF_EXPORT_LANG_CPP: return "C++";
        case XX_DWARF_EXPORT_LANG_RUST: return "Rust";
        case XX_DWARF_EXPORT_LANG_GO: return "Go";
        case XX_DWARF_EXPORT_LANG_PASCAL: return "Pascal";
        case XX_DWARF_EXPORT_LANG_FORTRAN: return "Fortran";
        case XX_DWARF_EXPORT_LANG_ADA: return "Ada";
        case XX_DWARF_EXPORT_LANG_JAVA: return "Java";
        case XX_DWARF_EXPORT_LANG_DLANG: return "D";
        case XX_DWARF_EXPORT_LANG_SWIFT: return "Swift";
        case XX_DWARF_EXPORT_LANG_OBJC: return "Objective-C";
        case XX_DWARF_EXPORT_LANG_OBJCPP: return "Objective-C++";
        case XX_DWARF_EXPORT_LANG_ASSEMBLER: return "Assembler";
        default: return "Unknown";
    }
}

const char *xx_dwarf_export_lang_to_id(xx_dwarf_export_lang_t lang)
{
    switch (lang) {
        case XX_DWARF_EXPORT_LANG_C: return "c";
        case XX_DWARF_EXPORT_LANG_CPP: return "cpp";
        case XX_DWARF_EXPORT_LANG_RUST: return "rust";
        case XX_DWARF_EXPORT_LANG_GO: return "go";
        case XX_DWARF_EXPORT_LANG_PASCAL: return "pascal";
        case XX_DWARF_EXPORT_LANG_FORTRAN: return "fortran";
        case XX_DWARF_EXPORT_LANG_ADA: return "ada";
        case XX_DWARF_EXPORT_LANG_JAVA: return "java";
        case XX_DWARF_EXPORT_LANG_DLANG: return "d";
        case XX_DWARF_EXPORT_LANG_SWIFT: return "swift";
        case XX_DWARF_EXPORT_LANG_OBJC: return "objc";
        case XX_DWARF_EXPORT_LANG_OBJCPP: return "objcpp";
        case XX_DWARF_EXPORT_LANG_ASSEMBLER: return "asm";
        default: return "unknown";
    }
}

const char *xx_dwarf_export_lang_to_extension(xx_dwarf_export_lang_t lang)
{
    switch (lang) {
        case XX_DWARF_EXPORT_LANG_C: return ".h";
        case XX_DWARF_EXPORT_LANG_CPP: return ".h";
        case XX_DWARF_EXPORT_LANG_OBJC: return ".h";
        case XX_DWARF_EXPORT_LANG_OBJCPP: return ".h";
        case XX_DWARF_EXPORT_LANG_RUST: return ".rs";
        case XX_DWARF_EXPORT_LANG_GO: return ".go";
        case XX_DWARF_EXPORT_LANG_PASCAL: return ".pas";
        case XX_DWARF_EXPORT_LANG_FORTRAN: return ".f90";
        case XX_DWARF_EXPORT_LANG_ADA: return ".ads";
        case XX_DWARF_EXPORT_LANG_JAVA: return ".java";
        case XX_DWARF_EXPORT_LANG_DLANG: return ".di";
        case XX_DWARF_EXPORT_LANG_SWIFT: return ".swift";
        default: return ".h";
    }
}

bool xx_dwarf_export_is_c_like(xx_dwarf_export_lang_t lang)
{
    return xx_dwarf_export_is_c_like_impl(lang);
}

void xx_dwarf_export_result_init(xx_dwarf_export_result_t *result)
{
    if (result) {
        memset(result, 0, sizeof(*result));
    }
}

void xx_dwarf_export_result_free(xx_dwarf_export_result_t *result)
{
    size_t i;

    if (!result) {
        return;
    }
    for (i = 0; i < result->fileNameCount; i++) {
        free(result->listFileNames[i]);
    }
    free(result->listFileNames);
    free(result->listLanguages);
    free(result->sErrorString);
    xx_dwarf_export_result_init(result);
}

size_t xx_dwarf_export_get_languages(const xx_dwarf *dwarf, xx_dwarf_export_lang_t *langs, size_t capacity, xx_pd_struct *pd)
{
    uint64_t unit_count;
    uint64_t unit_index;
    size_t count = 0;

    if (!dwarf || xx_pd_is_stopped(pd)) {
        return 0;
    }

    unit_count = xx_dwarf_get_number_of_units(dwarf);
    for (unit_index = 0; unit_index < unit_count; unit_index++) {
        const xx_dwarf_unit *unit = xx_dwarf_get_unit(dwarf, unit_index);
        xx_dwarf_export_lang_t lang;
        size_t i;
        bool found = false;

        if (!xdexp_unit_is_info(unit)) {
            continue;
        }
        {
            /* DW_AT_language is never relocated: the decoded value is the
             * same as the stored bytes */
            const xx_dwarf_die *root = (unit->die_count) ? xx_dwarf_get_die(dwarf, unit->die_index) : NULL;
            const xx_dwarf_attribute *language = root ? xdexp_find_attribute(dwarf, root, XX_DW_AT_LANGUAGE) : NULL;
            uint64_t language_value = 0;

            if (language) {
                language_value = (language->kind == XX_DWARF_VALUE_SIGNED) ? (uint64_t)language->signed_value : language->unsigned_value;
            }
            lang = xx_dwarf_export_dwarf_language_to_lang(language_value);
        }

        for (i = 0; i < count; i++) {
            if (langs && (langs[i] == lang)) {
                found = true;
                break;
            }
        }
        if (found) {
            continue;
        }
        if (langs && (count < capacity)) {
            langs[count] = lang;
        }
        count++;
    }

    return count;
}

/* The full text of one language (header + body + footer), in a buffer with
 * "\n" line endings. Returns false on failure (context->oom is set). */
static bool xdexp_build_text(xdexp_context_t *context, const char *guard, xdexp_buffer_t *text)
{
    xdexp_append_header(context, guard, text);

    if (xx_dwarf_export_is_c_like_impl(context->lang)) {
        xdexp_emit_c_like(context, text);
    } else if ((context->lang == XX_DWARF_EXPORT_LANG_RUST) || (context->lang == XX_DWARF_EXPORT_LANG_GO) || (context->lang == XX_DWARF_EXPORT_LANG_PASCAL)) {
        xdexp_emit_foreign(context, text);
    } else {
        /* No native emitter: C syntax is still a faithful description of
         * the layout; the header/footer keep the original language. The
         * counts of the C emitter context are what gets reported. */
        xx_dwarf_export_lang_t saved_lang = context->lang;

        context->lang = XX_DWARF_EXPORT_LANG_C;
        context->n_types = 0;
        context->n_functions = 0;
        context->n_variables = 0;
        xdexp_emit_c_like(context, text);
        context->lang = saved_lang;
    }

    xdexp_append_footer(context, guard, text);

    return !text->oom;
}

/* QTextStream("UTF-8") + QIODevice::Text: every byte of a Latin-1 character
 * is re-encoded as UTF-8 (so bytes >= 0x80 double-encode exactly like the
 * Qt per-byte decode), and every '\n' is written as "\r\n". */
static bool xdexp_write_text_converted(xdexp_buffer_t *text, xx_io_device *device)
{
    static const uint8_t replacement[3] = {0xef, 0xbf, 0xbd}; /* U+FFFD */
    size_t i;

    for (i = 0; i < text->len; i++) {
        uint8_t c = (uint8_t)text->data[i];
        uint8_t chunk[2];
        const uint8_t *out = &c;
        size_t out_size = 1;

        if (c == '\n') {
            chunk[0] = '\r';
            chunk[1] = '\n';
            out = chunk;
            out_size = 2;
        } else if (c >= 0x80) {
            chunk[0] = (uint8_t)(0xc0 | (c >> 6));
            chunk[1] = (uint8_t)(0x80 | (c & 0x3f));
            out = chunk;
            out_size = 2;
        } else if (c == 0) {
            /* a NUL can only come from a malformed name; QTextStream would
             * write the NUL as-is, but a C string API cannot carry it */
            out = replacement;
            out_size = sizeof(replacement);
        }

        if (xx_io_write(device, out, out_size) != (ssize_t)out_size) {
            return false;
        }
    }
    return true;
}

static char *xdexp_strdup_n(const char *s, size_t n)
{
    char *result = (char *)malloc(n + 1);
    if (result) {
        memcpy(result, s, n);
        result[n] = '\0';
    }
    return result;
}

char *xx_dwarf_export_to_string(const xx_dwarf *dwarf, xx_dwarf_export_lang_t lang, const xx_dwarf_export_options_t *options, xx_pd_struct *pd, size_t *out_size)
{
    xdexp_context_t context;
    xdexp_buffer_t text;
    xdexp_buffer_t guard;
    char *result = NULL;

    if (out_size) {
        *out_size = 0;
    }
    if (!options || xx_pd_is_stopped(pd)) {
        return NULL;
    }

    xdexp_buffer_init(&text);
    xdexp_buffer_init(&guard);

    if (!xdexp_build_context(&context, dwarf, lang, options)) {
        if (context.oom) {
            xdexp_context_free(&context);
            xdexp_buffer_free(&text);
            xdexp_buffer_free(&guard);
            return NULL;
        }
        /* _buildContext failed: the Qt exportToString yields an empty string */
        xdexp_context_free(&context);
        result = xdexp_strdup_n("", 0);
        if (out_size) {
            *out_size = 0;
        }
        xdexp_buffer_free(&text);
        xdexp_buffer_free(&guard);
        return result;
    }

    /* In exportToString the guard is XDWARF_EXPORT_<ID>_H */
    xdexp_buffer_printf(&guard, "XDWARF_EXPORT_%s_H", xx_dwarf_export_lang_to_id(lang));
    xdexp_buffer_to_upper(&guard);

    if (!xdexp_build_text(&context, guard.data ? guard.data : "", &text)) {
        xdexp_context_free(&context);
        xdexp_buffer_free(&text);
        xdexp_buffer_free(&guard);
        return NULL;
    }

    result = xdexp_strdup_n(text.data ? text.data : "", text.len);
    if (out_size) {
        *out_size = text.len;
    }

    xdexp_context_free(&context);
    xdexp_buffer_free(&text);
    xdexp_buffer_free(&guard);
    return result;
}

bool xx_dwarf_export_to_device(const xx_dwarf *dwarf, xx_dwarf_export_lang_t lang, const xx_dwarf_export_options_t *options, xx_io_device *device, xx_pd_struct *pd)
{
    xdexp_context_t context;
    xdexp_buffer_t text;
    xdexp_buffer_t guard;
    bool result = false;

    if (!options || !device || xx_pd_is_stopped(pd)) {
        return false;
    }

    xdexp_buffer_init(&text);
    xdexp_buffer_init(&guard);

    if (!xdexp_build_context(&context, dwarf, lang, options)) {
        xdexp_context_free(&context);
        xdexp_buffer_free(&text);
        xdexp_buffer_free(&guard);
        return false;
    }

    xdexp_buffer_printf(&guard, "XDWARF_EXPORT_%s_H", xx_dwarf_export_lang_to_id(lang));
    xdexp_buffer_to_upper(&guard);

    if (xdexp_build_text(&context, guard.data ? guard.data : "", &text)) {
        result = xdexp_write_text_converted(&text, device);
    }

    xdexp_context_free(&context);
    xdexp_buffer_free(&text);
    xdexp_buffer_free(&guard);
    return result;
}

bool xx_dwarf_export_to_files(const xx_dwarf *dwarf, const char *base_file_name, const xx_dwarf_export_options_t *options, xx_dwarf_export_result_t *result, xx_pd_struct *pd)
{
    xx_dwarf_export_lang_t *languages = NULL;
    size_t language_count = 0;
    size_t language_capacity = 0;
    char *directory = NULL;
    char *base_name = NULL;
    bool is_multiple;
    size_t i;

    if (!result) {
        return false;
    }
    xx_dwarf_export_result_init(result);

    if (!options) {
        result->sErrorString = xdexp_strdup_n("No file loaded", strlen("No file loaded"));
        return false;
    }

    if (!dwarf) {
        result->sErrorString = xdexp_strdup_n("No file loaded", strlen("No file loaded"));
        return false;
    }

    if (options->langForced != XX_DWARF_EXPORT_LANG_UNKNOWN) {
        language_capacity = 1;
        languages = (xx_dwarf_export_lang_t *)malloc(sizeof(xx_dwarf_export_lang_t));
        if (!languages) {
            return false;
        }
        languages[0] = options->langForced;
        language_count = 1;
    } else {
        size_t needed = xx_dwarf_export_get_languages(dwarf, NULL, 0, NULL);
        if (needed) {
            languages = (xx_dwarf_export_lang_t *)malloc(needed * sizeof(xx_dwarf_export_lang_t));
            if (!languages) {
                return false;
            }
            language_count = xx_dwarf_export_get_languages(dwarf, languages, needed, NULL);
        }
    }

    if (language_count == 0) {
        result->sErrorString = xdexp_strdup_n("The file contains no DWARF debug information", strlen("The file contains no DWARF debug information"));
        free(languages);
        return false;
    }

    directory = xdexp_directory_of(base_file_name ? base_file_name : "");
    base_name = xdexp_complete_base_name(base_file_name ? base_file_name : "");
    if ((!directory) || (!base_name)) {
        free(directory);
        free(base_name);
        free(languages);
        return false;
    }
    if (base_name[0] == '\0') {
        free(base_name);
        base_name = xdexp_strdup_n("export", strlen("export"));
        if (!base_name) {
            free(directory);
            free(languages);
            return false;
        }
    }

    is_multiple = language_count > 1;

    for (i = 0; i < language_count; i++) {
        xx_dwarf_export_lang_t lang = languages[i];
        xdexp_context_t context;
        xdexp_buffer_t text;
        xdexp_buffer_t guard;
        xdexp_buffer_t file_name;
        xx_io_device *device;

        if (xx_pd_is_stopped(pd)) {
            /* cancelled: the files written so far stay, like a write failure */
            free(result->sErrorString);
            result->sErrorString = xdexp_strdup_n("Cancelled", strlen("Cancelled"));
            break;
        }
        if (!xdexp_build_context(&context, dwarf, lang, options)) {
            /* A language whose context build fails is silently skipped */
            xdexp_context_free(&context);
            continue;
        }

        xdexp_buffer_init(&text);
        xdexp_buffer_init(&guard);
        xdexp_buffer_init(&file_name);

        if (is_multiple) {
            xdexp_buffer_printf(&file_name, "%s/%s_%s%s", directory, base_name, xx_dwarf_export_lang_to_id(lang), xx_dwarf_export_lang_to_extension(lang));
        } else {
            xdexp_buffer_printf(&file_name, "%s/%s%s", directory, base_name, xx_dwarf_export_lang_to_extension(lang));
        }

        {
            /* The guard folds in the whole file name of multi-language files */
            char *file_base = xdexp_complete_base_name(file_name.data ? file_name.data : "");
            if (!file_base) {
                xdexp_context_free(&context);
                xdexp_buffer_free(&text);
                xdexp_buffer_free(&guard);
                xdexp_buffer_free(&file_name);
                goto fail;
            }
            xdexp_guard_from_basename(file_base, &guard);
            free(file_base);
        }

        if (!xdexp_build_text(&context, guard.data ? guard.data : "", &text)) {
            xdexp_context_free(&context);
            xdexp_buffer_free(&text);
            xdexp_buffer_free(&guard);
            xdexp_buffer_free(&file_name);
            goto fail;
        }

        device = xx_io_file_open(file_name.data ? file_name.data : "", "wb");
        if (!device) {
            static const char prefix[] = "Cannot write file: ";
            size_t path_length = file_name.len;
            char *error = (char *)malloc(sizeof(prefix) - 1 + path_length + 1);
            if (error) {
                memcpy(error, prefix, sizeof(prefix) - 1);
                memcpy(error + sizeof(prefix) - 1, file_name.data ? file_name.data : "", path_length);
                error[sizeof(prefix) - 1 + path_length] = '\0';
            }
            result->sErrorString = error;
            xdexp_context_free(&context);
            xdexp_buffer_free(&text);
            xdexp_buffer_free(&guard);
            xdexp_buffer_free(&file_name);
            goto fail_with_error;
        }

        {
            bool write_ok = xdexp_write_text_converted(&text, device);
            if (xx_io_close(device) != 0) {
                write_ok = false;
            }
            if (!write_ok) {
                static const char prefix[] = "Cannot write file: ";
                size_t path_length = file_name.len;
                char *error = (char *)malloc(sizeof(prefix) - 1 + path_length + 1);
                if (error) {
                    memcpy(error, prefix, sizeof(prefix) - 1);
                    memcpy(error + sizeof(prefix) - 1, file_name.data ? file_name.data : "", path_length);
                    error[sizeof(prefix) - 1 + path_length] = '\0';
                }
                result->sErrorString = error;
                xdexp_context_free(&context);
                xdexp_buffer_free(&text);
                xdexp_buffer_free(&guard);
                xdexp_buffer_free(&file_name);
                goto fail_with_error;
            }
        }

        {
            char **new_names = (char **)realloc(result->listFileNames, (result->fileNameCount + 1) * sizeof(char *));
            xx_dwarf_export_lang_t *new_langs;
            if (!new_names) {
                xdexp_context_free(&context);
                xdexp_buffer_free(&text);
                xdexp_buffer_free(&guard);
                xdexp_buffer_free(&file_name);
                goto fail;
            }
            result->listFileNames = new_names;
            new_langs = (xx_dwarf_export_lang_t *)realloc(result->listLanguages, (result->languageCount + 1) * sizeof(xx_dwarf_export_lang_t));
            if (!new_langs) {
                xdexp_context_free(&context);
                xdexp_buffer_free(&text);
                xdexp_buffer_free(&guard);
                xdexp_buffer_free(&file_name);
                goto fail;
            }
            result->listLanguages = new_langs;
        }

        result->listFileNames[result->fileNameCount] = xdexp_strdup_n(file_name.data ? file_name.data : "", file_name.len);
        if (!result->listFileNames[result->fileNameCount]) {
            xdexp_context_free(&context);
            xdexp_buffer_free(&text);
            xdexp_buffer_free(&guard);
            xdexp_buffer_free(&file_name);
            goto fail;
        }
        result->listLanguages[result->languageCount] = lang;
        result->fileNameCount++;
        result->languageCount++;

        /* Counts accumulate over all written languages; in the fallback case
         * they come from the C emitter context */
        result->nNumberOfTypes += context.n_types;
        result->nNumberOfFunctions += context.n_functions;
        result->nNumberOfVariables += context.n_variables;

        xdexp_context_free(&context);
        xdexp_buffer_free(&text);
        xdexp_buffer_free(&guard);
        xdexp_buffer_free(&file_name);
    }

    result->bIsValid = result->fileNameCount > 0;

    if (!result->bIsValid && !result->sErrorString) {
        result->sErrorString = xdexp_strdup_n("Nothing to export", strlen("Nothing to export"));
    }

    free(directory);
    free(base_name);
    free(languages);
    return result->bIsValid;

fail:
    if (!result->sErrorString) {
        result->sErrorString = xdexp_strdup_n("Nothing to export", strlen("Nothing to export"));
    }
fail_with_error:
    free(directory);
    free(base_name);
    free(languages);
    return false;
}
