/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_CPP_CLASSES_H
#define XX_CPP_CLASSES_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The classes a C++ program describes for itself: the run-time type
 * information of the Microsoft and of the Itanium C++ ABI, and the tables of
 * virtual functions that refer to it.
 *
 * The input is one mapped image, relocated for `address`. It is read as data
 * of unknown origin: every address and every count is checked, and what does
 * not fit the format as a whole is left out. A program compiled without the
 * information (/GR-, -fno-rtti) has nothing that can be found here. */

typedef enum xx_cpp_abi {
    XX_CPP_ABI_MICROSOFT = 0, /* PE, Visual C++ and clang-cl. */
    XX_CPP_ABI_ITANIUM        /* GCC and Clang everywhere else. */
} xx_cpp_abi;

typedef struct xx_cpp_range {
    uint64_t address, size;
} xx_cpp_range;

typedef struct xx_cpp_image {
    xx_cpp_abi abi;
    const uint8_t *data;
    const uint8_t *valid; /* Nonzero for each byte that has a value; NULL: all have. */
    size_t size;
    uint64_t address; /* Of data[0]. */
    uint64_t base;    /* What the 32-bit references of 64-bit Microsoft tables are relative to. */
    unsigned pointer_size; /* 4 or 8. */
    bool big_endian;
    const xx_cpp_range *code; /* The parts that hold code. */
    size_t code_count;
} xx_cpp_image;

/* A direct or, for the Microsoft ABI, also an indirect base of a class. */
typedef struct xx_cpp_base {
    uint32_t type; /* Index into xx_cpp_classes.types. */
    bool is_virtual;
    bool direct;
    int64_t offset; /* Fixed part offset. For a virtual base: Itanium vtable entry or Microsoft member displacement. */
    int32_t vbptr, vbentry; /* Microsoft virtual base: byte offsets of the vbptr in the object and the displacement in the vbtable. */
} xx_cpp_base;

typedef struct xx_cpp_type {
    uint64_t address;     /* Of the type descriptor (type_info object). */
    const char *name;     /* As the program holds it: ".?AVCell@@", "4Cell". NUL-terminated, in the image. */
    uint32_t first_base, base_count; /* Into xx_cpp_classes.bases. */
} xx_cpp_type;

typedef struct xx_cpp_vtable {
    uint64_t address;   /* Of its first function pointer, which objects point to. */
    uint32_t type;      /* The class whose objects have it. */
    uint32_t family;    /* The same for tables whose first functions are declared by one class: a class, the first base of it at the same place, and so on. */
    int64_t offset;     /* Of the part of the object that points to it. */
    uint32_t first_slot, slot_count; /* Into xx_cpp_classes.slots. */
} xx_cpp_vtable;

typedef struct xx_cpp_classes {
    xx_cpp_type *types;
    size_t type_count;
    xx_cpp_base *bases;
    size_t base_count;
    xx_cpp_vtable *vtables; /* By address. */
    size_t vtable_count;
    uint64_t *slots; /* Addresses of code; 0 for a slot the image does not fill (an import). */
    size_t slot_count;
    uint32_t family_count;
} xx_cpp_classes;

/* Reads them all. False only without memory (or for a description of an image
 * that is none): the result is then empty. Free it with xx_cpp_classes_free. */
bool xx_cpp_classes_read(const xx_cpp_image *image, xx_cpp_classes *classes);
void xx_cpp_classes_free(xx_cpp_classes *classes);

#ifdef __cplusplus
}
#endif
#endif
