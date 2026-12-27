/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_CPP_EH_H
#define XX_CPP_EH_H
#include "xxfclib/formats/executable/cpp/xx_cpp_classes.h"
#ifdef __cplusplus
extern "C" {
#endif

/* The exception tables of compiled C and C++ code: what runs when an exception
 * passes through a function, and for which part of it.
 *
 *   XX_CPP_EH_FUNCINFO   Visual C++, FuncInfo of versions 1 to 3 (magic
 *                        19930520h to 19930522h): x86, x64, ARM, ARM64
 *   XX_CPP_EH_FUNCINFO4  the compressed form of x64 since Visual C++ 14.2x
 *   XX_CPP_EH_SCOPES     __C_specific_handler: __try of C, x64 and ARM64
 *   XX_CPP_EH_LSDA       the Itanium ABI: ELF, Mach-O and MinGW
 *
 * The input is one mapped image, relocated for its address, and is read as
 * data of unknown origin: every address and count is checked, a table that is
 * not sound as a whole gives nothing, and no text is followed. Addresses are
 * absolute. All of a program's functions are read into one set of arrays, which
 * refer to each other by index; XX_CPP_EH_NONE stands for "none". */

#define XX_CPP_EH_NONE UINT32_MAX

typedef enum xx_cpp_eh_format {
    XX_CPP_EH_UNKNOWN = 0, /* It has a handler whose tables are none of these, or damaged. */
    XX_CPP_EH_FUNCINFO,
    XX_CPP_EH_FUNCINFO4,
    XX_CPP_EH_SCOPES,
    XX_CPP_EH_LSDA
} xx_cpp_eh_format;

typedef enum xx_cpp_eh_kind {
    XX_CPP_EH_CLEANUP = 0, /* Runs, and the exception passes on. */
    XX_CPP_EH_CATCH,       /* catch (T); without a type: catch (...). */
    XX_CPP_EH_SPECIFICATION, /* Itanium: throw(T...), entered for every type not in the list. */
    XX_CPP_EH_EXCEPT,      /* __except (filter) */
    XX_CPP_EH_FINALLY,     /* __finally */
    XX_CPP_EH_TERMINATE    /* The program ends: noexcept. */
} xx_cpp_eh_kind;

/* How the thing caught is written behind the type (Visual C++ states it; the
 * Itanium tables do not, and then flags has only what is certain). */
enum {
    XX_CPP_EH_CONST = 1,
    XX_CPP_EH_VOLATILE = 2,
    XX_CPP_EH_UNALIGNED = 4,
    XX_CPP_EH_REFERENCE = 8,
    XX_CPP_EH_RESUMABLE = 16,
    XX_CPP_EH_ALL = 64 /* catch (...) that also takes hardware faults (/EHa). */
};

/* One piece of code that an exception starts. */
typedef struct xx_cpp_eh_handler {
    xx_cpp_eh_kind kind;
    uint32_t function; /* The function it belongs to. */
    uint32_t group;    /* Handlers of one try block have the same number; NONE for a clean-up. Itanium: those of one landing pad. */
    uint64_t address;  /* Its code: a funclet (Visual C++, __finally), a place in the function (__except, a landing pad); 0 for TERMINATE. */
    /* Visual C++ 14.2x: no code of its own; `address` is a destructor, called
     * with the frame's address + object, or with the pointer that is there. */
    bool plain_destructor, by_pointer;
    uint64_t filter;   /* EXCEPT: the filter's function; 0: filter_value is its constant result. */
    int32_t filter_value;
    uint64_t type;     /* CATCH: the type descriptor (type_info); 0: catch (...). */
    const char *type_name; /* As the program holds it, ".H", ".?AUErr@@", "3Err", "i"; NULL when the image does not say. */
    uint32_t flags;    /* XX_CPP_EH_CONST and so on. */
    bool has_object;   /* CATCH: the exception object, or its address for a reference, is put into the frame at `object`. */
    int64_t object;
    int64_t selector;  /* Itanium: the value the landing pad compares with: > 0 a type, < 0 a specification, 0 a clean-up. */
    /* FUNCINFO4: where the function goes on after a catch, when the table says it. */
    unsigned resume_count;
    uint64_t resume[2];
} xx_cpp_eh_handler;

/* What an exception meets at one place of the function: handlers, the first one first. */
typedef struct xx_cpp_eh_state {
    uint32_t function;
    int32_t number;       /* Visual C++: the state as its tables and x86 code count it. */
    int32_t outer;        /* Visual C++: the state after this one's clean-up; -1: outside all. */
    uint64_t landing_pad; /* Itanium. */
    uint32_t first, count; /* Into xx_cpp_eh_program.order. */
} xx_cpp_eh_state;

/* Code in which an exception finds one state. What no range covers has no
 * handler, but for Itanium tables: there a gap ends the program, and is given
 * as a range of a state with TERMINATE. x86 code of Visual C++ has no ranges:
 * it writes the number of the state into its frame as it goes. */
typedef struct xx_cpp_eh_range {
    uint64_t begin, end;
    uint32_t state; /* Index into states; XX_CPP_EH_NONE: passes through without effect. */
} xx_cpp_eh_range;

/* Visual C++: a try block by its states. An exception in one of [low, high]
 * looks at the handlers; their own code has the states up to catch_high. */
typedef struct xx_cpp_eh_try {
    uint32_t function;
    int32_t low, high, catch_high;
    uint32_t first_handler, handler_count;
} xx_cpp_eh_try;

typedef struct xx_cpp_eh_function {
    uint64_t begin, end;   /* Of the code its record is for. */
    uint64_t personality;  /* The routine that reads the tables, or where its address stands. */
    uint64_t tables;       /* Address of the first table. */
    xx_cpp_eh_format format;
    unsigned version;      /* FUNCINFO: 1 to 3. */
    uint32_t parent;       /* A funclet or a detached part: the function it belongs to; else NONE. */
    uint32_t parent_handler; /* A funclet: which handler's code it is, else NONE. */
    bool is_noexcept;      /* FUNCINFO, FUNCINFO4: noexcept: what is not caught ends the program. */
    bool synchronous;      /* FUNCINFO: compiled with /EHs: hardware faults run no handler. */
    uint32_t first_handler, handler_count;
    uint32_t first_state, state_count;
    uint32_t first_try, try_count;
    uint32_t first_range, range_count;
} xx_cpp_eh_function;

typedef struct xx_cpp_eh_program {
    xx_cpp_eh_function *functions; /* By begin. Funclets that have a record of their own are among them. */
    size_t function_count;
    xx_cpp_eh_handler *handlers;
    size_t handler_count;
    xx_cpp_eh_state *states;
    size_t state_count;
    uint32_t *order; /* Indexes into handlers. */
    size_t order_count;
    xx_cpp_eh_try *tries;
    size_t try_count;
    xx_cpp_eh_range *ranges;
    size_t range_count;
    bool damaged; /* The list of functions itself could not be read: that a function is not here says nothing. */
} xx_cpp_eh_program;

/* Where the list of functions stands. */
typedef enum xx_cpp_eh_table {
    XX_CPP_EH_PDATA_X64 = 1, /* The exception directory of a PE image. */
    XX_CPP_EH_PDATA_ARM64,
    XX_CPP_EH_FRAMES,        /* .eh_frame */
    XX_CPP_EH_COMPACT        /* __unwind_info of Mach-O. */
} xx_cpp_eh_table;

typedef struct xx_cpp_eh_source {
    xx_cpp_eh_table table;
    uint64_t address, size;
    uint64_t data_base; /* For pointers relative to the data (x86 ELF: the GOT); 0 if unknown. */
    /* The name behind an address the file itself does not resolve: the slot of
     * an import, or a symbol. May be NULL, and may return NULL. */
    const char *(*name_at)(void *context, uint64_t address);
    void *context;
} xx_cpp_eh_source;

/* All functions with handlers. False only without memory (or for a description
 * of an image that is none); the result is then empty. */
bool xx_cpp_eh_read(const xx_cpp_image *image, const xx_cpp_eh_source *source, xx_cpp_eh_program *program);
/* One FuncInfo by its address: x86, where the code of a stub names it
 * (xx_cpp_eh_x86_stub). `program` gets it as one more function; it starts
 * empty ({0}) or holds what other calls put there. *added says whether the
 * tables are sound. */
bool xx_cpp_eh_add_funcinfo(const xx_cpp_image *image, uint64_t address, uint64_t begin, uint64_t end, xx_cpp_eh_program *program, bool *added);
/* x86: a handler as Visual C++ writes it, `... MOV EAX,FuncInfo; JMP
 * __CxxFrameHandler`, also with a stack cookie's check in front; the address of
 * the FuncInfo, or 0. */
uint64_t xx_cpp_eh_x86_stub(const xx_cpp_image *image, uint64_t address);
void xx_cpp_eh_free(xx_cpp_eh_program *program);
/* The last function that begins at or before address and is not over there; NULL for none. */
const xx_cpp_eh_function *xx_cpp_eh_at(const xx_cpp_eh_program *program, uint64_t address);

/* `throw` of Visual C++: what _CxxThrowException is told about the object. */
typedef struct xx_cpp_thrown_type {
    uint64_t type;
    const char *type_name;
    uint32_t properties; /* 1 simple, 2 by reference only, 4 has virtual bases, 16 std::bad_alloc */
    int32_t member, table, inside; /* Where that base is in the object. */
    uint32_t size;
    uint64_t copy; /* Its copy constructor, or 0. */
} xx_cpp_thrown_type;
typedef struct xx_cpp_throw {
    uint64_t address;
    uint32_t attributes; /* 1 const, 2 volatile, 4 unaligned, 8 pure, 16 WinRT */
    uint64_t destructor; /* 0 for none. */
    unsigned type_count; /* What can catch it, the thrown type first; at most 32 are kept. */
    xx_cpp_thrown_type types[32];
} xx_cpp_throw;
/* Whether a sound ThrowInfo stands there. */
bool xx_cpp_throw_read(const xx_cpp_image *image, uint64_t address, xx_cpp_throw *thrown);

#ifdef __cplusplus
}
#endif
#endif
