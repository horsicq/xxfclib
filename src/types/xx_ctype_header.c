/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * xxfclib: the compilable-header writer over the format-neutral type model
 * (xx_ctype.h). Moved from CPDBRipper (src/core/cpdbr_compile.c), which got
 * it from PDBRipper's console; CPDBRipper now fills the model from a
 * Microsoft PDB and calls xx_ctype_write_header(), and CDWARFRipper will
 * fill it from DWARF.
 *
 * Two shapes of output:
 *
 *  - LANGUAGE_C / LANGUAGE_CPP: a header with the layout of the input:
 *    #pragma pack(push, 1) and explicit padding members, so every member
 *    sits at its offset and every type has its size;
 *  - LANGUAGE_CLASSES: the classes as their source declared them (real
 *    inheritance, methods, static members, nested types), laid out by the
 *    compiler for the target (the MSVC rules live in the "-- layout" part
 *    below, next to where a second ABI sits once it exists).
 *
 * What the model does not know the options bring in: the caller's symbol
 * information (parameter names of a method, the value of a static const,
 * the rva / size of a method or a static member, the source line of a
 * type), the identity text of the preamble, the generator name and
 * version, and the naming scheme (CPDBRipper passes "CPDBR_" / "cpdbr",
 * so its headers keep their CPDBR_P32 / CPDBR_CHECK / cpdbr_gap /
 * cpdbr_fn_N / _cpdbr_vfptr names).
 *
 * With layout checks on, every type is followed by <macro>_CHECK lines
 * (sizeof / offsetof against the model) that compile to nothing unless
 * <macro>_LAYOUT_CHECKS is defined.
 */
#include "xxfclib/types/xx_ctype_header.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xxfclib/buf/xx_buf.h"
#include "xxfclib/buf/xx_buf_text.h"
#include "xxfclib/list/xx_u64_set.h"
#include "xxfclib/memory/xx_arena.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/memory/xx_mem_array.h"

#define CC_MAX_DEPTH 64        /* type chains (modifier, pointer, array) */
#define CC_MAX_EMIT_DEPTH 2000 /* types held by value inside types */
#define CC_MAX_DIMS 16
#define CC_MAX_IDENT 200 /* longer names are cut and get a hash */
#define CC_FLUSH_SIZE (1u << 20)

/* ---- names ------------------------------------------------------------------------------ */

static const char *const g_keywords[] = {
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break", "case", "catch", "char", "char8_t", "char16_t", "char32_t", "class",
    "compl", "concept", "const", "consteval", "constexpr", "constinit", "const_cast", "continue", "co_await", "co_return", "co_yield", "decltype", "default", "delete",
    "do", "double", "dynamic_cast", "else", "enum", "explicit", "export", "extern", "false", "final", "float", "for", "friend", "goto", "if", "import", "inline", "int",
    "long", "module", "mutable", "namespace", "new", "noexcept", "not", "not_eq", "nullptr", "operator", "or", "or_eq", "override", "private", "protected", "public",
    "register", "reinterpret_cast", "requires", "restrict", "return", "short", "signed", "sizeof", "static", "static_assert", "static_cast", "struct", "switch",
    "template", "this", "thread_local", "throw", "true", "try", "typedef", "typeid", "typename", "union", "unsigned", "using", "virtual", "void", "volatile", "wchar_t",
    "while", "xor", "xor_eq", "_Alignas", "_Alignof", "_Atomic", "_Bool", "_Complex", "_Generic", "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local", "_Pragma",
    "__int8", "__int16", "__int32", "__int64", "__int128", "__ptr32", "__ptr64", "__cdecl", "__stdcall", "__fastcall", "__thiscall", "__vectorcall", "__clrcall",
    "__declspec", "__asm", "__based", "__inline", "__forceinline", "__w64", "__unaligned", "__restrict", "__sptr", "__uptr", "__interface", "__super", "__event",
    "__hook", "__unhook", "__raise", "__try", "__except", "__finally", "__leave", "__identifier", "__if_exists", "__if_not_exists", "__uuidof", "__alignof",
    "__single_inheritance", "__multiple_inheritance", "__virtual_inheritance", "__nullptr", "__pragma", "__assume", "__noop", "__wchar_t", "__ptr", "__func__",
    "__FUNCTION__", "__FILE__", "__LINE__", "__DATE__", "__TIME__", "__COUNTER__", "__cplusplus", "__STDC__", "__STDC_VERSION__", "__builtin_offsetof", "__abstract",
    "__sealed", "__box", "__gc", "__nogc", "__pin", "__property", "__delegate", "__value", "__m64", "__m128", "__m128d", "__m128i", "__m256", "__m256d", "__m256i",
    "__m512", "__m512d", "__m512i", "type_info", "offsetof", "NULL", "size_t", "ptrdiff_t", "wchar_t", "max_align_t", "nullptr_t", "_Bool", "errno", "defined",
    "interface", "far", "near", "pascal", "cdecl", "huge", "_far", "_near", "_pascal", "_cdecl", "_stdcall", "_fastcall", "_asm", "_inline", "_huge", "_based",
    "_declspec", "_except", "_finally", "_try", "_leave", "_export", "_alignof", "_uuidof", "_ptr32", "_ptr64", "_restrict", "_unaligned", "_w64", "_int8", "_int16",
    "_int32", "_int64", "_thiscall", "_vectorcall", "_clrcall", "_forceinline", "_single_inheritance", "_multiple_inheritance", "_virtual_inheritance", "_identifier",
    "_noop", "_assume", "_sptr", "_uptr", "_wchar_t", "_nullptr", "_pragma", "_Pragma_",
    /* types MSVC predefines for exception handling and RTTI */
    "_PMD", "_TypeDescriptor", "_ThrowInfo", "_CatchableType", "_CatchableTypeArray", "_RTTICompleteObjectLocator", "_RTTIClassHierarchyDescriptor",
    "_RTTIBaseClassDescriptor", "_RTTIBaseClassArray", "_s_HandlerType", "_s_ESTypeList", "_s_UnwindMapEntry", "_s_TryBlockMapEntry", "_s_FuncInfo", "__type_info_node",
    "__s_GUID", NULL};

typedef struct cc_names {
    const char **items;
    size_t capacity;
    size_t count;
    xx_arena_t *arena;
    bool failed;
} cc_names;

static uint64_t name_hash(const char *name)
{
    return xx_hash_bytes64(name, strlen(name), 0x5bd1e995);
}

static bool names_contains(const cc_names *set, const char *name)
{
    size_t position;

    if (!set->capacity) {
        return false;
    }

    position = (size_t)name_hash(name) & (set->capacity - 1);

    while (set->items[position]) {
        if (strcmp(set->items[position], name) == 0) {
            return true;
        }

        position = (position + 1) & (set->capacity - 1);
    }

    return false;
}

/* Adds a copy; false when it was there already or on failure */
static bool names_insert(cc_names *set, const char *name)
{
    size_t position;

    if (names_contains(set, name)) {
        return false;
    }

    if ((set->count + 1) * 2 > set->capacity) {
        size_t capacity = set->capacity ? set->capacity * 2 : 256;
        const char **items = (const char **)xx_mem_calloc(capacity, sizeof(const char *));
        size_t index;

        if (!items) {
            set->failed = true;
            return false;
        }

        for (index = 0; index < set->capacity; index++) {
            if (set->items[index]) {
                position = (size_t)name_hash(set->items[index]) & (capacity - 1);

                while (items[position]) {
                    position = (position + 1) & (capacity - 1);
                }

                items[position] = set->items[index];
            }
        }

        xx_mem_free((void *)set->items);
        set->items = items;
        set->capacity = capacity;
    }

    position = (size_t)name_hash(name) & (set->capacity - 1);

    while (set->items[position]) {
        position = (position + 1) & (set->capacity - 1);
    }

    set->items[position] = xx_arena_strdup(set->arena, name);

    if (!set->items[position]) {
        set->failed = true;
        return false;
    }

    set->count++;

    return true;
}

static void names_free(cc_names *set)
{
    xx_mem_free((void *)set->items);
    set->items = NULL;
    set->capacity = 0;
    set->count = 0;
}

static bool is_keyword(const char *name)
{
    size_t i;

    /* _s__ThrowInfo, _s__RTTIBaseClassArray, ...: predefined by MSVC */
    if (strncmp(name, "_s__", 4) == 0) {
        return true;
    }

    for (i = 0; g_keywords[i]; i++) {
        if (strcmp(g_keywords[i], name) == 0) {
            return true;
        }
    }

    return false;
}

static bool is_ident_char(char value)
{
    return ((value >= 'a') && (value <= 'z')) || ((value >= 'A') && (value <= 'Z')) || ((value >= '0') && (value <= '9')) || (value == '_');
}

/* A name of the input as an identifier: "::" -> "__", other punctuation -> "_"
 * (runs of it folded into one), operators spelled out, cut with a hash when
 * very long. Never empty, never a keyword. */
static void sanitize(const char *name, xx_buf_t *out)
{
    size_t start = out->size;
    const char *cursor = name ? name : "";
    bool last_underscore = false;

    while (*cursor) {
        char value = *cursor;

        if ((value == ':') && (cursor[1] == ':')) {
            xx_buf_append_str(out, "__");
            last_underscore = true;
            cursor += 2;
            continue;
        }

        if (strncmp(cursor, "operator", 8) == 0 && !is_ident_char(cursor[8]) && cursor[8]) {
            /* operator+= -> operator_add_assign style, keeps overloads apart */
            static const struct {
                const char *text;
                const char *name;
            } operators[] = {{"<<=", "shl_assign"}, {">>=", "shr_assign"}, {"->*", "arrow_star"}, {"()", "call"},       {"[]", "index"},      {"->", "arrow"},
                             {"<<", "shl"},         {">>", "shr"},         {"<=", "le"},          {">=", "ge"},         {"==", "eq"},         {"!=", "ne"},
                             {"&&", "and"},         {"||", "or"},          {"++", "inc"},         {"--", "dec"},        {"+=", "add_assign"}, {"-=", "sub_assign"},
                             {"*=", "mul_assign"},  {"/=", "div_assign"},  {"%=", "mod_assign"},  {"&=", "and_assign"}, {"|=", "or_assign"},  {"^=", "xor_assign"},
                             {"<=>", "spaceship"},  {"+", "add"},          {"-", "sub"},          {"*", "mul"},         {"/", "div"},        {"%", "mod"},
                             {"^", "xor"},          {"&", "bitand"},       {"|", "bitor"},        {"~", "compl"},       {"!", "not"},         {"=", "assign"},
                             {"<", "lt"},           {">", "gt"},           {",", "comma"},        {NULL, NULL}};
            const char *rest = cursor + 8;
            size_t i;

            while (*rest == ' ') {
                rest++;
            }

            for (i = 0; operators[i].text; i++) {
                size_t length = strlen(operators[i].text);

                if (strncmp(rest, operators[i].text, length) == 0) {
                    xx_buf_append_str(out, "operator_");
                    xx_buf_append_str(out, operators[i].name);
                    cursor = rest + length;
                    last_underscore = false;
                    break;
                }
            }

            if (operators[i].text) {
                continue;
            }
        }

        if (is_ident_char(value)) {
            xx_buf_append_char(out, value);
            last_underscore = (value == '_');
        } else if ((unsigned char)value >= 0x80) {
            /* non-ASCII: keep it apart as its hex value */
            char text[8];

            snprintf(text, sizeof(text), "x%02X", (unsigned)(unsigned char)value);
            xx_buf_append_str(out, text);
            last_underscore = false;
        } else if (value == ' ') {
            /* "unsigned int" inside a template argument */
            if (!last_underscore && (out->size > start)) {
                xx_buf_append_char(out, '_');
                last_underscore = true;
            }
        } else if (!last_underscore) {
            xx_buf_append_char(out, '_');
            last_underscore = true;
        }

        cursor++;
    }

    /* Trailing "_" of "Foo<int>" are dropped */
    while ((out->size > start + 1) && (out->data[out->size - 1] == '_') && (out->data[out->size - 2] != '_')) {
        out->size--;
        out->data[out->size] = 0;
    }

    if (out->size == start) {
        xx_buf_append_str(out, "_unnamed");
    } else if ((out->data[start] >= '0') && (out->data[start] <= '9')) {
        /* prefix */
        xx_buf_t tmp;

        xx_buf_init(&tmp);
        xx_buf_append_char(&tmp, '_');
        xx_buf_append_str(&tmp, out->data + start);
        out->size = start;
        out->data[start] = 0;
        xx_buf_append_str(out, xx_buf_cstr(&tmp));
        if (tmp.failed) { out->failed = true; }
        xx_buf_free(&tmp);
    }

    if (out->size - start > CC_MAX_IDENT) {
        char hash[24];

        snprintf(hash, sizeof(hash), "_%08x", (unsigned)(xx_hash_bytes64(out->data + start, out->size - start, 7) & 0xFFFFFFFFu));
        out->size = start + CC_MAX_IDENT - 9;
        out->data[out->size] = 0;
        xx_buf_append_str(out, hash);
    }

    if (!out->failed && is_keyword(xx_buf_cstr(out) + start)) {
        xx_buf_append_char(out, '_');
    }
}

/* ---- generator state ------------------------------------------------------------------- */

typedef struct cc_udt {
    uint32_t index; /* the model id of the record (the definition a forward
                       reference resolved to) */
    xx_ctype_kind kind;
    bool is_enum;
    bool defined;
    bool enum_class; /* C++: emitted as "enum class" (names clash) */
    const char *ident;
    uint64_t size;
    uint8_t state; /* 0 new, 1 being emitted, 2 done */
    uint8_t empty; /* 0 not known, 1 empty (no data, takes no room as a base), 2 not empty */
    /* -- LANGUAGE_CLASSES */
    uint8_t align;    /* alignment the compiler gives the definition */
    uint8_t pack;     /* #pragma pack of the definition, 0 = none */
    bool native;      /* real bases and virtual methods; else the layout by hand */
    bool polymorphic; /* has a vfptr in the compiler's view */
    bool abstract;    /* declares (or inherits) a pure virtual method */
    uint64_t nvsize;  /* the room it takes as a base: its size without the virtual bases */
    uint8_t declared;  /* alignment declared (alignas) on it or on what it holds: no pack lowers it */
    uint8_t use_align; /* largest power of two that divides every offset it is held at, 0 = none */
    struct cc_udt **bases; /* direct bases as written (native) */
    uint32_t base_count;
    struct cc_vfn *vfns; /* virtual methods as written (native) */
    uint32_t vfn_count;
    const char **pure_keys; /* pure virtual methods nothing has implemented yet */
    uint32_t pure_count;
    uint64_t walk_generation; /* per-query memo for shared inheritance DAGs */
    unsigned walk_depth;      /* shallowest visit, preserves the depth limit */
    struct it_layout *itanium; /* separate Itanium subobject layout, arena owned */
} cc_udt;

/* A virtual method as written: its signature key and return type */
typedef struct cc_vfn {
    const char *key;
    const char *ret;
    cc_udt *ret_udt; /* the class it returns a pointer / reference to */
    bool pure;
} cc_vfn;

typedef struct cc_gen {
    const xx_ctype_db *db;
    const xx_ctype_header_options *options;
    bool cpp;
    bool checks;
    bool classes;  /* LANGUAGE_CLASSES: source like C++ (inheritance, methods, native layout) */
    bool itanium;  /* the separate native Itanium path; never changes MSVC output */
    bool refs;     /* render_type: references stay references (signatures) */
    bool annotate; /* rva and source line comments */
    bool has_symbols; /* the caller's symbol callbacks are set */
    xx_arena_t arena;
    int32_t *map;    /* database record index -> udt slot, -1 */
    int32_t *fn_map; /* database record index -> function typedef number + 1 */
    cc_udt *udts;
    size_t udt_count;
    size_t udt_capacity;
    cc_names globals; /* every identifier at file scope */
    uint32_t fn_count;
    uint64_t walk_generation;
    uint32_t pointer_size; /* the target's, for vfptr / vbptr without a type */
    xx_buf_t out;
    xx_io_device *device;
    bool failed;
    /* report */
    size_t emitted;
    size_t opaque_members;
    size_t skipped_members;
    size_t native_classes;
    size_t explicit_classes;
    size_t methods;
    size_t unchecked_classes;
    /* LANGUAGE_CLASSES laid out by hand: a union with bases / an override returns a
     * class not complete yet / a base laid out by hand / a vfptr the compiler
     * would not make / offsets no pack reproduces */
    size_t by_hand[5];
    /* the naming scheme: <macro_prefix>_P32 and friends, <ident_prefix>_fn_N,
     * <ident_prefix>_gap, _<ident_prefix>_vfptr, "<ident_prefix>_" reserved */
    const char *macro_p32;
    const char *macro_p64;
    const char *macro_check;
    const char *macro_layout_checks;
    const char *macro_offsetof;
    const char *ident_prefix_us; /* "<ident_prefix>_" */
    const char *ident_gap;       /* "<ident_prefix>_gap" */
    const char *ident_vfptr;     /* "_<ident_prefix>_vfptr" */
} cc_gen;

/* Local buffers and name sets have sticky failure flags. Carry those into
 * the writer before releasing them, including temporary declarations. */
static void gen_buf_free(cc_gen *gen, xx_buf_t *buffer)
{
    if (buffer->failed) { gen->failed = true; }
    xx_buf_free(buffer);
}

