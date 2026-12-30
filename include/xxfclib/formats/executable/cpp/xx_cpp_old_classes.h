/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_CPP_OLD_CLASSES_H
#define XX_CPP_OLD_CLASSES_H
#include "xxfclib/formats/executable/cpp/xx_cpp_classes.h"
#ifdef __cplusplus
extern "C" {
#endif

/* The same as xx_cpp_classes_read for the 32-bit Windows programs of three
 * compilers that follow neither ABI. Each has its own type information and its
 * own tables of virtual functions:
 *
 * Borland: base classes with their places; which are virtual.
 * Digital Mars: direct bases with their places. That a base is virtual is not
 *   said. The slot of a pure function is 0. Which part of an object has a table is not said for
 *   a class with bases elsewhere than at its start.
 * Watcom: flat list of base subobjects. Direct inheritance is unknown,
 *   so direct is false even for immediate bases. */
typedef enum xx_cpp_old_abi {
    XX_CPP_OLD_ABI_BORLAND = 0,
    XX_CPP_OLD_ABI_DIGITAL_MARS,
    XX_CPP_OLD_ABI_WATCOM
} xx_cpp_old_abi;

/* xx_cpp_vtable.offset where the program does not say it. */
#define XX_CPP_OLD_OFFSET_UNKNOWN INT64_MIN

/* `image->abi`, `base` and `big_endian` are not looked at; the pointer size
 * has to be 4. Names are those of the source ("std::exception"), but for
 * Watcom ("$inner$outer$$"). Free the result with xx_cpp_classes_free. */
bool xx_cpp_old_classes_read(const xx_cpp_image *image, xx_cpp_old_abi abi, xx_cpp_classes *classes);

#ifdef __cplusplus
}
#endif
#endif