static void gen_names_free(cc_gen *gen, cc_names *names)
{
    if (names->failed) { gen->failed = true; }
    names_free(names);
}

static void gen_flush(cc_gen *gen)
{
    size_t done = 0;

    while ((done < gen->out.size) && (!gen->failed)) {
        ssize_t written = xx_io_write(gen->device, gen->out.data + done, gen->out.size - done);

        if (written <= 0) {
            gen->failed = true;
            break;
        }

        done += (size_t)written;
    }

    xx_buf_clear(&gen->out);
}

static void gen_write(cc_gen *gen, const char *text)
{
    xx_buf_append_str(&gen->out, text);
}

static void gen_progress(cc_gen *gen, uint64_t current, uint64_t total)
{
    if (gen->options->progress) {
        gen->options->progress(gen->options->callback_user, XX_CTYPE_STAGE_EXPORT, current, total);
    }
}

static bool gen_cancelled(cc_gen *gen)
{
    return gen->options->cancelled ? gen->options->cancelled(gen->options->callback_user) : false;
}

static void gen_report(cc_gen *gen, const char *text)
{
    if (gen->options->report) {
        gen->options->report(gen->options->callback_user, text);
    }
}

/* The UDT record kinds (struct / class / union / interface) */
static bool udt_kind(xx_ctype_kind kind)
{
    return ((kind == XX_CTYPE_STRUCT) || (kind == XX_CTYPE_CLASS) || (kind == XX_CTYPE_UNION) || (kind == XX_CTYPE_INTERFACE));
}

/* Sparse ids take no space between records, including UINT32_MAX. */
static size_t record_slot(const cc_gen *gen, uint32_t id)
{
    const xx_ctype_type *type = xx_ctype_find(gen->db, id);
    return type ? (size_t)(type - gen->db->items) : SIZE_MAX;
}

static cc_udt *udt_of(cc_gen *gen, uint32_t type_index)
{
    size_t slot = record_slot(gen, type_index);
    return (slot != SIZE_MAX && gen->map && gen->map[slot] >= 0) ? &gen->udts[gen->map[slot]] : NULL;
}

static const char *join_name(cc_gen *gen, const char *prefix, const char *suffix)
{
    size_t length;
    char *name;

    if (!xx_size_add(strlen(prefix), strlen(suffix), &length) || length == SIZE_MAX) {
        gen->failed = true;
        return "_failed";
    }
    name = (char *)xx_arena_alloc(&gen->arena, length + 1);
    if (!name) {
        gen->failed = true;
        return "_failed";
    }
    memcpy(name, prefix, strlen(prefix));
    memcpy(name + strlen(prefix), suffix, strlen(suffix) + 1);
    return name;
}

/* A unique file scope identifier for a name */
static const char *unique_ident(cc_gen *gen, const char *name)
{
    xx_buf_t text;
    size_t base_length;
    unsigned counter = 2;
    const char *result = NULL;

    xx_buf_init(&text);
    sanitize(name, &text);

    if (strncmp(xx_buf_cstr(&text), gen->ident_prefix_us, strlen(gen->ident_prefix_us)) == 0) {
        /* <ident_prefix>_fn_N, <ident_prefix>_gap are the header's own names */
        xx_buf_append_char(&text, '_');
    }

    base_length = text.size;

    while (!text.failed && !names_insert(&gen->globals, xx_buf_cstr(&text))) {
        char suffix[16];

        if (gen->globals.failed) {
            gen->failed = true;
            break;
        }

        xx_buf_truncate(&text, base_length);
        snprintf(suffix, sizeof(suffix), "_%u", counter++);
        xx_buf_append_str(&text, suffix);
    }

    if (!gen->failed) {
        result = xx_arena_strdup(&gen->arena, xx_buf_cstr(&text));
    }

    if ((!result) || text.failed) {
        gen->failed = true;
        result = "_failed";
    }

    gen_buf_free(gen, &text);

    return result;
}

/* ---- sizes and primitive types ------------------------------------------------------------- */

static uint64_t type_size(cc_gen *gen, uint32_t type_index, int depth);

static uint64_t enum_size(cc_gen *gen, const xx_ctype_type *type, int depth)
{
    return type_size(gen, type->element, depth + 1);
}

static uint64_t type_size(cc_gen *gen, uint32_t type_index, int depth)
{
    xx_ctype_type type = xx_ctype_get(gen->db, type_index);
    cc_udt *udt;

    if (depth > CC_MAX_DEPTH) {
        return 0;
    }

    if (!type.is_valid) {
        return 0;
    }

    if (type.kind == XX_CTYPE_PRIMITIVE) {
        if (type.pointer_size) {
            return type.pointer_size;
        }

        return type.size;
    }

    switch (type.kind) {
        case XX_CTYPE_MODIFIER:
        case XX_CTYPE_BITFIELD: return type_size(gen, type.element, depth + 1);
        case XX_CTYPE_POINTER:
        case XX_CTYPE_LVALUE_REFERENCE:
        case XX_CTYPE_RVALUE_REFERENCE:
        case XX_CTYPE_MEMBER_POINTER_DATA:
        case XX_CTYPE_MEMBER_POINTER_FUNCTION:
        case XX_CTYPE_ARRAY: return type.size;
        case XX_CTYPE_ENUM:
            udt = udt_of(gen, type_index);

            if (udt && (udt->index != type_index)) {
                type = xx_ctype_get(gen->db, udt->index);
            }

            return enum_size(gen, &type, depth);
        default: break;
    }

    if (udt_kind(type.kind)) {
        udt = udt_of(gen, type_index);

        return udt ? udt->size : type.size;
    }

    return 0;
}

/* The C / C++ spelling of a primitive (no pointer size). Types without one
 * are byte arrays (*bytes = their size). */
static const char *primitive_name(cc_gen *gen, const xx_ctype_type *type, uint32_t *bytes)
{
    *bytes = 0;

    if (gen->cpp && type->cpp_spelling) {
        return type->cpp_spelling;
    }
    if (type->c_spelling) {
        return type->c_spelling;
    }

    switch (type->primitive) {
        case XX_CTYPE_PRIM_VOID: return "void";
        case XX_CTYPE_PRIM_CHAR: return "char";
        case XX_CTYPE_PRIM_SCHAR: return "signed char";
        case XX_CTYPE_PRIM_UCHAR: return "unsigned char";
        case XX_CTYPE_PRIM_SHORT: return "short";
        case XX_CTYPE_PRIM_USHORT: return "unsigned short";
        case XX_CTYPE_PRIM_LONG: return "long";
        case XX_CTYPE_PRIM_ULONG: return "unsigned long";
        case XX_CTYPE_PRIM_INT: return "int";
        case XX_CTYPE_PRIM_UINT: return "unsigned int";
        case XX_CTYPE_PRIM_LONGLONG: return "long long";
        case XX_CTYPE_PRIM_ULONGLONG: return "unsigned long long";
        case XX_CTYPE_PRIM_BOOL1: return gen->cpp ? "bool" : "_Bool";
        case XX_CTYPE_PRIM_FLOAT: return "float";
        case XX_CTYPE_PRIM_DOUBLE: return "double";
        case XX_CTYPE_PRIM_WCHAR: return gen->cpp ? "wchar_t" : "unsigned short";
        case XX_CTYPE_PRIM_CHAR16: return gen->cpp ? "char16_t" : "unsigned short";
        case XX_CTYPE_PRIM_CHAR32: return gen->cpp ? "char32_t" : "unsigned int";
        default: break;
    }

    /* __int128, long double of 10 / 16 bytes, REAL48, complex, ...: bytes */
    *bytes = (type->size > 0) ? (uint32_t)type->size : 0;

    return "unsigned char";
}

static bool integral_primitive(const xx_ctype_type *type, bool *is_signed, uint32_t *size)
{
    *is_signed = false;
    *size = 0;

    if (!type) {
        return false;
    }

    if (((type->category == XX_CTYPE_CATEGORY_INTEGER) || (type->category == XX_CTYPE_CATEGORY_BOOLEAN)) &&
        (type->primitive != XX_CTYPE_PRIM_NONE || type->c_spelling || type->cpp_spelling)) {
        if (type->size == 0 || type->size > 8) {
            return false;
        }
        *is_signed = type->is_signed;
        *size = (uint32_t)type->size;
        return true;
    }

    switch (type->primitive) {
        case XX_CTYPE_PRIM_CHAR:
        case XX_CTYPE_PRIM_SCHAR:
            *is_signed = true;
            *size = 1;
            return true;
        case XX_CTYPE_PRIM_UCHAR:
        case XX_CTYPE_PRIM_BOOL1: *size = 1; return true;
        case XX_CTYPE_PRIM_SHORT:
            *is_signed = true;
            *size = 2;
            return true;
        case XX_CTYPE_PRIM_USHORT:
        case XX_CTYPE_PRIM_WCHAR:
        case XX_CTYPE_PRIM_CHAR16: *size = 2; return true;
        case XX_CTYPE_PRIM_LONG:
        case XX_CTYPE_PRIM_INT:
            *is_signed = true;
            *size = 4;
            return true;
        case XX_CTYPE_PRIM_ULONG:
        case XX_CTYPE_PRIM_UINT:
        case XX_CTYPE_PRIM_CHAR32: *size = 4; return true;
        case XX_CTYPE_PRIM_LONGLONG:
            *is_signed = true;
            *size = 8;
            return true;
        case XX_CTYPE_PRIM_ULONGLONG: *size = 8; return true;
        default: break;
    }

    return false;
}

/* ---- declarations -------------------------------------------------------------------------- */

/* A type as a "base" spelling plus array dimensions (outermost first);
 * pointers are part of the base (<macro>_P32 / <macro>_P64 macros). */
typedef struct cc_decl {
    xx_buf_t base;
    uint64_t dims[CC_MAX_DIMS];
    int dim_count;
    bool ok;
} cc_decl;

static void decl_init(cc_decl *decl)
{
    memset(decl, 0, sizeof(*decl));
    xx_buf_init(&decl->base);
    decl->ok = true;
}

static void decl_free(cc_gen *gen, cc_decl *decl)
{
    gen_buf_free(gen, &decl->base);
}

static void decl_bytes(cc_decl *decl, uint64_t size)
{
    xx_buf_clear(&decl->base);
    xx_buf_append_str(&decl->base, "unsigned char");
    decl->dims[0] = size;
    decl->dim_count = 1;
}

static void append_declarator(xx_buf_t *out, const cc_decl *decl, const char *name);
static void render_type(cc_gen *gen, uint32_t type_index, cc_decl *decl, int depth);

static void udt_spelling(cc_gen *gen, const cc_udt *udt, xx_buf_t *out)
{
    if (udt->is_enum || gen->cpp) {
        xx_buf_append_str(out, udt->ident);
    } else {
        xx_buf_append_str(out, (udt->kind == XX_CTYPE_UNION) ? "union " : "struct ");
        xx_buf_append_str(out, udt->ident);
    }
}

/* typedef R <ident_prefix>_fn_N(args); for a function type a pointer points to */
static const char *function_typedef(cc_gen *gen, uint32_t type_index, int depth)
{
    xx_ctype_type type = xx_ctype_get(gen->db, type_index);
    int32_t *slot = &gen->fn_map[record_slot(gen, type_index)];
    xx_buf_t text;
    cc_decl ret;
    xx_ctype_u32_list args;
    char suffix[32];
    const char *name;
    size_t i;
    bool variadic = type.variadic;
    size_t count = 0;
    bool saved_refs;

    if (*slot > 0) {
        snprintf(suffix, sizeof(suffix), "fn_%d", *slot);
        name = join_name(gen, gen->ident_prefix_us, suffix);
        return name;
    }

    xx_buf_init(&text);
    decl_init(&ret);
    memset(&args, 0, sizeof(args));

    /* LANGUAGE_CLASSES: a typedef is made once, so it keeps its references
     * wherever it is first met (a data member renders references as pointers) */
    saved_refs = gen->refs;
    gen->refs = gen->classes;

    render_type(gen, type.element, &ret, depth + 1);

    if (ret.dim_count) {
        /* a function cannot return an array; it never does here */
        xx_buf_clear(&ret.base);
        xx_buf_append_str(&ret.base, "void");
    }

    args = xx_ctype_get_args(&type);
    count = args.count;
    if (type.args_unspecified && !gen->cpp) {
        count = 0;
        variadic = false;
    }

    /* The parameters first: their own typedefs have to come before this one */
    {
        xx_buf_t params;

        xx_buf_init(&params);

        for (i = 0; i < count; i++) {
            cc_decl arg;

            decl_init(&arg);
            render_type(gen, args.items[i], &arg, depth + 1);

            if (i) {
                xx_buf_append_str(&params, ", ");
            }

            if (arg.dim_count) {
                /* an array parameter is a pointer */
                xx_buf_append_str(&params, "unsigned char *");
            } else if (strcmp(xx_buf_cstr(&arg.base), "void") == 0) {
                xx_buf_append_str(&params, "unsigned char");
            } else {
                xx_buf_append_str(&params, xx_buf_cstr(&arg.base));
            }

            decl_free(gen, &arg);
        }

        if (variadic) {
            /* C has no "(...)" before C23: an unprototyped "()" */
            xx_buf_append_str(&params, count ? ", ..." : (gen->cpp ? "..." : ""));
        } else if (!count && !(type.args_unspecified && !gen->cpp)) {
            xx_buf_append_str(&params, "void");
        }

        gen->fn_count++;
        *slot = (int32_t)gen->fn_count;
        snprintf(suffix, sizeof(suffix), "fn_%d", *slot);
        name = join_name(gen, gen->ident_prefix_us, suffix);

        xx_buf_append_str(&text, "typedef ");
        xx_buf_append_str(&text, xx_buf_cstr(&ret.base));
        xx_buf_append_char(&text, ' ');

        if (gen->classes) {
            /* two pointers to functions that differ only there (a lambda's
             * conversions) are two types */
            switch (type.calling_convention) {
                case XX_CTYPE_CALL_FASTCALL: xx_buf_append_str(&text, "__fastcall "); break;
                case XX_CTYPE_CALL_STDCALL: xx_buf_append_str(&text, "__stdcall "); break;
                case XX_CTYPE_CALL_VECTORCALL: xx_buf_append_str(&text, "__vectorcall "); break;
                default: break;
            }
        }

        xx_buf_append_str(&text, name);
        xx_buf_append_char(&text, '(');
        xx_buf_append_str(&text, xx_buf_cstr(&params));
        xx_buf_append_str(&text, ");\n");
        gen_buf_free(gen, &params);
    }

    gen_write(gen, xx_buf_cstr(&text));

    if (text.failed) {
        gen->failed = true;
    }

    decl_free(gen, &ret);
    gen_buf_free(gen, &text);
    gen->refs = saved_refs;

    return name;
}

static void pointer_spelling(cc_gen *gen, uint64_t size, const char *pointee, cc_decl *decl)
{
    xx_buf_clear(&decl->base);
    decl->dim_count = 0;

    if (gen->classes) {
        /* LANGUAGE_CLASSES is for a compiler of the target: real pointers */
        if ((size == 0) || (size == gen->pointer_size)) {
            xx_buf_append_str(&decl->base, pointee);
            xx_buf_append_str(&decl->base, " *");
        } else if (size == 4) {
            xx_buf_append_str(&decl->base, "unsigned int");
        } else if (size == 8) {
            xx_buf_append_str(&decl->base, "unsigned long long");
        } else {
            decl_bytes(decl, size);
        }

        return;
    }

    if (size == 4) {
        xx_buf_append_str(&decl->base, gen->macro_p32);
        xx_buf_append_char(&decl->base, '(');
    } else if (size == 8) {
        xx_buf_append_str(&decl->base, gen->macro_p64);
        xx_buf_append_char(&decl->base, '(');
    } else {
        decl_bytes(decl, size ? size : gen->pointer_size);
        return;
    }

    xx_buf_append_str(&decl->base, pointee);
    xx_buf_append_char(&decl->base, ')');
}

/* The pointee of a pointer as a base spelling */
static void pointee_spelling(cc_gen *gen, uint32_t type_index, xx_buf_t *out, int depth)
{
    xx_ctype_type type = xx_ctype_get(gen->db, type_index);
    cc_decl decl;

    if (type.is_valid) {
        if ((type.kind == XX_CTYPE_FUNCTION) || ((type.kind == XX_CTYPE_MEMBER_FUNCTION) && type.args_unspecified)) {
            xx_buf_append_str(out, function_typedef(gen, type_index, depth));
            return;
        }

        if (type.kind == XX_CTYPE_MEMBER_FUNCTION) {
            xx_buf_append_str(out, "void");
            return;
        }
    } else {
        xx_buf_append_str(out, "void");
        return;
    }

    decl_init(&decl);
    render_type(gen, type_index, &decl, depth + 1);

    /* A pointer to an array points to its first element */
    xx_buf_append_str(out, xx_buf_cstr(&decl.base));
    decl_free(gen, &decl);
}

static void render_type(cc_gen *gen, uint32_t type_index, cc_decl *decl, int depth)
{
    xx_ctype_type type = xx_ctype_get(gen->db, type_index);
    cc_udt *udt;

    xx_buf_clear(&decl->base);
    decl->dim_count = 0;

    if (depth > CC_MAX_DEPTH) {
        decl->ok = false;
        xx_buf_append_str(&decl->base, "void");
        return;
    }

    if (!type.is_valid) {
        decl->ok = false;
        xx_buf_append_str(&decl->base, "void");
        return;
    }

    if (type.kind == XX_CTYPE_PRIMITIVE) {
        uint32_t bytes = 0;
        const char *name = primitive_name(gen, &type, &bytes);

        if (type.pointer_size) {
            xx_buf_t pointee;

            xx_buf_init(&pointee);
            xx_buf_append_str(&pointee, name);
            pointer_spelling(gen, type.pointer_size, xx_buf_cstr(&pointee), decl);
            gen_buf_free(gen, &pointee);
        } else if (bytes) {
            decl_bytes(decl, bytes);
        } else {
            xx_buf_append_str(&decl->base, name);
        }

        return;
    }

    if (type.kind == XX_CTYPE_MODIFIER) {
        if (gen->itanium && type.is_atomic) {
            cc_decl inner;
            decl_init(&inner);
            render_type(gen, type.element, &inner, depth + 1);
            xx_buf_append_str(&decl->base, "_Atomic(");
            append_declarator(&decl->base, &inner, "");
            xx_buf_append_char(&decl->base, ')');
            decl_free(gen, &inner);
        } else render_type(gen, type.element, decl, depth + 1);

        /* After the base: "T * const" is a const pointer, "int const" an int */
        if (type.is_const) {
            xx_buf_append_str(&decl->base, " const");
        }

        if (type.is_volatile) {
            xx_buf_append_str(&decl->base, " volatile");
        }
    } else if ((type.kind == XX_CTYPE_POINTER) || (type.kind == XX_CTYPE_LVALUE_REFERENCE) || (type.kind == XX_CTYPE_RVALUE_REFERENCE)) {
        {
            xx_buf_t pointee;

            xx_buf_init(&pointee);
            pointee_spelling(gen, type.element, &pointee, depth);

            if (gen->classes && gen->refs && ((type.kind == XX_CTYPE_LVALUE_REFERENCE) || (type.kind == XX_CTYPE_RVALUE_REFERENCE))) {
                xx_buf_clear(&decl->base);
                decl->dim_count = 0;
                xx_buf_append_str(&decl->base, xx_buf_cstr(&pointee));
                xx_buf_append_str(&decl->base, (type.kind == XX_CTYPE_LVALUE_REFERENCE) ? " &" : " &&");
                gen_buf_free(gen, &pointee);
                return;
            }

            pointer_spelling(gen, type.size, xx_buf_cstr(&pointee), decl);

            if (type.is_const) {
                xx_buf_append_str(&decl->base, " const");
            }

            if (type.is_volatile) {
                xx_buf_append_str(&decl->base, " volatile");
            }

            gen_buf_free(gen, &pointee);
        }
    } else if (type.kind == XX_CTYPE_MEMBER_POINTER_DATA || type.kind == XX_CTYPE_MEMBER_POINTER_FUNCTION) {
        /* member pointers: 4 to 24 bytes depending on the inheritance model */
        decl_bytes(decl, type.size ? type.size : gen->pointer_size);
    } else if (type.kind == XX_CTYPE_ARRAY) {
        uint64_t element_size = type_size(gen, type.element, depth + 1);
        uint64_t stride = type.stride ? type.stride : element_size;
        uint64_t count = type.element_count ? type.element_count : (stride ? type.size / stride : 0);
        int i;

        render_type(gen, type.element, decl, depth + 1);

        if ((element_size == 0) || (stride != element_size) ||
            (!type.element_count && ((type.size % element_size) != 0)) || (decl->dim_count >= CC_MAX_DIMS)) {
            /* Not a whole number of elements, or padded elements: keep bytes. */
            decl_bytes(decl, type.size);
            if (element_size && (stride != element_size)) {
                xx_buf_append_str(&decl->base, " /* array stride ");
                xx_buf_append_u64(&decl->base, stride);
                xx_buf_append_str(&decl->base, ", element size ");
                xx_buf_append_u64(&decl->base, element_size);
                xx_buf_append_str(&decl->base, ": bytes preserved */");
            }
            return;
        }

        for (i = decl->dim_count; i > 0; i--) {
            decl->dims[i] = decl->dims[i - 1];
        }

        decl->dims[0] = count;
        decl->dim_count++;
    } else if (udt_kind(type.kind) || (type.kind == XX_CTYPE_ENUM)) {
        udt = udt_of(gen, type_index);

        if (udt) {
            udt_spelling(gen, udt, &decl->base);
        } else {
            decl->ok = false;
            decl_bytes(decl, type.size);
        }
    } else if (type.kind == XX_CTYPE_BITFIELD) {
        render_type(gen, type.element, decl, depth + 1);
    } else if ((type.kind == XX_CTYPE_FUNCTION) || ((type.kind == XX_CTYPE_MEMBER_FUNCTION) && type.args_unspecified)) {
        xx_buf_append_str(&decl->base, function_typedef(gen, type_index, depth));
    } else {
        decl->ok = false;
        xx_buf_append_str(&decl->base, "void");
    }
}


/* ---- layout -------------------------------------------------------------------------------- */

typedef enum cc_item_kind {
    CC_ITEM_MEMBER = 0,
    CC_ITEM_BITS, /* one storage unit of bit fields */
    CC_ITEM_RAW   /* bytes: vfptr, vbptr, opaque */
} cc_item_kind;

typedef struct cc_bit {
    const char *name;
    uint32_t type_index; /* of the bit field's underlying type */
    uint64_t position;
    uint32_t width;
} cc_bit;

typedef struct cc_item {
    cc_item_kind kind;
    uint64_t offset;
    uint64_t size;
    const char *name;      /* MEMBER / RAW */
    uint32_t type_index;   /* MEMBER */
    uint32_t pointer_size; /* RAW pointers (vfptr / vbptr): 4 / 8, else 0 */
    uint8_t access;
    bool opaque;  /* MEMBER: written as bytes (a type that holds this one) */
    uint8_t role; /* 0 data, 1 base class, 2 vfptr / vbptr */
    cc_bit *bits; /* BITS */
    size_t bit_count;
    size_t order; /* position in the field list */
} cc_item;

/* Hostile model extents must never wrap a group cursor back to zero. */
static uint64_t add_u64_sat(uint64_t a, uint64_t b)
{
    return (b > UINT64_MAX - a) ? UINT64_MAX : a + b;
}

static uint64_t item_end(const cc_item *item)
{
    return add_u64_sat(item->offset, item->size);
}

typedef struct cc_items {
    cc_item *items;
    size_t count;
    size_t capacity;
} cc_items;

static cc_item *items_add(cc_gen *gen, cc_items *list)
{
    if (list->count == list->capacity) {
        size_t capacity = list->capacity ? list->capacity * 2 : 16;
        cc_item *items = (cc_item *)xx_mem_realloc_array(list->items, capacity, sizeof(cc_item));

        if (!items) {
            gen->failed = true;
            return NULL;
        }

        list->items = items;
        list->capacity = capacity;
    }

    memset(&list->items[list->count], 0, sizeof(cc_item));
    list->items[list->count].order = list->count;

    return &list->items[list->count++];
}

static void items_free(cc_items *list)
{
    size_t i;

    for (i = 0; i < list->count; i++) {
        xx_mem_free(list->items[i].bits);
    }

    xx_mem_free(list->items);
    memset(list, 0, sizeof(*list));
}

static int compare_items(const void *a, const void *b)
{
    const cc_item *left = (const cc_item *)a;
    const cc_item *right = (const cc_item *)b;

    if (left->offset != right->offset) {
        return (left->offset < right->offset) ? -1 : 1;
    }

    return (left->order < right->order) ? -1 : (left->order > right->order) ? 1 : 0;
}

/* The UDT held by value by a type (through modifiers and arrays), or NULL */
static cc_udt *value_udt(cc_gen *gen, uint32_t type_index)
{
    int depth;

    for (depth = 0; depth < CC_MAX_DEPTH; depth++) {
        xx_ctype_type type = xx_ctype_get(gen->db, type_index);

        if (!type.is_valid) {
            return NULL;
        }

        if (type.kind == XX_CTYPE_PRIMITIVE) {
            return NULL;
        }

        if ((type.kind == XX_CTYPE_MODIFIER) || (type.kind == XX_CTYPE_ARRAY)) {
            type_index = type.element;
        } else if (udt_kind(type.kind)) {
            return udt_of(gen, type_index);
        } else {
            return NULL;
        }
    }

    return NULL;
}

static void emit_udt(cc_gen *gen, cc_udt *udt, int depth);

/* An empty class (no data, no vfptr / vbptr, only empty bases) has size 1
 * on its own and takes no room as a base class (empty base optimisation):
 * the input then puts it anywhere, even behind the end of the class. */
static bool udt_is_empty(cc_gen *gen, cc_udt *udt, int depth)
{
    xx_ctype_type type = xx_ctype_get(gen->db, udt->index);
    xx_ctype_field_list fields;
    bool result = true;
    size_t i;

    if (udt->empty) {
        return udt->empty == 1;
    }

    if ((!udt->defined) || udt->is_enum || (udt->size != 1) || (depth > CC_MAX_DEPTH)) {
        udt->empty = 2;
        return false;
    }

    fields = xx_ctype_get_fields(&type);

    for (i = 0; (i < fields.count) && result; i++) {
        const xx_ctype_field *field = &fields.items[i];

        if ((field->kind == XX_CTYPE_FIELD_MEMBER) || (field->kind == XX_CTYPE_FIELD_VFUNCTAB) || (field->kind == XX_CTYPE_FIELD_VBASE) ||
            (field->kind == XX_CTYPE_FIELD_IVBASE)) {
            result = false;
        } else if (field->kind == XX_CTYPE_FIELD_BASE) {
            cc_udt *base = udt_of(gen, field->type);

            result = base && udt_is_empty(gen, base, depth + 1);
        }
    }

    udt->empty = result ? 1 : 2;

    return result;
}

/* The data of a class: members, bit fields, bases, vfptr, vbptr */
static void collect_items(cc_gen *gen, const cc_udt *udt, cc_items *list)
{
    xx_ctype_type type = xx_ctype_get(gen->db, udt->index);
    xx_ctype_field_list fields = xx_ctype_get_fields(&type);
    size_t i;
    unsigned base_count = 0;
    bool has_vfptr = false;
    bool has_vbptr = false;
    int64_t vbptr_offset = 0;

    for (i = 0; (i < fields.count) && (!gen->failed); i++) {
        const xx_ctype_field *field = &fields.items[i];
        cc_item *item;

        if (((field->kind == XX_CTYPE_FIELD_MEMBER) || (field->kind == XX_CTYPE_FIELD_BASE)) && (field->offset < 0)) {
            /* a hostile record: no place in the type */
            gen->skipped_members++;
            continue;
        }

        if (field->kind == XX_CTYPE_FIELD_MEMBER) {
            xx_ctype_type member = xx_ctype_get(gen->db, field->type);
            uint64_t size;

            if (member.is_valid && (member.kind == XX_CTYPE_BITFIELD)) {
                uint64_t unit = type_size(gen, member.element, 0);
                cc_item *last = list->count ? &list->items[list->count - 1] : NULL;
                cc_bit *bits;

                if ((unit == 0) || (member.bit_size == 0)) {
                    gen->skipped_members++;
                    continue;
                }

                /* the same unit: same offset and size, bits behind the last */
                if (last && (last->kind == CC_ITEM_BITS) && (last->offset == (uint64_t)field->offset) && (last->size == unit) &&
                    ((uint64_t)member.bit_position + field->bit_offset >= (uint64_t)last->bits[last->bit_count - 1].position + last->bits[last->bit_count - 1].width)) {
                    item = last;
                } else {
                    item = items_add(gen, list);

                    if (!item) {
                        break;
                    }

                    item->kind = CC_ITEM_BITS;
                    item->offset = (uint64_t)field->offset;
                    item->size = unit;
                    item->access = field->access;
                }

                bits = (cc_bit *)xx_mem_realloc_array(item->bits, item->bit_count + 1, sizeof(cc_bit));

                if (!bits) {
                    gen->failed = true;
                    break;
                }

                item->bits = bits;
                item->bits[item->bit_count].name = field->name ? field->name : "";
                item->bits[item->bit_count].type_index = member.element;
                item->bits[item->bit_count].position = (uint64_t)member.bit_position + field->bit_offset;
                item->bits[item->bit_count].width = member.bit_size;
                item->bit_count++;
                continue;
            }

            size = type_size(gen, field->type, 0);

            if (size == 0) {
                /* void, zero length array, unknown: takes no room */
                gen->skipped_members++;
                continue;
            }

            item = items_add(gen, list);

            if (!item) {
                break;
            }

            item->kind = CC_ITEM_MEMBER;
            item->offset = (uint64_t)field->offset;
            item->size = size;
            item->name = field->name ? field->name : "";
            item->type_index = field->type;
            item->access = field->access;
        } else if (field->kind == XX_CTYPE_FIELD_BASE) {
            cc_udt *base = udt_of(gen, field->type);
            char name[32];

            if ((!base) || (base->size == 0) || udt_is_empty(gen, base, 0)) {
                continue;
            }

            item = items_add(gen, list);

            if (!item) {
                break;
            }

            snprintf(name, sizeof(name), "_base%u", base_count++);
            item->kind = CC_ITEM_MEMBER;
            item->role = 1;
            item->offset = (uint64_t)field->offset;
            item->size = base->size;
            item->name = xx_arena_strdup(&gen->arena, name);
            item->type_index = field->type;
            item->access = field->access;
        } else if ((field->kind == XX_CTYPE_FIELD_VBASE) && (!has_vbptr)) {
            /* The virtual base itself has no fixed place; the vbptr has */
            uint64_t size = type_size(gen, field->vbptr_type, 0);

            has_vbptr = true;
            vbptr_offset = field->vbptr_offset;
            item = items_add(gen, list);

            if (!item) {
                break;
            }

            item->kind = CC_ITEM_RAW;
            item->offset = (uint64_t)vbptr_offset;
            item->size = ((size == 4) || (size == 8)) ? size : gen->pointer_size;
            item->pointer_size = (uint32_t)item->size;
            item->name = "__vbptr";
            item->role = 2;
            item->access = XX_CTYPE_ACCESS_PUBLIC;
        } else if ((field->kind == XX_CTYPE_FIELD_VFUNCTAB) && (!has_vfptr)) {
            uint64_t size = type_size(gen, field->type, 0);

            has_vfptr = true;
            item = items_add(gen, list);

            if (!item) {
                break;
            }

            item->kind = CC_ITEM_RAW;
            item->offset = (uint64_t)field->offset;
            item->size = ((size == 4) || (size == 8)) ? size : gen->pointer_size;
            item->pointer_size = (uint32_t)item->size;
            item->name = "__vfptr";
            item->role = 2;
            item->access = XX_CTYPE_ACCESS_PUBLIC;
        }
    }

    /* An item that ends behind the type cannot be laid out: left out */
    {
        size_t kept = 0;

        for (i = 0; i < list->count; i++) {
            const cc_item *item = &list->items[i];
            if ((item->size <= UINT64_MAX - item->offset) &&
                (!udt->size || (item_end(item) <= udt->size))) {
                list->items[kept++] = list->items[i];
            } else {
                xx_mem_free(list->items[i].bits);
                gen->skipped_members++;
            }
        }

        list->count = kept;
    }

    /* The names point into the database arena: they live as long as the run */
    for (i = 0; i < list->count; i++) {
        size_t j;

        if (list->items[i].name && (list->items[i].kind == CC_ITEM_MEMBER)) {
            list->items[i].name = xx_arena_strdup(&gen->arena, list->items[i].name);
        }

        for (j = 0; j < list->items[i].bit_count; j++) {
            list->items[i].bits[j].name = xx_arena_strdup(&gen->arena, list->items[i].bits[j].name);
        }
    }

    (void)vbptr_offset;
}

/* Emission of one class body ------------------------------------------------------------------ */

typedef struct cc_body {
    cc_gen *gen;
    xx_buf_t *text;
    cc_names members; /* names inside the class (anonymous members included) */
    unsigned pad_count;
    uint8_t access; /* current access label (C++) */
    const char *class_ident;
    xx_buf_t checks; /* <macro>_CHECK lines of the members */
    const char *type_spelling;
    /* LANGUAGE_CLASSES, native layout: the compiler aligns, padding only where
     * the input needs more (pack = the class's #pragma pack or its alignment) */
    bool natural;
    uint64_t pack;
    bool no_offset_checks;
    /* LANGUAGE_CLASSES: the virtual methods written */
    cc_vfn *vfns;
    size_t vfn_count;
    size_t vfn_capacity;
} cc_body;

static const char *member_name(cc_body *body, const char *name)
{
    xx_buf_t text;
    size_t base_length;
    unsigned counter = 2;
    const char *result;

    xx_buf_init(&text);

    if (name && name[0]) {
        sanitize(name, &text);
    } else {
        xx_buf_append_str(&text, "_unnamed");
    }

    /* C++: a member cannot have the name of its class, and a type name
     * used as a member name changes its meaning */
    if (body->gen->cpp && (strcmp(xx_buf_cstr(&text), body->class_ident) == 0 || names_contains(&body->gen->globals, xx_buf_cstr(&text)))) {
        xx_buf_append_str(&text, "_m");
    }

    base_length = text.size;

    while (!text.failed && !names_insert(&body->members, xx_buf_cstr(&text))) {
        char suffix[16];

        if (body->members.failed) {
            body->gen->failed = true;
            break;
        }

        xx_buf_truncate(&text, base_length);
        snprintf(suffix, sizeof(suffix), "_%u", counter++);
        xx_buf_append_str(&text, suffix);
    }

    result = xx_arena_strdup(&body->gen->arena, xx_buf_cstr(&text));

    if (!result) {
        body->gen->failed = true;
        result = "_failed";
    }

    gen_buf_free(body->gen, &text);

    return result;
}

static void body_indent(cc_body *body, int level)
{
    xx_buf_append_fill(body->text, ' ', (size_t)level * 4);
}

static void body_access(cc_body *body, uint8_t access, int level)
{
    if ((!body->gen->cpp) || (level != 1) || (access == XX_CTYPE_ACCESS_NONE) || (access == body->access)) {
        return;
    }

    body->access = access;
    xx_buf_append_str(body->text, (access == XX_CTYPE_ACCESS_PRIVATE) ? "private:\n" : (access == XX_CTYPE_ACCESS_PROTECTED) ? "protected:\n" : "public:\n");
}

static void body_check_offset(cc_body *body, const char *name, uint64_t offset)
{
    cc_gen *gen = body->gen;

    if ((!gen->checks) || body->no_offset_checks) {
        return;
    }

    xx_buf_append_str(&body->checks, gen->macro_check);
    xx_buf_append_char(&body->checks, '(');
    xx_buf_append_str(&body->checks, gen->macro_offsetof);
    xx_buf_append_char(&body->checks, '(');
    xx_buf_append_str(&body->checks, body->type_spelling);
    xx_buf_append_str(&body->checks, ", ");
    xx_buf_append_str(&body->checks, name);
    xx_buf_append_str(&body->checks, ") == ");
    xx_buf_append_u64(&body->checks, offset);
    xx_buf_append_str(&body->checks, ", \"");
    xx_buf_append_str(&body->checks, body->class_ident);
    xx_buf_append_str(&body->checks, "::");
    xx_buf_append_str(&body->checks, name);
    xx_buf_append_str(&body->checks, "\")\n");
}

static void body_pad(cc_body *body, uint64_t size, int level)
{
    char name[32];

    if (!size) {
        return;
    }

    do {
        snprintf(name, sizeof(name), "_pad%u", body->pad_count++);
    } while (names_contains(&body->members, name));

    names_insert(&body->members, name);
    body_indent(body, level);
    xx_buf_append_str(body->text, "unsigned char ");
    xx_buf_append_str(body->text, name);
    xx_buf_append_char(body->text, '[');
    xx_buf_append_u64(body->text, size);
    xx_buf_append_str(body->text, "];\n");
}

static void append_dims(xx_buf_t *out, const cc_decl *decl)
{
    int i;

    for (i = 0; i < decl->dim_count; i++) {
        xx_buf_append_char(out, '[');
        xx_buf_append_u64(out, decl->dims[i]);
        xx_buf_append_char(out, ']');
    }
}

static void body_item(cc_body *body, const cc_item *item, int level, bool after_bits)
{
    cc_gen *gen = body->gen;

    if (item->kind == CC_ITEM_BITS) {
        uint64_t cursor = 0;
        size_t i;
        cc_decl unit;

        decl_init(&unit);
        render_type(gen, item->bits[0].type_index, &unit, 0);

        if (after_bits) {
            /* a new storage unit, even when the last one has room */
            body_indent(body, level);
            xx_buf_append_str(body->text, xx_buf_cstr(&unit.base));
            xx_buf_append_str(body->text, " : 0;\n");
        }

        for (i = 0; i < item->bit_count; i++) {
            const cc_bit *bit = &item->bits[i];
            cc_decl decl;

            decl_init(&decl);
            render_type(gen, bit->type_index, &decl, 0);

            if (bit->position > cursor) {
                body_indent(body, level);
                xx_buf_append_str(body->text, xx_buf_cstr(&decl.base));
                xx_buf_append_str(body->text, " : ");
                xx_buf_append_u64(body->text, bit->position - cursor);
                xx_buf_append_str(body->text, ";\n");
            }

            body_indent(body, level);
            xx_buf_append_str(body->text, xx_buf_cstr(&decl.base));
            xx_buf_append_char(body->text, ' ');
            xx_buf_append_str(body->text, member_name(body, bit->name));
            xx_buf_append_str(body->text, " : ");
            xx_buf_append_u64(body->text, bit->width);
            xx_buf_append_str(body->text, ";\n");
            cursor = bit->position + bit->width;
            decl_free(gen, &decl);
        }

        decl_free(gen, &unit);
        return;
    }

    if (item->kind == CC_ITEM_RAW) {
        const char *name = member_name(body, item->name);

        body_indent(body, level);

        if (gen->classes && (item->pointer_size == gen->pointer_size)) {
            xx_buf_append_str(body->text, "void *");
            xx_buf_append_str(body->text, name);
            xx_buf_append_str(body->text, ";\n");
        } else if (item->pointer_size == 4) {
            xx_buf_append_str(body->text, gen->macro_p32);
            xx_buf_append_str(body->text, "(void) ");
            xx_buf_append_str(body->text, name);
            xx_buf_append_str(body->text, ";\n");
        } else if (item->pointer_size == 8) {
            xx_buf_append_str(body->text, gen->macro_p64);
            xx_buf_append_str(body->text, "(void) ");
            xx_buf_append_str(body->text, name);
            xx_buf_append_str(body->text, ";\n");
        } else {
            xx_buf_append_str(body->text, "unsigned char ");
            xx_buf_append_str(body->text, name);
            xx_buf_append_char(body->text, '[');
            xx_buf_append_u64(body->text, item->size);
            xx_buf_append_str(body->text, "];\n");
        }

        body_check_offset(body, name, item->offset);
        return;
    }

    {
        cc_decl decl;
        const char *name = member_name(body, item->name);

        decl_init(&decl);

        if (item->opaque) {
            decl_bytes(&decl, item->size);
            gen->opaque_members++;
        } else {
            render_type(gen, item->type_index, &decl, 0);
        }

        body_indent(body, level);
        xx_buf_append_str(body->text, xx_buf_cstr(&decl.base));
        xx_buf_append_char(body->text, ' ');
        xx_buf_append_str(body->text, name);
        append_dims(body->text, &decl);
        xx_buf_append_str(body->text, ";\n");
        body_check_offset(body, name, item->offset);
        decl_free(gen, &decl);
    }
}

static uint64_t item_align(cc_gen *gen, const cc_item *item);
static uint64_t item_effective(cc_gen *gen, const cc_item *item, uint64_t p);

/* The padding before an item at cursor: all of the gap, or with the native
 * layout only what the compiler's alignment does not fill */
static uint64_t body_gap(cc_body *body, uint64_t cursor, const cc_item *item)
{
    uint64_t align;
    uint64_t natural;

    if (item->offset <= cursor) {
        return 0;
    }

    if (!body->natural) {
        return item->offset - cursor;
    }

    align = item_effective(body->gen, item, body->pack);
    natural = align ? ((cursor + align - 1) / align) * align : cursor;

    return (natural == item->offset) ? 0 : (item->offset - cursor);
}

/* A run of items that do not overlap, from `start` on: padding between them */
static void body_sequence(cc_body *body, cc_item **items, size_t count, uint64_t start, int level)
{
    uint64_t cursor = start;
    bool last_bits = false;
    size_t i;

    for (i = 0; i < count; i++) {
        const cc_item *item = items[i];

        if (item->offset > cursor) {
            uint64_t pad = body_gap(body, cursor, item);

            if (pad) {
                body_pad(body, pad, level);
                last_bits = false;
            }
        }

        body_item(body, item, level, last_bits && (item->kind == CC_ITEM_BITS));
        last_bits = (item->kind == CC_ITEM_BITS);
        cursor = item_end(item);
    }
}

/* Items that overlap (sorted): an anonymous union whose branches are
 * anonymous structs of items that do not overlap (first fit). With
 * is_union_body the branches are written straight into the union itself. */
static void body_union(cc_body *body, cc_item **items, size_t count, uint64_t group_offset, uint64_t union_size, int level, bool is_union_body)
{
    cc_gen *gen = body->gen;
    cc_item ***branches = NULL;
    size_t *branch_counts = NULL;
    uint64_t *branch_ends = NULL;
    size_t branch_count = 0;
    size_t i;
    int inner = is_union_body ? level : level + 1;
    uint64_t max_end = group_offset;

    branches = (cc_item ***)xx_mem_calloc(count ? count : 1, sizeof(cc_item **));
    branch_counts = (size_t *)xx_mem_calloc(count ? count : 1, sizeof(size_t));
    branch_ends = (uint64_t *)xx_mem_calloc(count ? count : 1, sizeof(uint64_t));

    if ((!branches) || (!branch_counts) || (!branch_ends)) {
        gen->failed = true;
        goto done;
    }

    for (i = 0; i < count; i++) {
        size_t b;

        for (b = 0; b < branch_count; b++) {
            if (branch_ends[b] <= items[i]->offset) {
                break;
            }
        }

        if (b == branch_count) {
            branches[b] = (cc_item **)xx_mem_calloc(count, sizeof(cc_item *));

            if (!branches[b]) {
                gen->failed = true;
                goto done;
            }

            branch_count++;
        }

        branches[b][branch_counts[b]++] = items[i];
        branch_ends[b] = item_end(items[i]);

        if (branch_ends[b] > max_end) {
            max_end = branch_ends[b];
        }
    }

    if (!is_union_body) {
        body_access(body, items[0]->access, level);
        body_indent(body, level);
        xx_buf_append_str(body->text, "union\n");
        body_indent(body, level);
        xx_buf_append_str(body->text, "{\n");
    }

    for (i = 0; i < branch_count; i++) {
        bool single = (branch_counts[i] == 1) && (branches[i][0]->offset == group_offset) && (branches[i][0]->kind != CC_ITEM_BITS);

        if (single) {
            body_item(body, branches[i][0], inner, false);
        } else {
            body_indent(body, inner);
            xx_buf_append_str(body->text, "struct\n");
            body_indent(body, inner);
            xx_buf_append_str(body->text, "{\n");
            body_sequence(body, branches[i], branch_counts[i], group_offset, inner + 1);
            body_indent(body, inner);
            xx_buf_append_str(body->text, "};\n");
        }
    }

    if (union_size > max_end - group_offset) {
        /* the union is bigger than its members (alignment, a member left out) */
        body_pad(body, union_size, inner);
    }

    if (!is_union_body) {
        body_indent(body, level);
        xx_buf_append_str(body->text, "};\n");
    }

done:
    for (i = 0; i < branch_count; i++) {
        xx_mem_free(branches[i]);
    }

    xx_mem_free(branches);
    xx_mem_free(branch_counts);
    xx_mem_free(branch_ends);
}

static const char *udt_keyword(const cc_gen *gen, const cc_udt *udt)
{
    if (udt->kind == XX_CTYPE_UNION) {
        return "union";
    }

    if (gen->cpp && (udt->kind == XX_CTYPE_CLASS)) {
        return "class";
    }

    return "struct";
}

static void write_udt(cc_gen *gen, cc_udt *udt, cc_items *list)
{
    cc_body body;
    xx_buf_t text;
    xx_buf_t spelling;
    cc_item **sorted = NULL;
    size_t i;

    memset(&body, 0, sizeof(body));
    xx_buf_init(&text);
    xx_buf_init(&spelling);
    xx_buf_init(&body.checks);
    body.gen = gen;
    body.text = &text;
    body.members.arena = &gen->arena;
    body.class_ident = udt->ident;
    /* The first member always gets a label: a class's default access would
     * not be touched by the "#define private public" of the checks */
    body.access = gen->cpp ? XX_CTYPE_ACCESS_NONE : XX_CTYPE_ACCESS_PUBLIC;
    udt_spelling(gen, udt, &spelling);
    body.type_spelling = xx_buf_cstr(&spelling);

    if (list->count) {
        qsort(list->items, list->count, sizeof(cc_item), compare_items);
        sorted = (cc_item **)xx_mem_alloc_array(list->count, sizeof(cc_item *));

        if (!sorted) {
            gen->failed = true;
            goto done;
        }

        for (i = 0; i < list->count; i++) {
            sorted[i] = &list->items[i];
        }
    }

    xx_buf_append_str(&text, udt_keyword(gen, udt));
    xx_buf_append_char(&text, ' ');
    xx_buf_append_str(&text, udt->ident);
    xx_buf_append_str(&text, "\n{\n");

    if (udt->kind == XX_CTYPE_UNION) {
        if (list->count) {
            body_union(&body, sorted, list->count, 0, udt->size, 1, true);
        } else {
            body_pad(&body, udt->size, 1);
        }
    } else {
        uint64_t cursor = 0;
        size_t group_start = 0;

        while (group_start < list->count) {
            uint64_t group_offset = sorted[group_start]->offset;
            uint64_t group_end = item_end(sorted[group_start]);
            size_t group_next = group_start + 1;

            while ((group_next < list->count) && (sorted[group_next]->offset < group_end)) {
                if (item_end(sorted[group_next]) > group_end) {
                    group_end = item_end(sorted[group_next]);
                }

                group_next++;
            }

            if (group_offset > cursor) {
                body_pad(&body, group_offset - cursor, 1);
            }

            if (group_next - group_start == 1) {
                bool after_bits =
                    (group_start > 0) && (sorted[group_start - 1]->kind == CC_ITEM_BITS) && (group_offset == cursor) && (sorted[group_start]->kind == CC_ITEM_BITS);

                body_access(&body, sorted[group_start]->access, 1);
                body_item(&body, sorted[group_start], 1, after_bits);
            } else {
                body_union(&body, sorted + group_start, group_next - group_start, group_offset, 0, 1, false);
            }

            cursor = (group_end > cursor) ? group_end : cursor;
            group_start = group_next;
        }

        if (udt->size > cursor) {
            body_pad(&body, udt->size - cursor, 1);
        } else if (udt->size < cursor) {
            xx_buf_append_str(&text, "    /* the members end behind the size of the type */\n");
        }
    }

    xx_buf_append_str(&text, "};\n");

    if (gen->checks) {
        xx_buf_append_str(&text, gen->macro_check);
        xx_buf_append_str(&text, "(sizeof(");
        xx_buf_append_str(&text, body.type_spelling);
        xx_buf_append_str(&text, ") == ");
        xx_buf_append_u64(&text, udt->size);
        xx_buf_append_str(&text, ", \"");
        xx_buf_append_str(&text, udt->ident);
        xx_buf_append_str(&text, "\")\n");
        xx_buf_append_str(&text, xx_buf_cstr(&body.checks));
    }

    xx_buf_append_char(&text, '\n');
    gen_write(gen, xx_buf_cstr(&text));
    gen->emitted++;

    if (gen->out.size >= CC_FLUSH_SIZE) {
        gen_flush(gen);
    }

done:
    if (text.failed || body.checks.failed || spelling.failed) {
        gen->failed = true;
    }

    xx_mem_free(sorted);
    gen_names_free(gen, &body.members);
    gen_buf_free(gen, &body.checks);
    gen_buf_free(gen, &spelling);
    gen_buf_free(gen, &text);
}


/* ==== LANGUAGE_CLASSES: source like class definitions ==========================================
 *
 * The same names, enums and dependency order as the compilable C++ header,
 * but each class is written the way its source declared it:
 *
 *  - real inheritance ("class D : public B, protected virtual V"), no
 *    _base / __vfptr / __vbptr members;
 *  - the methods: virtual / pure / static / const / volatile, constructors
 *    and destructors without a return type, operators by their C++ names,
 *    references, the parameter names of functions that have code, the
 *    vtable offset of a method that introduces a slot; static data members,
 *    with the value of a static const one; nested types as typedefs;
 *  - the compiler lays the class out (for the target), so members get
 *    no padding where its alignment puts them anyway: a #pragma pack is
 *    worked out per class from the offsets, and padding is only added where
 *    the input has more room than the alignment explains.
 *
 * A class whose offsets cannot come out of that (a base that is not native,
 * a vfptr the compiler would not make, members a pack cannot place) keeps
 * the layout by hand of the compilable header, its virtual methods written
 * as comments so the compiler adds no vfptr. */

static void append_enum_value(xx_buf_t *out, int64_t value, bool is_unsigned_value);


static uint64_t align_up_u64(uint64_t value, uint64_t align)
{
    uint64_t remainder = align > 1 ? value % align : 0;
    return remainder ? add_u64_sat(value, align - remainder) : value;
}

static uint64_t min_u64(uint64_t a, uint64_t b)
{
    return (a < b) ? a : b;
}

static uint64_t max_u64(uint64_t a, uint64_t b)
{
    return (a > b) ? a : b;
}

static uint64_t pow2_ceil(uint64_t value)
{
    uint64_t result = 1;

    while ((result < value) && (result < 256)) {
        result <<= 1;
    }

    return result;
}

/* ---- layout: the MSVC rules ---------------------------------------------------------
 *
 * Everything in this part reasons about what MSVC does with a class
 * definition (base placement, the vfptr, packing, alignas, empty bases,
 * vtordisp). It is the only part that assumes the layout ABI; an Itanium
 * implementation of the same decisions (different vfptr placement, no
 * vtordisp, different member pointers) goes next to it, behind the
 * abi check in xx_ctype_write_header(). */

/* Alignment of a type as this header spells it (byte arrays: 1) */
static uint64_t type_align(cc_gen *gen, uint32_t type_index, int depth)
{
    xx_ctype_type type = xx_ctype_get(gen->db, type_index);

    if (depth > CC_MAX_DEPTH) {
        return 1;
    }

    if (!type.is_valid) {
        return 1;
    }

    if (type.kind == XX_CTYPE_PRIMITIVE) {
        uint32_t bytes = 0;
        int64_t size;

        if (type.pointer_size) {
            return ((type.pointer_size == 4) || (type.pointer_size == 8)) ? type.pointer_size : 1;
        }

        primitive_name(gen, &type, &bytes);

        if (bytes) {
            return 1;
        }

        size = (int32_t)type.size;

        return (size > 0) ? pow2_ceil((uint64_t)size) : 1;
    }

    switch (type.kind) {
        case XX_CTYPE_MODIFIER:
        case XX_CTYPE_BITFIELD: return type_align(gen, type.element, depth + 1);
        case XX_CTYPE_POINTER:
        case XX_CTYPE_LVALUE_REFERENCE:
        case XX_CTYPE_RVALUE_REFERENCE: return ((type.size == 4) || (type.size == 8)) ? type.size : 1;
        case XX_CTYPE_MEMBER_POINTER_DATA:
        case XX_CTYPE_MEMBER_POINTER_FUNCTION: return 1;
        case XX_CTYPE_ARRAY: {
            uint64_t element_size = type_size(gen, type.element, depth + 1);

            if ((element_size == 0) || ((type.size % element_size) != 0)) {
                return 1;
            }

            return type_align(gen, type.element, depth + 1);
        }
        case XX_CTYPE_ENUM: {
            uint64_t size = type_size(gen, type_index, depth + 1);

            return size ? pow2_ceil(size) : 4;
        }
        default: break;
    }

    if (udt_kind(type.kind)) {
        cc_udt *udt = udt_of(gen, type_index);

        return (udt && udt->align) ? udt->align : 1;
    }

    return 1;
}

static uint64_t item_align(cc_gen *gen, const cc_item *item)
{
    if (item->kind == CC_ITEM_BITS) {
        return item->size ? pow2_ceil(item->size) : 1;
    }

    if (item->kind == CC_ITEM_RAW) {
        return item->pointer_size ? item->pointer_size : 1;
    }

    if (item->opaque) {
        return 1;
    }

    return type_align(gen, item->type_index, 0);
}

/* The alignment a type declares (alignas on a class it holds), 0 = none */
static uint64_t type_declared(cc_gen *gen, uint32_t type_index)
{
    cc_udt *udt = value_udt(gen, type_index);

    return (udt && (!udt->is_enum)) ? udt->declared : 0;
}

static uint64_t item_declared(cc_gen *gen, const cc_item *item)
{
    if ((item->kind != CC_ITEM_MEMBER) || item->opaque) {
        return 0;
    }

    return type_declared(gen, item->type_index);
}

/* The alignment the compiler gives an item under #pragma pack(p): the pack
 * lowers the natural one, never a declared one */
static uint64_t effective_align(uint64_t p, uint64_t natural, uint64_t declared)
{
    uint64_t align = min_u64(p, natural);

    return (declared > align) ? declared : align;
}

static uint64_t item_effective(cc_gen *gen, const cc_item *item, uint64_t p)
{
    return effective_align(p, item_align(gen, item), item_declared(gen, item));
}

/* What a class has besides its data */
typedef struct cc_base {
    cc_udt *udt;
    uint8_t access;
    uint8_t kind; /* 0 direct, 1 direct virtual, 2 indirect virtual */
    int64_t offset;
} cc_base;

typedef struct cc_fn {
    const char *name;
    uint32_t type_index; /* the member function type */
    bool is_pseudo;
    bool is_compiler_generated;
    uint8_t access;
    uint8_t property;
    int64_t vtable_offset;
    bool has_vtable_offset;
    const char *const *param_names;
    size_t param_name_count;
} cc_fn;

typedef struct cc_static {
    const char *name;
    uint32_t type_index;
    uint8_t access;
    bool has_value;
    int64_t value;
    bool value_is_signed;
} cc_static;

typedef struct cc_nested {
    const char *name;
    uint32_t type_index;
} cc_nested;

typedef struct cc_class {
    const char *input_name; /* the class's own name as the input has it ("ns::Foo<int>") */
    cc_base *bases;
    size_t base_count;
    cc_fn *fns;
    size_t fn_count;
    cc_static *statics;
    size_t static_count;
    cc_nested *nested;
    size_t nested_count;
    bool own_vfptr;
    int64_t vfptr_offset;
    bool has_vbptr;
    int64_t vbptr_offset;
    uint64_t vbptr_size;
    bool blocked; /* an override returns a class that is not complete yet */
    bool storage_destructor; /* Itanium fallback has a non-POD member in an overlap union */
} cc_class;

static void class_free(cc_class *cls)
{
    xx_mem_free(cls->bases);
    xx_mem_free(cls->fns);
    xx_mem_free(cls->statics);
    xx_mem_free(cls->nested);
    memset(cls, 0, sizeof(*cls));
}

static const char *arena_name(cc_gen *gen, const char *name)
{
    const char *copy = xx_arena_strdup(&gen->arena, name ? name : "");

    if (!copy) {
        gen->failed = true;
        return "";
    }

    return copy;
}

static void collect_class(cc_gen *gen, const cc_udt *udt, cc_class *cls)
{
    xx_ctype_type type = xx_ctype_get(gen->db, udt->index);
    xx_ctype_field_list fields;
    size_t fn_total = 0;
    size_t i;

    memset(cls, 0, sizeof(*cls));
    fields = xx_ctype_get_fields(&type);
    cls->input_name = arena_name(gen, type.name);

    for (i = 0; i < fields.count; i++) {
        if (fields.items[i].kind == XX_CTYPE_FIELD_METHOD) {
            fn_total++;
        } else if ((fields.items[i].kind == XX_CTYPE_FIELD_METHODS) && (fields.items[i].method_count > 0)) {
            fn_total += (size_t)fields.items[i].method_count;
        }
    }

    if (fields.count) {
        cls->bases = (cc_base *)xx_mem_calloc(fields.count, sizeof(cc_base));
        cls->statics = (cc_static *)xx_mem_calloc(fields.count, sizeof(cc_static));
        cls->nested = (cc_nested *)xx_mem_calloc(fields.count, sizeof(cc_nested));
    }

    if (fn_total) {
        cls->fns = (cc_fn *)xx_mem_calloc(fn_total, sizeof(cc_fn));
    }

    if (fields.count && ((!cls->bases) || (!cls->statics) || (!cls->nested) || (fn_total && (!cls->fns)))) {
        gen->failed = true;
        return;
    }

    for (i = 0; (i < fields.count) && (!gen->failed); i++) {
        const xx_ctype_field *field = &fields.items[i];

        if (field->kind == XX_CTYPE_FIELD_BASE) {
            cc_base *base = &cls->bases[cls->base_count++];

            base->udt = udt_of(gen, field->type);
            base->access = field->access;
            base->kind = 0;
            base->offset = field->offset;
        } else if ((field->kind == XX_CTYPE_FIELD_VBASE) || (field->kind == XX_CTYPE_FIELD_IVBASE)) {
            cc_base *base = &cls->bases[cls->base_count++];

            base->udt = udt_of(gen, field->type);
            base->access = field->access;
            base->kind = (field->kind == XX_CTYPE_FIELD_VBASE) ? 1 : 2;

            if (!cls->has_vbptr) {
                uint64_t size = type_size(gen, field->vbptr_type, 0);

                cls->has_vbptr = true;
                cls->vbptr_offset = field->vbptr_offset;
                cls->vbptr_size = ((size == 4) || (size == 8)) ? size : gen->pointer_size;
            }
        } else if (field->kind == XX_CTYPE_FIELD_VFUNCTAB) {
            if (!cls->own_vfptr) {
                cls->vfptr_offset = field->offset;
            }
            cls->own_vfptr = true;
        } else if ((field->kind == XX_CTYPE_FIELD_METHOD) && (cls->fn_count < fn_total)) {
            cc_fn *fn = &cls->fns[cls->fn_count++];

            fn->name = arena_name(gen, field->name);
            fn->type_index = field->type;
            fn->is_pseudo = field->is_pseudo;
            fn->is_compiler_generated = field->is_compiler_generated;
            fn->access = field->access;
            fn->property = field->property;
            fn->vtable_offset = field->vtable_offset;
            fn->has_vtable_offset = field->has_vtable_offset;
            fn->param_names = field->param_names;
            fn->param_name_count = field->param_name_count;
        } else if ((field->kind == XX_CTYPE_FIELD_METHODS) && (field->method_count > 0)) {
            const char *name = arena_name(gen, field->name);
            size_t j;

            for (j = 0; (j < field->method_count) && (cls->fn_count < fn_total); j++) {
                const xx_ctype_method *entry = &field->methods[j];
                cc_fn *fn = &cls->fns[cls->fn_count++];

                fn->name = name;
                fn->type_index = entry->type;
                fn->is_pseudo = entry->is_pseudo;
                fn->is_compiler_generated = entry->is_compiler_generated;
                fn->access = entry->access;
                fn->property = entry->property;
                fn->vtable_offset = entry->vtable_offset;
                fn->has_vtable_offset = entry->has_vtable_offset;
                fn->param_names = entry->param_names;
                fn->param_name_count = entry->param_name_count;
            }
        } else if (field->kind == XX_CTYPE_FIELD_STATIC && !(gen->itanium && field->is_compiler_generated)) {
            cc_static *member = &cls->statics[cls->static_count++];

            member->name = arena_name(gen, field->name);
            member->type_index = field->type;
            member->access = field->access;
            member->has_value = field->has_value;
            member->value = field->value;
            member->value_is_signed = field->value_is_signed;
        } else if (field->kind == XX_CTYPE_FIELD_NESTED) {
            cc_nested *nested = &cls->nested[cls->nested_count++];

            nested->name = arena_name(gen, field->name);
            nested->type_index = field->type;
        }
    }
}

/* ---- methods ------------------------------------------------------------------------------------ */

typedef enum cc_fn_kind {
    CC_FN_PLAIN = 0,
    CC_FN_CTOR,
    CC_FN_DTOR,
    CC_FN_CONVERSION,
    CC_FN_OPERATOR
} cc_fn_kind;

/* "ns::Foo<int, a::b>" -> "Foo" */
static void short_class_name(const char *name, xx_buf_t *out)
{
    const char *start = name;
    const char *cursor;
    int depth = 0;

    for (cursor = name; *cursor; cursor++) {
        if ((*cursor == '<') || (*cursor == '(')) {
            depth++;
        } else if (((*cursor == '>') || (*cursor == ')')) && (depth > 0)) {
            depth--;
        } else if ((depth == 0) && (cursor[0] == ':') && (cursor[1] == ':')) {
            start = cursor + 2;
            cursor++;
        }
    }

    if (*start == '<') {
        /* "<lambda_1234>", "<unnamed-tag>": the whole name */
        xx_buf_append_str(out, start);
        return;
    }

    for (cursor = start; *cursor && (*cursor != '<'); cursor++) {
        xx_buf_append_char(out, *cursor);
    }
}

static bool same_until_template(const char *name, const char *short_name)
{
    size_t length = strlen(short_name);

    if (short_name[0] == '<') {
        return strcmp(name, short_name) == 0;
    }

    return (length > 0) && (strncmp(name, short_name, length) == 0) && ((name[length] == 0) || (name[length] == '<'));
}

static bool is_plain_ident(const char *name)
{
    const char *cursor;

    if ((!name) || (!name[0]) || ((name[0] >= '0') && (name[0] <= '9'))) {
        return false;
    }

    for (cursor = name; *cursor; cursor++) {
        if (!is_ident_char(*cursor)) {
            return false;
        }
    }

    return !is_keyword(name);
}

static cc_fn_kind fn_kind(const char *class_short, const char *name)
{
    static const char *const symbols[] = {"+",  "-",  "*",  "/",  "%",  "^",  "&",  "|",  "~",  "!",  "=",  "<",  ">",  "+=", "-=",  "*=",  "/=", "%=", "^=",
                                          "&=", "|=", "<<", ">>", ">>=", "<<=", "==", "!=", "<=", ">=", "&&", "||", "++", "--", ",",  "->*", "->", "()", "[]", NULL};
    static const char *const words[] = {"new", "delete", "new[]", "delete[]", NULL};
    size_t i;

    if ((name[0] == '~') && same_until_template(name + 1, class_short)) {
        return CC_FN_DTOR;
    }

    if (same_until_template(name, class_short)) {
        return CC_FN_CTOR;
    }

    if ((strncmp(name, "operator", 8) == 0) && (!is_ident_char(name[8])) && name[8]) {
        const char *rest = name + 8;

        if (*rest == ' ') {
            while (*rest == ' ') {
                rest++;
            }

            for (i = 0; words[i]; i++) {
                if (strcmp(rest, words[i]) == 0) {
                    return CC_FN_OPERATOR;
                }
            }

            return (strncmp(rest, "co_await", 8) == 0) ? CC_FN_PLAIN : CC_FN_CONVERSION;
        }

        for (i = 0; symbols[i]; i++) {
            if (strcmp(rest, symbols[i]) == 0) {
                return CC_FN_OPERATOR;
            }
        }
    }

    return CC_FN_PLAIN;
}

/* Methods the compiler made up and that cannot be declared */
static bool fn_skipped(const cc_fn *fn)
{
    static const char *const prefixes[] = {"__vecDelDtor", "__delDtor", "__local_vftable_ctor_closure", "__autoclassinit", "__dflt_ctor_closure", "__copy_ctor_closure",
                                           "__vbaseDtor", "__vbaseDtor", NULL};
    size_t i;

    if ((fn->is_pseudo || fn->is_compiler_generated) || (fn->property == XX_CTYPE_MPROP_FRIEND) || (!fn->name[0]) || strchr(fn->name, '`')) {
        return true;
    }

    for (i = 0; prefixes[i]; i++) {
        if (strncmp(fn->name, prefixes[i], strlen(prefixes[i])) == 0) {
            return true;
        }
    }

    return false;
}

static bool fn_is_virtual(uint8_t property)
{
    return (property == XX_CTYPE_MPROP_VIRTUAL) || (property == XX_CTYPE_MPROP_INTRO) || (property == XX_CTYPE_MPROP_PUREVIRT) ||
           (property == XX_CTYPE_MPROP_PUREINTRO);
}

static bool fn_is_pure(uint8_t property)
{
    return (property == XX_CTYPE_MPROP_PUREVIRT) || (property == XX_CTYPE_MPROP_PUREINTRO);
}

static bool fn_is_intro(uint8_t property)
{
    return (property == XX_CTYPE_MPROP_INTRO) || (property == XX_CTYPE_MPROP_PUREINTRO);
}

/* The name a method is declared with */
static void fn_ident(cc_gen *gen, const cc_udt *udt, const char *class_short, const cc_fn *fn, cc_fn_kind kind, xx_buf_t *out)
{
    if (kind == CC_FN_CTOR) {
        xx_buf_append_str(out, udt->ident);
    } else if (kind == CC_FN_DTOR) {
        xx_buf_append_char(out, '~');
        xx_buf_append_str(out, udt->ident);
    } else if (kind == CC_FN_OPERATOR) {
        xx_buf_append_str(out, fn->name);
    } else if (kind == CC_FN_PLAIN) {
        if (is_plain_ident(fn->name)) {
            xx_buf_append_str(out, fn->name);
        } else {
            sanitize(fn->name, out);
        }

        /* a method named like a type of the header (or the class) would hide it */
        if (names_contains(&gen->globals, xx_buf_cstr(out)) || (strcmp(xx_buf_cstr(out), udt->ident) == 0)) {
            xx_buf_append_str(out, "_m");
        }
    }

    (void)class_short;
}

/* "T x" for a parameter or a static member: base, name, dimensions */
static void append_declarator(xx_buf_t *out, const cc_decl *decl, const char *name)
{
    xx_buf_append_str(out, xx_buf_cstr(&decl->base));

    if (name && name[0]) {
        size_t length = decl->base.size;

        if ((length == 0) || ((decl->base.data[length - 1] != '*') && (decl->base.data[length - 1] != '&'))) {
            xx_buf_append_char(out, ' ');
        }

        xx_buf_append_str(out, name);
    }

    append_dims(out, decl);
}

static const char *fn_calling_convention(xx_ctype_calling_convention value)
{
    switch (value) {
        case XX_CTYPE_CALL_FASTCALL: return "__fastcall ";
        case XX_CTYPE_CALL_STDCALL: return "__stdcall ";
        case XX_CTYPE_CALL_VECTORCALL: return "__vectorcall ";
        default: break;
    }

    return "";
}

static cc_udt *returned_udt(cc_gen *gen, uint32_t function_type);

/* Keep the original depth-first/base order and depth bound. A repeated node
 * only needs another visit if reached by a shorter path. With the fixed
 * depth bound this is O(vertices + edges), including a diamond DAG. */
static uint64_t next_walk(cc_gen *gen)
{
    size_t i;
    if (++gen->walk_generation == 0) {
        for (i = 0; i < gen->udt_count; i++) {
            gen->udts[i].walk_generation = 0;
        }
        gen->walk_generation = 1;
    }
    return gen->walk_generation;
}

static bool walk_visit(cc_udt *udt, uint64_t generation, unsigned depth)
{
    if (!udt || depth > CC_MAX_DEPTH ||
        (udt->walk_generation == generation && udt->walk_depth <= depth)) {
        return false;
    }
    udt->walk_generation = generation;
    udt->walk_depth = depth;
    return true;
}

/* A virtual method of a class or of its bases with this signature. */
static const cc_vfn *find_vfn_walk(cc_udt *udt, const char *key, uint64_t generation, unsigned depth)
{
    uint32_t i;

    if (!walk_visit(udt, generation, depth)) {
        return NULL;
    }

    for (i = 0; i < udt->vfn_count; i++) {
        if (strcmp(udt->vfns[i].key, key) == 0) {
            return &udt->vfns[i];
        }
    }

    for (i = 0; i < udt->base_count; i++) {
        const cc_vfn *found = find_vfn_walk(udt->bases[i], key, generation, depth + 1);

        if (found) {
            return found;
        }
    }

    return NULL;
}

static const cc_vfn *find_vfn(cc_gen *gen, cc_udt *udt, const char *key)
{
    return find_vfn_walk(udt, key, next_walk(gen), 0);
}

static bool derives_from_walk(cc_udt *derived, const cc_udt *base, uint64_t generation, unsigned depth)
{
    uint32_t i;

    if (!walk_visit(derived, generation, depth)) {
        return false;
    }

    if (derived == base) {
        return true;
    }

    for (i = 0; i < derived->base_count; i++) {
        if (derives_from_walk(derived->bases[i], base, generation, depth + 1)) {
            return true;
        }
    }

    return false;
}

static bool derives_from(cc_gen *gen, cc_udt *derived, const cc_udt *base)
{
    return derives_from_walk(derived, base, next_walk(gen), 0);
}

static void body_add_vfn(cc_body *body, const char *key, const char *ret, cc_udt *ret_udt, bool pure)
{
    cc_gen *gen = body->gen;

    if (body->vfn_count == body->vfn_capacity) {
        size_t capacity = body->vfn_capacity ? body->vfn_capacity * 2 : 16;
        cc_vfn *items = (cc_vfn *)xx_mem_realloc_array(body->vfns, capacity, sizeof(cc_vfn));

        if (!items) {
            gen->failed = true;
            return;
        }

        body->vfns = items;
        body->vfn_capacity = capacity;
    }

    body->vfns[body->vfn_count].key = arena_name(gen, key);
    body->vfns[body->vfn_count].ret = arena_name(gen, ret);
    body->vfns[body->vfn_count].ret_udt = ret_udt;
    body->vfns[body->vfn_count].pure = pure;
    body->vfn_count++;
}

static bool it_method_defaulted(cc_gen *gen, const cc_udt *udt, const cc_fn *fn, cc_fn_kind kind);

/* One method declaration into body->text; false when it is left out */
static bool write_fn(cc_body *body, const cc_udt *udt, const cc_class *cls, const char *class_short, const cc_fn *fn, bool native, cc_names *signatures)
{
    cc_gen *gen = body->gen;
    xx_ctype_type cv_type = xx_ctype_get(gen->db, fn->type_index);
    cc_fn_kind kind = fn_kind(class_short, fn->name);
    xx_ctype_u32_list args;
    xx_buf_t name;
    xx_buf_t params;
    xx_buf_t key;
    xx_buf_t line;
    xx_buf_t full;
    cc_decl ret;
    bool is_static;
    bool is_const = false;
    bool is_volatile = false;
    bool variadic = cv_type.variadic;
    size_t count;
    size_t i;
    const char *const *param_names = NULL;
    size_t param_name_count = 0;
    cc_names param_set;
    bool result = false;
    bool overrides = false; /* a base method of this signature is known */

    if ((!cv_type.is_valid) || (cv_type.kind != XX_CTYPE_MEMBER_FUNCTION && !(gen->itanium && cv_type.kind == XX_CTYPE_FUNCTION))) {
        return false;
    }

    memset(&args, 0, sizeof(args));
    memset(&param_set, 0, sizeof(param_set));
    param_set.arena = &gen->arena;
    xx_buf_init(&name);
    xx_buf_init(&params);
    xx_buf_init(&key);
    xx_buf_init(&line);
    xx_buf_init(&full);
    decl_init(&ret);

    is_static = (fn->property == XX_CTYPE_MPROP_STATIC) || (cv_type.this_type == 0);

    if ((!is_static) && (cv_type.this_type != 0)) {
        xx_ctype_type cv_this = xx_ctype_get(gen->db, cv_type.this_type);

        if (cv_this.is_valid && (cv_this.kind == XX_CTYPE_POINTER) && (cv_this.element != 0)) {
            xx_ctype_type cv_class = xx_ctype_get(gen->db, cv_this.element);

            if (cv_class.is_valid && (cv_class.kind == XX_CTYPE_MODIFIER)) {
                is_const = cv_class.is_const;
                is_volatile = cv_class.is_volatile;
            }
        }
    }

    gen->refs = true;
    fn_ident(gen, udt, class_short, fn, kind, &name);

    if (kind == CC_FN_CONVERSION) {
        render_type(gen, cv_type.element, &ret, 0);
        xx_buf_clear(&name);
        xx_buf_append_str(&name, "operator ");
        xx_buf_append_str(&name, xx_buf_cstr(&ret.base));
    } else if ((kind != CC_FN_CTOR) && (kind != CC_FN_DTOR)) {
        render_type(gen, cv_type.element, &ret, 0);

        if (ret.dim_count) {
            xx_buf_clear(&ret.base);
            xx_buf_append_str(&ret.base, "void *");
            ret.dim_count = 0;
        }
    }

    args = xx_ctype_get_args(&cv_type);
    count = args.count;

    if (fn->param_names) {
        if (fn->param_name_count == count) {
            param_names = fn->param_names;
        }
    }

    if (gen->has_symbols) {
        const xx_ctype_header_symbols *symbols = gen->options->symbols;

        xx_buf_append_str(&full, cls->input_name);
        xx_buf_append_str(&full, "::");
        xx_buf_append_str(&full, fn->name);

        if (!fn->param_names &&
            ((!symbols->params || !symbols->params(symbols->user, xx_buf_cstr(&full), fn->type_index, &param_names, &param_name_count)) || (param_name_count != count))) {
            param_names = NULL;
        }
    }

    xx_buf_append_str(&key, xx_buf_cstr(&name));
    xx_buf_append_char(&key, '(');

    for (i = 0; i < count; i++) {
        cc_decl arg;
        xx_buf_t arg_name;

        decl_init(&arg);
        xx_buf_init(&arg_name);
        render_type(gen, args.items[i], &arg, 0);

        if (arg.dim_count) {
            /* an array parameter is a pointer to its element */
            xx_buf_append_str(&arg.base, " *");
            arg.dim_count = 0;
        } else if (strcmp(xx_buf_cstr(&arg.base), "void") == 0) {
            xx_buf_clear(&arg.base);
            xx_buf_append_str(&arg.base, "void *");
        }

        if (param_names && param_names[i] && param_names[i][0]) {
            sanitize(param_names[i], &arg_name);

            /* a parameter named like a type of the header would hide it */
            if (names_contains(&gen->globals, xx_buf_cstr(&arg_name))) {
                xx_buf_append_str(&arg_name, "_p");
            }

            /* two parameters of one name, also after the renaming above */
            {
                size_t base_length = arg_name.size;
                unsigned counter = 2;

                while (!arg_name.failed && (!names_insert(&param_set, xx_buf_cstr(&arg_name))) && (!param_set.failed)) {
                    char suffix[16];

                    xx_buf_truncate(&arg_name, base_length);
                    snprintf(suffix, sizeof(suffix), "_%u", counter++);
                    xx_buf_append_str(&arg_name, suffix);
                }

                if (param_set.failed) {
                    gen->failed = true;
                }
            }
        }

        if (i) {
            xx_buf_append_str(&params, ", ");
            xx_buf_append_char(&key, ',');
        }

        append_declarator(&params, &arg, xx_buf_cstr(&arg_name));
        xx_buf_append_str(&key, xx_buf_cstr(&arg.base));
        gen_buf_free(gen, &arg_name);
        decl_free(gen, &arg);
    }

    gen->refs = false;

    if (variadic) {
        xx_buf_append_str(&params, count ? ", ..." : "...");
        xx_buf_append_str(&key, ",...");
    }

    xx_buf_append_char(&key, ')');

    if (is_const) {
        xx_buf_append_str(&key, " const");
    }

    if (is_volatile) {
        xx_buf_append_str(&key, " volatile");
    }

    /* An override returns what the method it overrides returns, or a class
     * derived from that. The input can have two copies of one type (header
     * names "_2", "_3"); the source had one, so the base's spelling wins. */
    if (native && fn_is_virtual(fn->property) && (!fn_is_intro(fn->property)) && ((kind == CC_FN_PLAIN) || (kind == CC_FN_OPERATOR))) {
        size_t b;

        for (b = 0; b < cls->base_count; b++) {
            const cc_vfn *found = (cls->bases[b].kind != 2) ? find_vfn(gen, cls->bases[b].udt, xx_buf_cstr(&key)) : NULL;

            if (found) {
                if (strcmp(found->ret, xx_buf_cstr(&ret.base)) != 0) {
                    cc_udt *mine = returned_udt(gen, fn->type_index);

                    if (!(mine && found->ret_udt && derives_from(gen, mine, found->ret_udt))) {
                        xx_buf_clear(&ret.base);
                        xx_buf_append_str(&ret.base, found->ret);
                    }
                }

                overrides = true;
                break;
            }
        }
    }

    /* two overloads the header spells alike (types folded to bytes, a
     * static and a member function, ...): the second one is a comment */
    if (!names_insert(signatures, xx_buf_cstr(&key))) {
        if (signatures->failed) {
            gen->failed = true;
            goto done;
        }

        body_indent(body, 1);
        xx_buf_append_str(body->text, "// ");
    } else {
        body_access(body, fn->access, 1);
        body_indent(body, 1);
        result = true;
    }

    if (is_static) {
        xx_buf_append_str(&line, "static ");
    }

    if (fn_is_virtual(fn->property)) {
        xx_buf_append_str(&line, native ? "virtual " : "/* virtual */ ");
    }

    if ((kind != CC_FN_CTOR) && (kind != CC_FN_DTOR) && (kind != CC_FN_CONVERSION)) {
        xx_buf_append_str(&line, xx_buf_cstr(&ret.base));
        xx_buf_append_char(&line, ' ');
    }

    xx_buf_append_str(&line, fn_calling_convention(cv_type.calling_convention));
    xx_buf_append_str(&line, xx_buf_cstr(&name));
    xx_buf_append_char(&line, '(');
    xx_buf_append_str(&line, xx_buf_cstr(&params));
    xx_buf_append_char(&line, ')');

    if (is_const) {
        xx_buf_append_str(&line, " const");
    }

    if (is_volatile) {
        xx_buf_append_str(&line, " volatile");
    }

    if (overrides) {
        /* only where the method it overrides is in the header: a signature
         * that differs from it (types the input has twice) would not compile */
        xx_buf_append_str(&line, " override");
    }

    if (fn_is_pure(fn->property)) {
        xx_buf_append_str(&line, native ? " = 0" : " /* = 0 */");
    }

    if (gen->itanium && native && !fn_is_pure(fn->property) && it_method_defaulted(gen, udt, fn, kind))
        xx_buf_append_str(&line, " = default");
    xx_buf_append_char(&line, ';');

    if (fn_is_intro(fn->property) && fn->has_vtable_offset) {
        char text[48];

        uint64_t magnitude = fn->vtable_offset < 0 ? UINT64_C(0) - (uint64_t)fn->vtable_offset : (uint64_t)fn->vtable_offset;
        snprintf(text, sizeof(text), " // vtable %c0x%llx", fn->vtable_offset < 0 ? '-' : '+', (unsigned long long)magnitude);
        xx_buf_append_str(&line, text);
    }

    if (gen->annotate && gen->has_symbols && full.size) {
        const xx_ctype_header_symbols *symbols = gen->options->symbols;
        uint64_t rva = 0;
        uint32_t size = 0;

        if (symbols->method_rva && symbols->method_rva(symbols->user, xx_buf_cstr(&full), fn->type_index, &rva, &size)) {
            char text[64];

            snprintf(text, sizeof(text), " // RVA 0x%llx Size 0x%x", (unsigned long long)rva, (unsigned)size);
            xx_buf_append_str(&line, text);
        }
    }

    xx_buf_append_str(body->text, xx_buf_cstr(&line));
    xx_buf_append_char(body->text, '\n');
    gen->methods++;

    if (result && native && fn_is_virtual(fn->property) && ((kind == CC_FN_PLAIN) || (kind == CC_FN_OPERATOR) || (gen->itanium && kind == CC_FN_CONVERSION))) {
        body_add_vfn(body, xx_buf_cstr(&key), xx_buf_cstr(&ret.base), returned_udt(gen, fn->type_index), fn_is_pure(fn->property));
    }

done:
    if (name.failed || params.failed || key.failed || line.failed || full.failed || ret.base.failed) {
        gen->failed = true;
    }

    gen->refs = false;
    gen_names_free(gen, &param_set);
    decl_free(gen, &ret);
    gen_buf_free(gen, &full);
    gen_buf_free(gen, &line);
    gen_buf_free(gen, &key);
    gen_buf_free(gen, &params);
    gen_buf_free(gen, &name);

    return result;
}

/* The type of a static const member as an integral constant: true and the
 * enum (or NULL) when an in-class initializer is allowed */
static bool const_integral(cc_gen *gen, uint32_t type_index, bool *is_unsigned, const cc_udt **enum_udt)
{
    bool is_const = false;
    int depth;

    *enum_udt = NULL;
    *is_unsigned = false;

    for (depth = 0; depth < CC_MAX_DEPTH; depth++) {
        xx_ctype_type type = xx_ctype_get(gen->db, type_index);

        if (!type.is_valid) {
            return false;
        }

        if (type.kind == XX_CTYPE_PRIMITIVE) {
            bool is_signed = false;
            uint32_t size = 0;

            if (type.pointer_size || (!integral_primitive(&type, &is_signed, &size))) {
                return false;
            }

            *is_unsigned = !is_signed;

            return is_const;
        }

        if (type.kind == XX_CTYPE_MODIFIER) {
            is_const = is_const || type.is_const;
            type_index = type.element;
        } else if (type.kind == XX_CTYPE_ENUM) {
            *enum_udt = udt_of(gen, type_index);

            return is_const && (*enum_udt != NULL);
        } else {
            return false;
        }
    }

    return false;
}

static void write_static(cc_body *body, const cc_class *cls, const cc_static *member)
{
    cc_gen *gen = body->gen;
    cc_decl decl;
    cc_udt *held = value_udt(gen, member->type_index);
    const char *name;

    if (held && held->abstract) {
        /* a static member of an abstract class does not compile */
        return;
    }

    decl_init(&decl);
    gen->refs = true;
    render_type(gen, member->type_index, &decl, 0);
    gen->refs = false;
    name = member_name(body, member->name);

    body_access(body, member->access, 1);
    body_indent(body, 1);
    xx_buf_append_str(body->text, "static ");
    append_declarator(body->text, &decl, name);

    if (member->has_value || gen->has_symbols) {
        const xx_ctype_header_symbols *symbols = gen->has_symbols ? gen->options->symbols : NULL;
        xx_buf_t full;
        int64_t value = member->value;
        xx_ctype_num_leaf leaf = member->has_value ? (member->value_is_signed ? XX_CTYPE_NUM_S64 : XX_CTYPE_NUM_U64) : XX_CTYPE_NUM_OTHER;

        xx_buf_init(&full);
        xx_buf_append_str(&full, cls->input_name);
        xx_buf_append_str(&full, "::");
        xx_buf_append_str(&full, member->name);

        if (member->has_value || (symbols && symbols->constant && symbols->constant(symbols->user, xx_buf_cstr(&full), &value, &leaf))) {
            bool is_unsigned = false;
            const cc_udt *enum_udt = NULL;
            bool leaf_unsigned = (leaf == XX_CTYPE_NUM_U16) || (leaf == XX_CTYPE_NUM_U32) || (leaf == XX_CTYPE_NUM_U64);

            if ((decl.dim_count == 0) && const_integral(gen, member->type_index, &is_unsigned, &enum_udt)) {
                xx_buf_append_str(body->text, " = ");

                if (enum_udt) {
                    xx_buf_append_char(body->text, '(');
                    xx_buf_append_str(body->text, enum_udt->ident);
                    xx_buf_append_char(body->text, ')');
                }

                append_enum_value(body->text, value, is_unsigned || leaf_unsigned);
                xx_buf_append_char(body->text, ';');
            } else {
                xx_buf_append_str(body->text, "; // = ");
                append_enum_value(body->text, value, leaf_unsigned);
            }
        } else {
            xx_buf_append_char(body->text, ';');
        }

        if (gen->annotate && symbols) {
            uint64_t rva = 0;
            uint64_t size = 0;

            if (symbols->data_rva && symbols->data_rva(symbols->user, xx_buf_cstr(&full), &rva, &size)) {
                char text[48];

                snprintf(text, sizeof(text), " // RVA 0x%llx", (unsigned long long)rva);
                xx_buf_append_str(body->text, text);
            }
        }

        if (full.failed) {
            gen->failed = true;
        }

        gen_buf_free(gen, &full);
    } else {
        xx_buf_append_char(body->text, ';');
    }

    xx_buf_append_char(body->text, '\n');
    decl_free(gen, &decl);
}

/* Nested types as typedefs, methods and static members: the part of a class
 * that takes no room. Their names are reserved before the data members get
 * theirs. */
static void write_class_members(cc_body *body, const cc_udt *udt, const cc_class *cls, bool native, bool placeholder, bool needs_dtor)
{
    cc_gen *gen = body->gen;
    cc_names signatures;
    xx_buf_t class_short;
    size_t i;

    memset(&signatures, 0, sizeof(signatures));
    signatures.arena = &gen->arena;
    xx_buf_init(&class_short);
    short_class_name(cls->input_name, &class_short);
    if (gen->itanium && !native && cls->storage_destructor) needs_dtor = true;

    /* the method names first: overloads share theirs, data members do not */
    for (i = 0; i < cls->fn_count; i++) {
        const cc_fn *fn = &cls->fns[i];

        if (!fn_skipped(fn)) {
            cc_fn_kind kind = fn_kind(xx_buf_cstr(&class_short), fn->name);
            xx_buf_t name;

            if ((kind == CC_FN_PLAIN) || (kind == CC_FN_CTOR)) {
                xx_buf_init(&name);
                fn_ident(gen, udt, xx_buf_cstr(&class_short), fn, kind, &name);
                names_insert(&body->members, xx_buf_cstr(&name));
                gen_buf_free(gen, &name);
            }
        }
    }

    for (i = 0; i < cls->nested_count; i++) {
        const cc_nested *nested = &cls->nested[i];
        cc_decl target;
        xx_buf_t name;

        /* a nested class or enum by its header name, any other type (a
         * nested typedef of int, of a pointer, ...) as the header spells it */
        decl_init(&target);
        gen->refs = true;
        render_type(gen, nested->type_index, &target, 0);
        gen->refs = false;
        xx_buf_init(&name);
        sanitize(nested->name, &name);

        /* only a name nothing else uses: a typedef must not hide a type of
         * the header (the class body spells every type by its header name) */
        if (target.ok && (strcmp(xx_buf_cstr(&name), xx_buf_cstr(&target.base)) != 0) && (strcmp(xx_buf_cstr(&name), udt->ident) != 0) &&
            (!names_contains(&gen->globals, xx_buf_cstr(&name))) && names_insert(&body->members, xx_buf_cstr(&name))) {
            body_access(body, XX_CTYPE_ACCESS_PUBLIC, 1);
            body_indent(body, 1);
            xx_buf_append_str(body->text, "typedef ");
            append_declarator(body->text, &target, xx_buf_cstr(&name));
            xx_buf_append_str(body->text, ";\n");
        }

        decl_free(gen, &target);
        gen_buf_free(gen, &name);
    }

    if (placeholder) {
        names_insert(&body->members, gen->ident_vfptr);
        body_access(body, XX_CTYPE_ACCESS_PUBLIC, 1);
        body_indent(body, 1);
        xx_buf_append_str(body->text, "virtual void ");
        xx_buf_append_str(body->text, gen->ident_vfptr);
        xx_buf_append_str(body->text, "(); // the class has a vfptr of its own, but no method that introduces it is known\n");
    }

    for (i = 0; (i < cls->fn_count) && (!gen->failed); i++) {
        if (!fn_skipped(&cls->fns[i])) {
            write_fn(body, udt, cls, xx_buf_cstr(&class_short), &cls->fns[i], native, &signatures);

            if (fn_kind(xx_buf_cstr(&class_short), cls->fns[i].name) == CC_FN_DTOR) {
                needs_dtor = false;
            }
        }
    }

    if (needs_dtor) {
        /* the implicit destructor of a class with an anonymous union of
         * members that have one is deleted, and a deleted destructor cannot
         * override the virtual one of a base */
        body_access(body, XX_CTYPE_ACCESS_PUBLIC, 1);
        body_indent(body, 1);
        xx_buf_append_char(body->text, '~');
        xx_buf_append_str(body->text, udt->ident);
        xx_buf_append_str(body->text, "(); // not in the ");
        xx_buf_append_str(body->text, gen->options->input_format_name ? gen->options->input_format_name : "input");
        xx_buf_append_str(body->text, ": keeps the destructor of a class with an anonymous union\n");
    }

    for (i = 0; (i < cls->static_count) && (!gen->failed); i++) {
        write_static(body, cls, &cls->statics[i]);
    }

    if (signatures.failed || class_short.failed) {
        gen->failed = true;
    }

    gen_names_free(gen, &signatures);
    gen_buf_free(gen, &class_short);
}


/* MSVC rules are kept together, alongside where another ABI can be added. */
#include "xx_ctype_header_msvc.inc"
#include "xx_ctype_header_itanium.inc"

/* The class a method returns a pointer or a reference to, or NULL */
static cc_udt *returned_udt(cc_gen *gen, uint32_t function_type)
{
    xx_ctype_type cv_type = xx_ctype_get(gen->db, function_type);
    uint32_t type_index;
    int depth;

    if ((!cv_type.is_valid) || (cv_type.kind != XX_CTYPE_MEMBER_FUNCTION)) {
        return NULL;
    }

    type_index = cv_type.element;

    for (depth = 0; depth < CC_MAX_DEPTH; depth++) {
        xx_ctype_type cv_part = xx_ctype_get(gen->db, type_index);

        if (!cv_part.is_valid) {
            return NULL;
        }

        if (cv_part.kind == XX_CTYPE_PRIMITIVE) {
            return NULL;
        }

        if ((cv_part.kind == XX_CTYPE_MODIFIER) ||
            ((depth == 0) && ((cv_part.kind == XX_CTYPE_POINTER) || (cv_part.kind == XX_CTYPE_LVALUE_REFERENCE) || (cv_part.kind == XX_CTYPE_RVALUE_REFERENCE)))) {
            type_index = cv_part.element;
        } else if (udt_kind(cv_part.kind)) {
            return (depth > 0) ? udt_of(gen, type_index) : NULL;
        } else {
            return NULL;
        }
    }

    return NULL;
}

/* Emits the bases and the types a class holds by value, then the class */
static void emit_class(cc_gen *gen, cc_udt *udt, int depth)
{
    cc_items list;
    cc_class cls;
    size_t i;

    if ((udt->state != 0) || udt->is_enum || gen->failed) {
        return;
    }

    if ((!udt->defined) || (udt->size == 0)) {
        udt->state = 2; /* only declared */
        return;
    }

    udt->state = 1;
    collect_class(gen, udt, &cls);
    if (gen->failed) {
        class_free(&cls);
        return;
    }

    for (i = 0; i < cls.base_count; i++) {
        if (cls.bases[i].udt && (cls.bases[i].udt->state == 0) && (depth < CC_MAX_EMIT_DEPTH)) {
            emit_udt(gen, cls.bases[i].udt, depth + 1);
        }
    }

    /* an override may return a pointer / reference to a class derived from
     * what the base's method returns (covariant): that class has to be
     * complete before this one */
    for (i = 0; i < cls.fn_count; i++) {
        const cc_fn *fn = &cls.fns[i];
        cc_udt *returned;

        if (fn_skipped(fn) || ((fn->property != XX_CTYPE_MPROP_VIRTUAL) && (fn->property != XX_CTYPE_MPROP_PUREVIRT))) {
            continue;
        }

        returned = returned_udt(gen, fn->type_index);

        if (returned && (returned != udt) && (!returned->is_enum)) {
            if ((returned->state == 0) && (depth < CC_MAX_EMIT_DEPTH)) {
                emit_udt(gen, returned, depth + 1);
            }

            /* still being written (a ring): the override is written with
             * the return type of the method it overrides (write_fn) */
        }
    }

    memset(&list, 0, sizeof(list));
    collect_items(gen, udt, &list);

    for (i = 0; i < list.count; i++) {
        cc_item *item = &list.items[i];

        if (item->kind == CC_ITEM_MEMBER) {
            cc_udt *held = value_udt(gen, item->type_index);

            if (held && (!held->is_enum)) {
                if ((held->state == 0) && (depth < CC_MAX_EMIT_DEPTH)) {
                    emit_udt(gen, held, depth + 1);
                }

                if ((held->state != 2) || held->abstract) {
                    /* a ring of types holding each other, or an abstract class: bytes here */
                    item->opaque = true;
                }
            }
        }
    }

    if (!gen->failed) {
        if (gen->itanium) it_write_class(gen, udt, &list, &cls);
        else write_class(gen, udt, &list, &cls);
    }
    items_free(&list);
    class_free(&cls);
    udt->state = 2;
}

/* Emits the types this one holds by value, then this one */
static void emit_udt(cc_gen *gen, cc_udt *udt, int depth)
{
    cc_items list;
    size_t i;

    if (gen->classes) {
        emit_class(gen, udt, depth);
        return;
    }

    if ((udt->state != 0) || udt->is_enum || gen->failed) {
        return;
    }

    if ((!udt->defined) || (udt->size == 0)) {
        udt->state = 2; /* only declared */
        return;
    }

    udt->state = 1;
    memset(&list, 0, sizeof(list));
    collect_items(gen, udt, &list);

    for (i = 0; i < list.count; i++) {
        cc_item *item = &list.items[i];

        if (item->kind == CC_ITEM_MEMBER) {
            cc_udt *held = value_udt(gen, item->type_index);

            if (held && (!held->is_enum)) {
                if ((held->state == 0) && (depth < CC_MAX_EMIT_DEPTH)) {
                    emit_udt(gen, held, depth + 1);
                }

                if (held->state != 2) {
                    /* a ring of types holding each other: bytes here */
                    item->opaque = true;
                }
            }
        }
    }

    if (!gen->failed) {
        write_udt(gen, udt, &list);
    }
    items_free(&list);
    udt->state = 2;
}

/* ---- enums --------------------------------------------------------------------------------------- */

static void append_enum_value(xx_buf_t *out, int64_t value, bool is_unsigned_value)
{
    char text[48];

    if (is_unsigned_value && (value < 0)) {
        snprintf(text, sizeof(text), "0x%llXull", (unsigned long long)value);
    } else if (value == INT64_MIN) {
        snprintf(text, sizeof(text), "(-9223372036854775807ll - 1)");
    } else if ((value > 2147483647LL) || (value < -2147483647LL - 1)) {
        snprintf(text, sizeof(text), "%lldll", (long long)value);
    } else {
        snprintf(text, sizeof(text), "%lld", (long long)value);
    }

    xx_buf_append_str(out, text);
}

static void write_enum(cc_gen *gen, cc_udt *udt, cc_names *enumerators)
{
    xx_ctype_type type = xx_ctype_get(gen->db, udt->index);
    xx_ctype_field_list fields;
    xx_buf_t text;
    xx_buf_t underlying;
    cc_decl decl;
    bool is_signed = false;
    uint32_t underlying_size = 0;
    uint32_t underlying_index = type.element;
    size_t i;
    bool enum_class = false;
    size_t value_count = 0;
    bool underlying_valid = false;
    int underlying_depth;

    fields = xx_ctype_get_fields(&type);
    xx_buf_init(&text);
    xx_buf_init(&underlying);
    decl_init(&decl);

    /* The underlying type: an integer type of the enum's size */
    for (underlying_depth = 0; underlying_depth < CC_MAX_DEPTH; underlying_depth++) {
        xx_ctype_type cv_under = xx_ctype_get(gen->db, underlying_index);

        if (cv_under.is_valid && cv_under.kind == XX_CTYPE_PRIMITIVE) {
            underlying_valid = true;
            break;
        }
        if (!cv_under.is_valid || ((cv_under.kind != XX_CTYPE_MODIFIER) && (cv_under.kind != XX_CTYPE_ENUM))) {
            break;
        }

        underlying_index = cv_under.element;
    }

    if ((!underlying_valid) || (xx_ctype_get(gen->db, underlying_index).pointer_size != 0) ||
        (!integral_primitive(xx_ctype_find(gen->db, underlying_index), &is_signed, &underlying_size))) {
        /* by size */
        is_signed = true;
        underlying_size = (uint32_t)(udt->size ? udt->size : 4);
        xx_buf_append_str(&underlying, (underlying_size == 1) ? "signed char" : (underlying_size == 2) ? "short" : (underlying_size == 8) ? "long long" : "int");
    } else {
        render_type(gen, underlying_index, &decl, 0);
        xx_buf_append_str(&underlying, xx_buf_cstr(&decl.base));

        if ((!gen->cpp) && (strcmp(xx_buf_cstr(&underlying), "_Bool") == 0)) {
            xx_buf_clear(&underlying);
            xx_buf_append_str(&underlying, "unsigned char");
        }
    }

    if (!udt->defined) {
        fields.count = 0;
    }

    for (i = 0; i < fields.count; i++) {
        if (fields.items[i].kind == XX_CTYPE_FIELD_ENUMERATE) {
            xx_buf_t name;

            xx_buf_init(&name);
            sanitize(fields.items[i].name, &name);

            if (names_contains(enumerators, xx_buf_cstr(&name)) || names_contains(&gen->globals, xx_buf_cstr(&name))) {
                enum_class = true;
            }

            gen_buf_free(gen, &name);
            value_count++;
        }
    }

    if (gen->cpp && (type.is_scoped || enum_class)) {
        udt->enum_class = true;
    }

    if (!gen->cpp) {
        xx_buf_append_str(&text, "typedef ");
        xx_buf_append_str(&text, xx_buf_cstr(&underlying));
        xx_buf_append_char(&text, ' ');
        xx_buf_append_str(&text, udt->ident);
        xx_buf_append_str(&text, ";\n");
    }

    if (gen->cpp || value_count) {
        cc_names local;

        memset(&local, 0, sizeof(local));
        local.arena = &gen->arena;

        xx_buf_append_str(&text, udt->enum_class ? "enum class " : "enum ");
        xx_buf_append_str(&text, udt->ident);

        if (gen->cpp) {
            xx_buf_append_str(&text, " : ");
            xx_buf_append_str(&text, xx_buf_cstr(&underlying));
        }

        xx_buf_append_str(&text, "\n{\n");

        for (i = 0; i < fields.count; i++) {
            const xx_ctype_field *field = &fields.items[i];
            xx_buf_t name;
            bool is_unsigned_leaf;
            int64_t value = field->value;
            bool fits;

            if (field->kind != XX_CTYPE_FIELD_ENUMERATE) {
                continue;
            }

            xx_buf_init(&name);
            sanitize(field->name, &name);

            /* A name used twice: C gets the enum name in front */
            if ((!udt->enum_class) && (names_contains(enumerators, xx_buf_cstr(&name)) || names_contains(&gen->globals, xx_buf_cstr(&name)))) {
                xx_buf_t prefixed;

                xx_buf_init(&prefixed);
                xx_buf_append_str(&prefixed, udt->ident);
                xx_buf_append_str(&prefixed, "__");
                xx_buf_append_str(&prefixed, xx_buf_cstr(&name));
                xx_buf_clear(&name);
                xx_buf_append_str(&name, xx_buf_cstr(&prefixed));
                gen_buf_free(gen, &prefixed);
            }

            {
                size_t base_length = name.size;
                unsigned counter = 2;
                cc_names *set = udt->enum_class ? &local : enumerators;

                while (!name.failed && (names_contains(set, xx_buf_cstr(&name)) || ((!udt->enum_class) && names_contains(&gen->globals, xx_buf_cstr(&name))))) {
                    char suffix[16];

                    xx_buf_truncate(&name, base_length);
                    snprintf(suffix, sizeof(suffix), "_%u", counter++);
                    xx_buf_append_str(&name, suffix);
                }

                names_insert(set, xx_buf_cstr(&name));
            }

            is_unsigned_leaf = (field->value_leaf == XX_CTYPE_NUM_U8) || (field->value_leaf == XX_CTYPE_NUM_U16) || (field->value_leaf == XX_CTYPE_NUM_U32) || (field->value_leaf == XX_CTYPE_NUM_U64) ||
                               (field->value_leaf == XX_CTYPE_NUM_SMALL);

            if (field->value_leaf == XX_CTYPE_NUM_U8) {
                value = (int64_t)(uint8_t)value;
            } else if (field->value_leaf == XX_CTYPE_NUM_SMALL) {
                value = (int64_t)(uint16_t)value;
            } else if (field->value_leaf == XX_CTYPE_NUM_U16) {
                value = (int64_t)(uint16_t)value;
            } else if (field->value_leaf == XX_CTYPE_NUM_U32) {
                value = (int64_t)(uint32_t)value;
            }

            /* Does it fit the underlying type? */
            if (gen->cpp) {
                if (is_signed) {
                    int64_t low = (underlying_size >= 8) ? INT64_MIN : -((int64_t)1 << (underlying_size * 8 - 1));
                    int64_t high = (underlying_size >= 8) ? INT64_MAX : (((int64_t)1 << (underlying_size * 8 - 1)) - 1);

                    fits = (!(is_unsigned_leaf && value < 0)) && (value >= low) && (value <= high);
                } else {
                    uint64_t high = (underlying_size >= 8) ? UINT64_MAX : (((uint64_t)1 << (underlying_size * 8)) - 1);

                    fits = (is_unsigned_leaf || (value >= 0)) && ((uint64_t)value <= high);
                }
            } else {
                fits = (!(is_unsigned_leaf && value < 0)) && (value >= -2147483647LL - 1) && (value <= 2147483647LL);
            }

            xx_buf_append_str(&text, "    ");
            xx_buf_append_str(&text, xx_buf_cstr(&name));
            xx_buf_append_str(&text, " = ");

            if (!fits) {
                /* wraps the way the compiler stores it */
                xx_buf_append_char(&text, '(');
                xx_buf_append_str(&text, gen->cpp ? xx_buf_cstr(&underlying) : "int");
                xx_buf_append_char(&text, ')');
            }

            append_enum_value(&text, value, is_unsigned_leaf);
            xx_buf_append_str(&text, ",\n");
            gen_buf_free(gen, &name);
        }

        xx_buf_append_str(&text, "};\n");
        gen_names_free(gen, &local);
    }

    if (gen->checks) {
        xx_buf_append_str(&text, gen->macro_check);
        xx_buf_append_str(&text, "(sizeof(");
        xx_buf_append_str(&text, udt->ident);
        xx_buf_append_str(&text, ") == ");
        xx_buf_append_u64(&text, udt->size);
        xx_buf_append_str(&text, ", \"");
        xx_buf_append_str(&text, udt->ident);
        xx_buf_append_str(&text, "\")\n");
    }

    xx_buf_append_char(&text, '\n');
    gen_write(gen, xx_buf_cstr(&text));
    gen->emitted++;

    if (text.failed || underlying.failed) {
        gen->failed = true;
    }

    decl_free(gen, &decl);
    gen_buf_free(gen, &text);
    gen_buf_free(gen, &underlying);
    udt->state = 2;
}
/* ---- the header ------------------------------------------------------------------------------------ */

/* Substitute naming tokens in fixed preamble templates; no format-specific text. */
static void write_template(cc_gen *gen, const char *text)
{
    const char *cursor = text;
    const char *macro = gen->options->names.macro_prefix ? gen->options->names.macro_prefix : "XX_CTYPE";
    const char *ident = gen->options->names.ident_prefix ? gen->options->names.ident_prefix : "xx_ctype";

    while (cursor && *cursor) {
        if (strncmp(cursor, "@MACRO@", 7) == 0) {
            gen_write(gen, macro);
            cursor += 7;
        } else if (strncmp(cursor, "@IDENT@", 7) == 0) {
            gen_write(gen, ident);
            cursor += 7;
        } else {
            xx_buf_append_char(&gen->out, *cursor++);
        }
    }
}

static void write_preamble(cc_gen *gen, const xx_ctype_header_options *options)
{
    const char *guard = options->guard;
    xx_buf_t derived;
    xx_buf_init(&derived);
    if ((!guard || !guard[0]) && options->file_name && options->file_name[0]) {
        const char *cursor = options->file_name;
        const char *base = cursor;
        const char *dot;
        for (; *cursor; cursor++) {
            if (*cursor == '/' || *cursor == '\\') {
                base = cursor + 1;
            }
        }
        dot = strrchr(base, '.');
        xx_buf_append_str(&derived, options->names.macro_prefix ? options->names.macro_prefix : "XX_CTYPE");
        xx_buf_append_char(&derived, '_');
        for (cursor = base; *cursor && cursor != dot; cursor++) {
            char value = *cursor;
            if (value >= 'a' && value <= 'z') {
                value = (char)(value - 'a' + 'A');
            }
            xx_buf_append_char(&derived, is_ident_char(value) ? value : '_');
        }
        xx_buf_append_str(&derived, "_H");
        guard = xx_buf_cstr(&derived);
    }
    if (guard && guard[0]) {
        gen_write(gen, "#ifndef ");
        gen_write(gen, guard);
        gen_write(gen, "\n#define ");
        gen_write(gen, guard);
        gen_write(gen, "\n\n");
    }
    gen_write(gen, "// File generated by ");
    gen_write(gen, options->generator_name ? options->generator_name : "xx_ctype");
    gen_write(gen, " ");
    gen_write(gen, options->generator_version ? options->generator_version : "");
    gen_write(gen, gen->classes ? " (C++ class definitions)\n" : gen->cpp ? " (compilable C++ header)\n" : " (compilable C header)\n");
    if (options->identity && options->identity[0]) {
        gen_write(gen, "// ");
        gen_write(gen, options->identity);
    }
    if (options->preamble) {
        write_template(gen, options->preamble);
    } else {
        gen_write(gen, "\n\n");
    }
    write_template(gen,
              "#ifndef @MACRO@_P32\n"
              "#if defined(_WIN64) || defined(__LP64__) || defined(_LP64) || defined(__x86_64__) || defined(__aarch64__)\n"
              "#define @MACRO@_P32(T) unsigned int\n"
              "#define @MACRO@_P64(T) T *\n"
              "#else\n"
              "#define @MACRO@_P32(T) T *\n"
              "#define @MACRO@_P64(T) unsigned long long\n"
              "#endif\n"
              "#endif\n\n");

    if (gen->checks) {
        /* No <stddef.h>: the CRT headers would bring their own definitions
         * of types the PDB has too (__crt_locale_pointers, _Mbstatet, ...) */
        write_template(gen,
                  "#ifdef @MACRO@_LAYOUT_CHECKS\n"
                  "#if defined(__cplusplus) || defined(__GNUC__) || defined(__clang__)\n"
                  "#define @MACRO@_OFFSETOF(T, m) __builtin_offsetof(T, m)\n"
                  "#else\n"
                  "#define @MACRO@_OFFSETOF(T, m) ((unsigned long long)&(((T *)0)->m))\n"
                  "#endif\n");

        if (gen->cpp) {
            write_template(gen,
                      "// offsetof of a private member: the checks see every member as public\n"
                      "#define private public\n"
                      "#define protected public\n"
                      "#define @MACRO@_CHECK(condition, text) static_assert(condition, text);\n");
        } else {
            write_template(gen, "#define @MACRO@_CHECK(condition, text) _Static_assert(condition, text);\n");
        }

        write_template(gen,
                  "#else\n"
                  "#define @MACRO@_CHECK(condition, text)\n"
                  "#endif\n\n");
    }

    if (!gen->classes) {
        write_template(gen, "#pragma pack(push, 1)\n\n");
    } else if (!gen->itanium) {
        gen_write(gen, "// Bytes in front of a base that the ");
        gen_write(gen, options->input_format_name ? options->input_format_name : "input");
        write_template(gen,
                  " places later than its alignment explains\n"
                  "template <unsigned long long N, unsigned K> struct @IDENT@_gap\n"
                  "{\n"
                  "    unsigned char _@IDENT@_gap[N];\n"
                  "};\n\n");
    }

    if (derived.failed) {
        gen->failed = true;
    }
    gen_buf_free(gen, &derived);
}

static bool add_udt(cc_gen *gen, uint32_t type_index, const xx_ctype_type *cv_type, int32_t *slot)
{
    cc_udt *udt;

    if (gen->udt_count == gen->udt_capacity) {
        size_t capacity;
        if (gen->udt_capacity > SIZE_MAX / 2 || gen->udt_count >= INT32_MAX) {
            gen->failed = true;
            return false;
        }
        capacity = gen->udt_capacity ? gen->udt_capacity * 2 : 1024;
        cc_udt *udts = (cc_udt *)xx_mem_realloc_array(gen->udts, capacity, sizeof(cc_udt));

        if (!udts) {
            gen->failed = true;
            return false;
        }

        gen->udts = udts;
        gen->udt_capacity = capacity;
    }

    udt = &gen->udts[gen->udt_count];
    memset(udt, 0, sizeof(*udt));
    udt->index = type_index;
    udt->kind = cv_type->kind;
    udt->is_enum = (cv_type->kind == XX_CTYPE_ENUM);
    udt->defined = !cv_type->is_forward_ref;
    *slot = (int32_t)gen->udt_count;
    gen->udt_count++;

    return true;
}

bool xx_ctype_write_header(const xx_ctype_db *db, xx_io_device *device, const uint32_t *ids, size_t count, const xx_ctype_header_options *options)
{
    cc_gen gen;
    size_t record_index;
    size_t range;
    size_t i;
    cc_names enumerators;
    bool result;

    if (!db || !device || !options || (count && !ids) || db->arena.failed ||
        (options->abi != XX_CTYPE_ABI_MSVC && options->abi != XX_CTYPE_ABI_ITANIUM) ||
        (options->language != XX_CTYPE_LANGUAGE_C && options->language != XX_CTYPE_LANGUAGE_CPP && options->language != XX_CTYPE_LANGUAGE_CLASSES)) {
        return false;
    }
    if (options->cancelled && options->cancelled(options->callback_user)) {
        return false;
    }
    memset(&gen, 0, sizeof(gen));
    memset(&enumerators, 0, sizeof(enumerators));
    gen.db = db;
    gen.options = options;
    gen.classes = options->language == XX_CTYPE_LANGUAGE_CLASSES;
    gen.itanium = gen.classes && options->abi == XX_CTYPE_ABI_ITANIUM;
    gen.cpp = options->language != XX_CTYPE_LANGUAGE_C;
    gen.checks = options->layout_checks;
    gen.annotate = options->annotate;
    gen.has_symbols = options->symbols != NULL;
    gen.pointer_size = options->pointer_size ? options->pointer_size : 4;
    gen.device = device;
    xx_arena_init(&gen.arena);
    xx_buf_init(&gen.out);
    gen.globals.arena = &gen.arena;
    enumerators.arena = &gen.arena;
    {
        const char *macro = options->names.macro_prefix ? options->names.macro_prefix : "XX_CTYPE";
        const char *ident = options->names.ident_prefix ? options->names.ident_prefix : "xx_ctype";
        gen.macro_p32 = join_name(&gen, macro, "_P32");
        gen.macro_p64 = join_name(&gen, macro, "_P64");
        gen.macro_check = join_name(&gen, macro, "_CHECK");
        gen.macro_layout_checks = join_name(&gen, macro, "_LAYOUT_CHECKS");
        gen.macro_offsetof = join_name(&gen, macro, "_OFFSETOF");
        gen.ident_prefix_us = join_name(&gen, ident, "_");
        gen.ident_gap = join_name(&gen, ident, "_gap");
        gen.ident_vfptr = join_name(&gen, "_", join_name(&gen, ident, "_vfptr"));
    }
    range = xx_ctype_db_count(db);

    if (range) {
        gen.map = (int32_t *)xx_mem_alloc_array(range, sizeof(int32_t));
        gen.fn_map = (int32_t *)xx_mem_calloc(range, sizeof(int32_t));

        if ((!gen.map) || (!gen.fn_map)) {
            gen.failed = true;
        } else {
            for (i = 0; i < range; i++) {
                gen.map[i] = -1;
            }
        }
    }

    /* Reserved names first, so no type takes them */
    names_insert(&gen.globals, gen.macro_p32);
    names_insert(&gen.globals, gen.macro_p64);
    names_insert(&gen.globals, gen.macro_check);
    names_insert(&gen.globals, gen.macro_layout_checks);
    names_insert(&gen.globals, gen.macro_offsetof);

    /* Every UDT and enum record gets the slot of its definition */
    for (record_index = 0; (record_index < range) && (!gen.failed); record_index++) {
        uint32_t type_index = db->items[record_index].id;
        xx_ctype_type cv_type = xx_ctype_get(gen.db, type_index);
        uint32_t def_index;
        int32_t slot = -1;

        if ((!cv_type.is_valid) || ((!udt_kind(cv_type.kind)) && (cv_type.kind != XX_CTYPE_ENUM))) {
            continue;
        }

        def_index = cv_type.is_forward_ref ? cv_type.definition : type_index;

        if (record_slot(&gen, def_index) == SIZE_MAX) {
            def_index = type_index;
        }

        if (gen.map[record_slot(&gen, def_index)] >= 0) {
            slot = gen.map[record_slot(&gen, def_index)];
        } else if (def_index != type_index) {
            xx_ctype_type cv_def = xx_ctype_get(gen.db, def_index);

            if (cv_def.is_valid && (cv_def.kind == cv_type.kind || (udt_kind(cv_def.kind) && udt_kind(cv_type.kind)))) {
                if (add_udt(&gen, def_index, &cv_def, &slot)) {
                    gen.map[record_slot(&gen, def_index)] = slot;
                }
            } else if (add_udt(&gen, type_index, &cv_type, &slot)) {
                gen.map[record_index] = slot;
            }
        } else if (add_udt(&gen, type_index, &cv_type, &slot)) {
            gen.map[record_index] = slot;
        }

        if (slot >= 0) {
            gen.map[record_index] = slot;
        }
    }

    /* Names and sizes, in type index order (deterministic) */
    for (i = 0; (i < gen.udt_count) && (!gen.failed); i++) {
        cc_udt *udt = &gen.udts[i];
        xx_ctype_type cv_type = xx_ctype_get(gen.db, udt->index);
        udt->ident = unique_ident(&gen, cv_type.tag ? cv_type.tag : cv_type.name);
    }

    for (i = 0; (i < gen.udt_count) && (!gen.failed); i++) {
        cc_udt *udt = &gen.udts[i];
        xx_ctype_type cv_type = xx_ctype_get(gen.db, udt->index);

        udt->size = udt->is_enum ? enum_size(&gen, &cv_type, 0) : cv_type.size;

        if (udt->is_enum && (udt->size == 0)) {
            udt->size = 4;
        }
    }

    if (gen.classes) {
        /* where each class is held (as a member or a base): the alignment
         * of those offsets bounds the alignment it may be declared with */
        for (i = 0; (i < gen.udt_count) && (!gen.failed); i++) {
            cc_udt *holder = &gen.udts[i];
            xx_ctype_type cv_type;
            xx_ctype_field_list fields;
            size_t f;

            if (holder->is_enum || (!holder->defined)) {
                continue;
            }

            cv_type = xx_ctype_get(gen.db, holder->index);
            memset(&fields, 0, sizeof(fields));

            fields = xx_ctype_get_fields(&cv_type);

            for (f = 0; f < fields.count; f++) {
                const xx_ctype_field *field = &fields.items[f];
                cc_udt *held = NULL;

                if (field->kind == XX_CTYPE_FIELD_MEMBER) {
                    held = value_udt(&gen, field->type);
                } else if (field->kind == XX_CTYPE_FIELD_BASE) {
                    held = udt_of(&gen, field->type);
                }

                if (held && (!held->is_enum) && (field->offset > 0)) {
                    uint64_t offset = (uint64_t)field->offset;
                    uint64_t low = offset & (~offset + 1);

                    if (low > 128) {
                        low = 128;
                    }

                    if ((held->use_align == 0) || (low < held->use_align)) {
                        held->use_align = (uint8_t)low;
                    }
                }
            }

        }
    }

    write_preamble(&gen, options);

    /* Forward declarations */
    gen_write(&gen, "// ---- declarations\n\n");

    for (i = 0; (i < gen.udt_count) && (!gen.failed); i++) {
        if (!gen.udts[i].is_enum) {
            gen_write(&gen, udt_keyword(&gen, &gen.udts[i]));
            gen_write(&gen, " ");
            gen_write(&gen, gen.udts[i].ident);
            gen_write(&gen, ";\n");

            if (gen.out.size >= CC_FLUSH_SIZE) {
                gen_flush(&gen);
            }
        }
    }

    gen_write(&gen, "\n// ---- enums\n\n");

    for (i = 0; (i < gen.udt_count) && (!gen.failed); i++) {
        if (gen.udts[i].is_enum) {
            write_enum(&gen, &gen.udts[i], &enumerators);

            if (gen.out.size >= CC_FLUSH_SIZE) {
                gen_flush(&gen);
            }
        }
    }

    gen_write(&gen, "// ---- types\n\n");

    /* The exported types in export order; what they hold comes first */
    for (i = 0; (i < count) && (!gen.failed); i++) {
        cc_udt *udt = udt_of(&gen, ids[i]);

        if (gen_cancelled(&gen)) {
            gen.failed = true;
            break;
        }

        gen_progress(&gen, i, count);

        if (udt) {
            emit_udt(&gen, udt, 0);
        }
    }

    if (!gen.classes) {
        gen_write(&gen, "#pragma pack(pop)\n\n");
    }
    if ((options->guard && options->guard[0]) || (options->file_name && options->file_name[0])) {
        gen_write(&gen, "#endif\n");
    }
    gen_flush(&gen);

    {
        char text[320];

        if (gen.classes) {
            snprintf(text, sizeof(text),
                     "Classes: %zu types (%zu laid out by the compiler, %zu by hand: %zu offsets, %zu vfptr, %zu bases, %zu returns, %zu unions), %zu methods, %zu with "
                     "virtual bases (no layout checks), %zu members as bytes, %zu members without room",
                     gen.emitted, gen.native_classes, gen.explicit_classes, gen.by_hand[4], gen.by_hand[3], gen.by_hand[2], gen.by_hand[1], gen.by_hand[0], gen.methods,
                     gen.unchecked_classes, gen.opaque_members, gen.skipped_members);
        } else {
            snprintf(text, sizeof(text), "Compilable header: %zu types, %zu members as bytes (rings), %zu members without room", gen.emitted, gen.opaque_members,
                     gen.skipped_members);
        }

        gen_report(&gen, text);
    }

    result = (!gen.failed) && (!gen.out.failed) && (!gen.globals.failed) && (!enumerators.failed) && (!gen.arena.failed);

    gen_names_free(&gen, &gen.globals);
    gen_names_free(&gen, &enumerators);
    xx_mem_free(gen.map);
    xx_mem_free(gen.fn_map);
    xx_mem_free(gen.udts);
    gen_buf_free(&gen, &gen.out);
    xx_arena_free(&gen.arena);

    return result;
}
