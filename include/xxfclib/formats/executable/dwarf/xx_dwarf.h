/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XXFCLIB_DWARF_H
#define XXFCLIB_DWARF_H

#include "xxfclib/xxfc_defs.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/data/xx_pd.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct xx_elf;

/* DWARF 2-5 tags, attributes, forms, base-type encodings, languages,
 * accessibility and virtuality values (including historical aliases).
 * Unknown vendor values are retained numerically and do not limit parsing. */
#define XX_DW_TAG_ARRAY_TYPE UINT64_C(0x01)
#define XX_DW_TAG_CLASS_TYPE UINT64_C(0x02)
#define XX_DW_TAG_ENTRY_POINT UINT64_C(0x03)
#define XX_DW_TAG_ENUMERATION_TYPE UINT64_C(0x04)
#define XX_DW_TAG_FORMAL_PARAMETER UINT64_C(0x05)
#define XX_DW_TAG_GLOBAL_SUBROUTINE UINT64_C(0x06)
#define XX_DW_TAG_GLOBAL_VARIABLE UINT64_C(0x07)
#define XX_DW_TAG_IMPORTED_DECLARATION UINT64_C(0x08)
#define XX_DW_TAG_LABEL UINT64_C(0x0a)
#define XX_DW_TAG_LEXICAL_BLOCK UINT64_C(0x0b)
#define XX_DW_TAG_LOCAL_VARIABLE UINT64_C(0x0c)
#define XX_DW_TAG_MEMBER UINT64_C(0x0d)
#define XX_DW_TAG_POINTER_TYPE UINT64_C(0x0f)
#define XX_DW_TAG_REFERENCE_TYPE UINT64_C(0x10)
#define XX_DW_TAG_COMPILE_UNIT UINT64_C(0x11)
#define XX_DW_TAG_STRING_TYPE UINT64_C(0x12)
#define XX_DW_TAG_STRUCTURE_TYPE UINT64_C(0x13)
#define XX_DW_TAG_SUBROUTINE UINT64_C(0x14)
#define XX_DW_TAG_SUBROUTINE_TYPE UINT64_C(0x15)
#define XX_DW_TAG_TYPEDEF UINT64_C(0x16)
#define XX_DW_TAG_UNION_TYPE UINT64_C(0x17)
#define XX_DW_TAG_UNSPECIFIED_PARAMETERS UINT64_C(0x18)
#define XX_DW_TAG_VARIANT UINT64_C(0x19)
#define XX_DW_TAG_COMMON_BLOCK UINT64_C(0x1a)
#define XX_DW_TAG_COMMON_INCLUSION UINT64_C(0x1b)
#define XX_DW_TAG_INHERITANCE UINT64_C(0x1c)
#define XX_DW_TAG_INLINED_SUBROUTINE UINT64_C(0x1d)
#define XX_DW_TAG_MODULE UINT64_C(0x1e)
#define XX_DW_TAG_PTR_TO_MEMBER_TYPE UINT64_C(0x1f)
#define XX_DW_TAG_SET_TYPE UINT64_C(0x20)
#define XX_DW_TAG_SUBRANGE_TYPE UINT64_C(0x21)
#define XX_DW_TAG_WITH_STMT UINT64_C(0x22)
#define XX_DW_TAG_ACCESS_DECLARATION UINT64_C(0x23)
#define XX_DW_TAG_BASE_TYPE UINT64_C(0x24)
#define XX_DW_TAG_CATCH_BLOCK UINT64_C(0x25)
#define XX_DW_TAG_CONST_TYPE UINT64_C(0x26)
#define XX_DW_TAG_CONSTANT UINT64_C(0x27)
#define XX_DW_TAG_ENUMERATOR UINT64_C(0x28)
#define XX_DW_TAG_FILE_TYPE UINT64_C(0x29)
#define XX_DW_TAG_FRIEND UINT64_C(0x2a)
#define XX_DW_TAG_NAMELIST UINT64_C(0x2b)
#define XX_DW_TAG_NAMELIST_ITEM UINT64_C(0x2c)
#define XX_DW_TAG_NAMELIST_ITEMS UINT64_C(0x2c)
#define XX_DW_TAG_PACKED_TYPE UINT64_C(0x2d)
#define XX_DW_TAG_SUBPROGRAM UINT64_C(0x2e)
#define XX_DW_TAG_TEMPLATE_TYPE_PARAM UINT64_C(0x2f)
#define XX_DW_TAG_TEMPLATE_TYPE_PARAMETER UINT64_C(0x2f)
#define XX_DW_TAG_TEMPLATE_VALUE_PARAM UINT64_C(0x30)
#define XX_DW_TAG_TEMPLATE_VALUE_PARAMETER UINT64_C(0x30)
#define XX_DW_TAG_THROWN_TYPE UINT64_C(0x31)
#define XX_DW_TAG_TRY_BLOCK UINT64_C(0x32)
#define XX_DW_TAG_VARIANT_PART UINT64_C(0x33)
#define XX_DW_TAG_VARIABLE UINT64_C(0x34)
#define XX_DW_TAG_VOLATILE_TYPE UINT64_C(0x35)
#define XX_DW_TAG_DWARF_PROCEDURE UINT64_C(0x36)
#define XX_DW_TAG_RESTRICT_TYPE UINT64_C(0x37)
#define XX_DW_TAG_INTERFACE_TYPE UINT64_C(0x38)
#define XX_DW_TAG_NAMESPACE UINT64_C(0x39)
#define XX_DW_TAG_IMPORTED_MODULE UINT64_C(0x3a)
#define XX_DW_TAG_UNSPECIFIED_TYPE UINT64_C(0x3b)
#define XX_DW_TAG_PARTIAL_UNIT UINT64_C(0x3c)
#define XX_DW_TAG_IMPORTED_UNIT UINT64_C(0x3d)
#define XX_DW_TAG_MUTABLE_TYPE UINT64_C(0x3e)
#define XX_DW_TAG_CONDITION UINT64_C(0x3f)
#define XX_DW_TAG_SHARED_TYPE UINT64_C(0x40)
#define XX_DW_TAG_TYPE_UNIT UINT64_C(0x41)
#define XX_DW_TAG_RVALUE_REFERENCE_TYPE UINT64_C(0x42)
#define XX_DW_TAG_TEMPLATE_ALIAS UINT64_C(0x43)
#define XX_DW_TAG_COARRAY_TYPE UINT64_C(0x44)
#define XX_DW_TAG_GENERIC_SUBRANGE UINT64_C(0x45)
#define XX_DW_TAG_DYNAMIC_TYPE UINT64_C(0x46)
#define XX_DW_TAG_ATOMIC_TYPE UINT64_C(0x47)
#define XX_DW_TAG_CALL_SITE UINT64_C(0x48)
#define XX_DW_TAG_CALL_SITE_PARAMETER UINT64_C(0x49)
#define XX_DW_TAG_SKELETON_UNIT UINT64_C(0x4a)
#define XX_DW_TAG_IMMUTABLE_TYPE UINT64_C(0x4b)
#define XX_DW_TAG_LO_USER UINT64_C(0x4080)
#define XX_DW_TAG_HI_USER UINT64_C(0xffff)

#define XX_DW_AT_SIBLING UINT64_C(0x01)
#define XX_DW_AT_LOCATION UINT64_C(0x02)
#define XX_DW_AT_NAME UINT64_C(0x03)
#define XX_DW_AT_FUND_TYPE UINT64_C(0x05)
#define XX_DW_AT_MOD_FUND_TYPE UINT64_C(0x06)
#define XX_DW_AT_USER_DEF_TYPE UINT64_C(0x07)
#define XX_DW_AT_MOD_U_D_TYPE UINT64_C(0x08)
#define XX_DW_AT_ORDERING UINT64_C(0x09)
#define XX_DW_AT_SUBSCR_DATA UINT64_C(0x0a)
#define XX_DW_AT_BYTE_SIZE UINT64_C(0x0b)
#define XX_DW_AT_BIT_OFFSET UINT64_C(0x0c)
#define XX_DW_AT_BIT_SIZE UINT64_C(0x0d)
#define XX_DW_AT_ELEMENT_LIST UINT64_C(0x0f)
#define XX_DW_AT_STMT_LIST UINT64_C(0x10)
#define XX_DW_AT_LOW_PC UINT64_C(0x11)
#define XX_DW_AT_HIGH_PC UINT64_C(0x12)
#define XX_DW_AT_LANGUAGE UINT64_C(0x13)
#define XX_DW_AT_MEMBER UINT64_C(0x14)
#define XX_DW_AT_DISCR UINT64_C(0x15)
#define XX_DW_AT_DISCR_VALUE UINT64_C(0x16)
#define XX_DW_AT_VISIBILITY UINT64_C(0x17)
#define XX_DW_AT_IMPORT UINT64_C(0x18)
#define XX_DW_AT_STRING_LENGTH UINT64_C(0x19)
#define XX_DW_AT_COMMON_REFERENCE UINT64_C(0x1a)
#define XX_DW_AT_COMP_DIR UINT64_C(0x1b)
#define XX_DW_AT_CONST_VALUE UINT64_C(0x1c)
#define XX_DW_AT_CONTAINING_TYPE UINT64_C(0x1d)
#define XX_DW_AT_DEFAULT_VALUE UINT64_C(0x1e)
#define XX_DW_AT_FRIENDS UINT64_C(0x1f)
#define XX_DW_AT_INLINE UINT64_C(0x20)
#define XX_DW_AT_IS_OPTIONAL UINT64_C(0x21)
#define XX_DW_AT_LOWER_BOUND UINT64_C(0x22)
#define XX_DW_AT_PROGRAM UINT64_C(0x23)
#define XX_DW_AT_PRIVATE UINT64_C(0x24)
#define XX_DW_AT_PRODUCER UINT64_C(0x25)
#define XX_DW_AT_PROTECTED UINT64_C(0x26)
#define XX_DW_AT_PROTOTYPED UINT64_C(0x27)
#define XX_DW_AT_PUBLIC UINT64_C(0x28)
#define XX_DW_AT_PURE_VIRTUAL UINT64_C(0x29)
#define XX_DW_AT_RETURN_ADDR UINT64_C(0x2a)
#define XX_DW_AT_START_SCOPE UINT64_C(0x2c)
#define XX_DW_AT_BIT_STRIDE UINT64_C(0x2e)
#define XX_DW_AT_STRIDE_SIZE UINT64_C(0x2e)
#define XX_DW_AT_UPPER_BOUND UINT64_C(0x2f)
#define XX_DW_AT_VIRTUAL UINT64_C(0x30)
#define XX_DW_AT_ABSTRACT_ORIGIN UINT64_C(0x31)
#define XX_DW_AT_ACCESSIBILITY UINT64_C(0x32)
#define XX_DW_AT_ADDRESS_CLASS UINT64_C(0x33)
#define XX_DW_AT_ARTIFICIAL UINT64_C(0x34)
#define XX_DW_AT_BASE_TYPES UINT64_C(0x35)
#define XX_DW_AT_CALLING_CONVENTION UINT64_C(0x36)
#define XX_DW_AT_COUNT UINT64_C(0x37)
#define XX_DW_AT_DATA_MEMBER_LOCATION UINT64_C(0x38)
#define XX_DW_AT_DECL_COLUMN UINT64_C(0x39)
#define XX_DW_AT_DECL_FILE UINT64_C(0x3a)
#define XX_DW_AT_DECL_LINE UINT64_C(0x3b)
#define XX_DW_AT_DECLARATION UINT64_C(0x3c)
#define XX_DW_AT_DISCR_LIST UINT64_C(0x3d)
#define XX_DW_AT_ENCODING UINT64_C(0x3e)
#define XX_DW_AT_EXTERNAL UINT64_C(0x3f)
#define XX_DW_AT_FRAME_BASE UINT64_C(0x40)
#define XX_DW_AT_FRIEND UINT64_C(0x41)
#define XX_DW_AT_IDENTIFIER_CASE UINT64_C(0x42)
#define XX_DW_AT_MACRO_INFO UINT64_C(0x43)
#define XX_DW_AT_NAMELIST_ITEM UINT64_C(0x44)
#define XX_DW_AT_PRIORITY UINT64_C(0x45)
#define XX_DW_AT_SEGMENT UINT64_C(0x46)
#define XX_DW_AT_SPECIFICATION UINT64_C(0x47)
#define XX_DW_AT_STATIC_LINK UINT64_C(0x48)
#define XX_DW_AT_TYPE UINT64_C(0x49)
#define XX_DW_AT_USE_LOCATION UINT64_C(0x4a)
#define XX_DW_AT_VARIABLE_PARAMETER UINT64_C(0x4b)
#define XX_DW_AT_VIRTUALITY UINT64_C(0x4c)
#define XX_DW_AT_VTABLE_ELEM_LOCATION UINT64_C(0x4d)
#define XX_DW_AT_ALLOCATED UINT64_C(0x4e)
#define XX_DW_AT_ASSOCIATED UINT64_C(0x4f)
#define XX_DW_AT_DATA_LOCATION UINT64_C(0x50)
#define XX_DW_AT_BYTE_STRIDE UINT64_C(0x51)
#define XX_DW_AT_STRIDE UINT64_C(0x51)
#define XX_DW_AT_ENTRY_PC UINT64_C(0x52)
#define XX_DW_AT_USE_UTF8 UINT64_C(0x53)
#define XX_DW_AT_EXTENSION UINT64_C(0x54)
#define XX_DW_AT_RANGES UINT64_C(0x55)
#define XX_DW_AT_TRAMPOLINE UINT64_C(0x56)
#define XX_DW_AT_CALL_COLUMN UINT64_C(0x57)
#define XX_DW_AT_CALL_FILE UINT64_C(0x58)
#define XX_DW_AT_CALL_LINE UINT64_C(0x59)
#define XX_DW_AT_DESCRIPTION UINT64_C(0x5a)
#define XX_DW_AT_BINARY_SCALE UINT64_C(0x5b)
#define XX_DW_AT_DECIMAL_SCALE UINT64_C(0x5c)
#define XX_DW_AT_SMALL UINT64_C(0x5d)
#define XX_DW_AT_DECIMAL_SIGN UINT64_C(0x5e)
#define XX_DW_AT_DIGIT_COUNT UINT64_C(0x5f)
#define XX_DW_AT_PICTURE_STRING UINT64_C(0x60)
#define XX_DW_AT_MUTABLE UINT64_C(0x61)
#define XX_DW_AT_THREADS_SCALED UINT64_C(0x62)
#define XX_DW_AT_EXPLICIT UINT64_C(0x63)
#define XX_DW_AT_OBJECT_POINTER UINT64_C(0x64)
#define XX_DW_AT_ENDIANITY UINT64_C(0x65)
#define XX_DW_AT_ELEMENTAL UINT64_C(0x66)
#define XX_DW_AT_PURE UINT64_C(0x67)
#define XX_DW_AT_RECURSIVE UINT64_C(0x68)
#define XX_DW_AT_SIGNATURE UINT64_C(0x69)
#define XX_DW_AT_MAIN_SUBPROGRAM UINT64_C(0x6a)
#define XX_DW_AT_DATA_BIT_OFFSET UINT64_C(0x6b)
#define XX_DW_AT_CONST_EXPR UINT64_C(0x6c)
#define XX_DW_AT_ENUM_CLASS UINT64_C(0x6d)
#define XX_DW_AT_LINKAGE_NAME UINT64_C(0x6e)
#define XX_DW_AT_STRING_LENGTH_BIT_SIZE UINT64_C(0x6f)
#define XX_DW_AT_STRING_LENGTH_BYTE_SIZE UINT64_C(0x70)
#define XX_DW_AT_RANK UINT64_C(0x71)
#define XX_DW_AT_STR_OFFSETS_BASE UINT64_C(0x72)
#define XX_DW_AT_ADDR_BASE UINT64_C(0x73)
#define XX_DW_AT_RNGLISTS_BASE UINT64_C(0x74)
#define XX_DW_AT_DWO_NAME UINT64_C(0x76)
#define XX_DW_AT_REFERENCE UINT64_C(0x77)
#define XX_DW_AT_RVALUE_REFERENCE UINT64_C(0x78)
#define XX_DW_AT_MACROS UINT64_C(0x79)
#define XX_DW_AT_CALL_ALL_CALLS UINT64_C(0x7a)
#define XX_DW_AT_CALL_ALL_SOURCE_CALLS UINT64_C(0x7b)
#define XX_DW_AT_CALL_ALL_TAIL_CALLS UINT64_C(0x7c)
#define XX_DW_AT_CALL_RETURN_PC UINT64_C(0x7d)
#define XX_DW_AT_CALL_VALUE UINT64_C(0x7e)
#define XX_DW_AT_CALL_ORIGIN UINT64_C(0x7f)
#define XX_DW_AT_CALL_PARAMETER UINT64_C(0x80)
#define XX_DW_AT_CALL_PC UINT64_C(0x81)
#define XX_DW_AT_CALL_TAIL_CALL UINT64_C(0x82)
#define XX_DW_AT_CALL_TARGET UINT64_C(0x83)
#define XX_DW_AT_CALL_TARGET_CLOBBERED UINT64_C(0x84)
#define XX_DW_AT_CALL_DATA_LOCATION UINT64_C(0x85)
#define XX_DW_AT_CALL_DATA_VALUE UINT64_C(0x86)
#define XX_DW_AT_NORETURN UINT64_C(0x87)
#define XX_DW_AT_ALIGNMENT UINT64_C(0x88)
#define XX_DW_AT_EXPORT_SYMBOLS UINT64_C(0x89)
#define XX_DW_AT_DELETED UINT64_C(0x8a)
#define XX_DW_AT_DEFAULTED UINT64_C(0x8b)
#define XX_DW_AT_LOCLISTS_BASE UINT64_C(0x8c)
#define XX_DW_AT_LO_USER UINT64_C(0x2000)
#define XX_DW_AT_MIPS_LINKAGE_NAME UINT64_C(0x2007)
#define XX_DW_AT_GNU_DWO_NAME UINT64_C(0x2130)
#define XX_DW_AT_GNU_DWO_ID UINT64_C(0x2131)
#define XX_DW_AT_HI_USER UINT64_C(0x3fff)

#define XX_DW_FORM_ADDR UINT64_C(0x01)
#define XX_DW_FORM_REF UINT64_C(0x02)
#define XX_DW_FORM_BLOCK2 UINT64_C(0x03)
#define XX_DW_FORM_BLOCK4 UINT64_C(0x04)
#define XX_DW_FORM_DATA2 UINT64_C(0x05)
#define XX_DW_FORM_DATA4 UINT64_C(0x06)
#define XX_DW_FORM_DATA8 UINT64_C(0x07)
#define XX_DW_FORM_STRING UINT64_C(0x08)
#define XX_DW_FORM_BLOCK UINT64_C(0x09)
#define XX_DW_FORM_BLOCK1 UINT64_C(0x0a)
#define XX_DW_FORM_DATA1 UINT64_C(0x0b)
#define XX_DW_FORM_FLAG UINT64_C(0x0c)
#define XX_DW_FORM_SDATA UINT64_C(0x0d)
#define XX_DW_FORM_STRP UINT64_C(0x0e)
#define XX_DW_FORM_UDATA UINT64_C(0x0f)
#define XX_DW_FORM_REF_ADDR UINT64_C(0x10)
#define XX_DW_FORM_REF1 UINT64_C(0x11)
#define XX_DW_FORM_REF2 UINT64_C(0x12)
#define XX_DW_FORM_REF4 UINT64_C(0x13)
#define XX_DW_FORM_REF8 UINT64_C(0x14)
#define XX_DW_FORM_REF_UDATA UINT64_C(0x15)
#define XX_DW_FORM_INDIRECT UINT64_C(0x16)
#define XX_DW_FORM_SEC_OFFSET UINT64_C(0x17)
#define XX_DW_FORM_EXPRLOC UINT64_C(0x18)
#define XX_DW_FORM_FLAG_PRESENT UINT64_C(0x19)
#define XX_DW_FORM_STRX UINT64_C(0x1a)
#define XX_DW_FORM_ADDRX UINT64_C(0x1b)
#define XX_DW_FORM_REF_SUP4 UINT64_C(0x1c)
#define XX_DW_FORM_STRP_SUP UINT64_C(0x1d)
#define XX_DW_FORM_DATA16 UINT64_C(0x1e)
#define XX_DW_FORM_LINE_STRP UINT64_C(0x1f)
#define XX_DW_FORM_REF_SIG8 UINT64_C(0x20)
#define XX_DW_FORM_IMPLICIT_CONST UINT64_C(0x21)
#define XX_DW_FORM_LOCLISTX UINT64_C(0x22)
#define XX_DW_FORM_RNGLISTX UINT64_C(0x23)
#define XX_DW_FORM_REF_SUP8 UINT64_C(0x24)
#define XX_DW_FORM_STRX1 UINT64_C(0x25)
#define XX_DW_FORM_STRX2 UINT64_C(0x26)
#define XX_DW_FORM_STRX3 UINT64_C(0x27)
#define XX_DW_FORM_STRX4 UINT64_C(0x28)
#define XX_DW_FORM_ADDRX1 UINT64_C(0x29)
#define XX_DW_FORM_ADDRX2 UINT64_C(0x2a)
#define XX_DW_FORM_ADDRX3 UINT64_C(0x2b)
#define XX_DW_FORM_ADDRX4 UINT64_C(0x2c)
#define XX_DW_FORM_GNU_ADDR_INDEX UINT64_C(0x1f01)
#define XX_DW_FORM_GNU_STR_INDEX UINT64_C(0x1f02)
#define XX_DW_FORM_GNU_REF_ALT UINT64_C(0x1f20)
#define XX_DW_FORM_GNU_STRP_ALT UINT64_C(0x1f21)

#define XX_DW_ATE_ADDRESS UINT64_C(0x01)
#define XX_DW_ATE_BOOLEAN UINT64_C(0x02)
#define XX_DW_ATE_COMPLEX_FLOAT UINT64_C(0x03)
#define XX_DW_ATE_FLOAT UINT64_C(0x04)
#define XX_DW_ATE_SIGNED UINT64_C(0x05)
#define XX_DW_ATE_SIGNED_CHAR UINT64_C(0x06)
#define XX_DW_ATE_UNSIGNED UINT64_C(0x07)
#define XX_DW_ATE_UNSIGNED_CHAR UINT64_C(0x08)
#define XX_DW_ATE_IMAGINARY_FLOAT UINT64_C(0x09)
#define XX_DW_ATE_PACKED_DECIMAL UINT64_C(0x0a)
#define XX_DW_ATE_NUMERIC_STRING UINT64_C(0x0b)
#define XX_DW_ATE_EDITED UINT64_C(0x0c)
#define XX_DW_ATE_SIGNED_FIXED UINT64_C(0x0d)
#define XX_DW_ATE_UNSIGNED_FIXED UINT64_C(0x0e)
#define XX_DW_ATE_DECIMAL_FLOAT UINT64_C(0x0f)
#define XX_DW_ATE_UTF UINT64_C(0x10)
#define XX_DW_ATE_UCS UINT64_C(0x11)
#define XX_DW_ATE_ASCII UINT64_C(0x12)
#define XX_DW_ATE_LO_USER UINT64_C(0x80)
#define XX_DW_ATE_HI_USER UINT64_C(0xff)

#define XX_DW_LANG_C89 UINT64_C(0x01)
#define XX_DW_LANG_C UINT64_C(0x02)
#define XX_DW_LANG_ADA83 UINT64_C(0x03)
#define XX_DW_LANG_C_PLUS_PLUS UINT64_C(0x04)
#define XX_DW_LANG_COBOL74 UINT64_C(0x05)
#define XX_DW_LANG_COBOL85 UINT64_C(0x06)
#define XX_DW_LANG_FORTRAN77 UINT64_C(0x07)
#define XX_DW_LANG_FORTRAN90 UINT64_C(0x08)
#define XX_DW_LANG_PASCAL83 UINT64_C(0x09)
#define XX_DW_LANG_MODULA2 UINT64_C(0x0a)
#define XX_DW_LANG_JAVA UINT64_C(0x0b)
#define XX_DW_LANG_C99 UINT64_C(0x0c)
#define XX_DW_LANG_ADA95 UINT64_C(0x0d)
#define XX_DW_LANG_FORTRAN95 UINT64_C(0x0e)
#define XX_DW_LANG_PLI UINT64_C(0x0f)
#define XX_DW_LANG_OBJC UINT64_C(0x10)
#define XX_DW_LANG_OBJC_PLUS_PLUS UINT64_C(0x11)
#define XX_DW_LANG_UPC UINT64_C(0x12)
#define XX_DW_LANG_D UINT64_C(0x13)
#define XX_DW_LANG_PYTHON UINT64_C(0x14)
#define XX_DW_LANG_OPENCL UINT64_C(0x15)
#define XX_DW_LANG_GO UINT64_C(0x16)
#define XX_DW_LANG_MODULA3 UINT64_C(0x17)
#define XX_DW_LANG_HASKELL UINT64_C(0x18)
#define XX_DW_LANG_C_PLUS_PLUS_03 UINT64_C(0x19)
#define XX_DW_LANG_C_PLUS_PLUS_11 UINT64_C(0x1a)
#define XX_DW_LANG_OCAML UINT64_C(0x1b)
#define XX_DW_LANG_RUST UINT64_C(0x1c)
#define XX_DW_LANG_C11 UINT64_C(0x1d)
#define XX_DW_LANG_SWIFT UINT64_C(0x1e)
#define XX_DW_LANG_JULIA UINT64_C(0x1f)
#define XX_DW_LANG_DYLAN UINT64_C(0x20)
#define XX_DW_LANG_C_PLUS_PLUS_14 UINT64_C(0x21)
#define XX_DW_LANG_FORTRAN03 UINT64_C(0x22)
#define XX_DW_LANG_FORTRAN08 UINT64_C(0x23)
#define XX_DW_LANG_RENDERSCRIPT UINT64_C(0x24)
#define XX_DW_LANG_BLISS UINT64_C(0x25)
#define XX_DW_LANG_C_PLUS_PLUS_17 UINT64_C(0x2a)
#define XX_DW_LANG_C_PLUS_PLUS_20 UINT64_C(0x2b)
#define XX_DW_LANG_C17 UINT64_C(0x2c)
#define XX_DW_LANG_FORTRAN18 UINT64_C(0x2d)
#define XX_DW_LANG_ADA2005 UINT64_C(0x2e)
#define XX_DW_LANG_ADA2012 UINT64_C(0x2f)
#define XX_DW_LANG_C_PLUS_PLUS_23 UINT64_C(0x3a)
#define XX_DW_LANG_C23 UINT64_C(0x3e)
#define XX_DW_LANG_LO_USER UINT64_C(0x8000)
#define XX_DW_LANG_HI_USER UINT64_C(0xffff)

#define XX_DW_ACCESS_PUBLIC UINT64_C(0x01)
#define XX_DW_ACCESS_PROTECTED UINT64_C(0x02)
#define XX_DW_ACCESS_PRIVATE UINT64_C(0x03)

#define XX_DW_VIRTUALITY_NONE UINT64_C(0x00)
#define XX_DW_VIRTUALITY_VIRTUAL UINT64_C(0x01)
#define XX_DW_VIRTUALITY_PURE_VIRTUAL UINT64_C(0x02)

/** Section IDs for xx_dwarf_get_section_data(). Unit/DIE/attribute section
 * fields use only INFO or TYPES. DWARF 5 type units live in INFO. Container
 * spellings, compressed sections and .dwo variants map to the same IDs. */
#define XX_DWARF_SECTION_INFO UINT8_C(0)
#define XX_DWARF_SECTION_TYPES UINT8_C(1)
#define XX_DWARF_SECTION_ABBREV UINT8_C(2)
#define XX_DWARF_SECTION_STR UINT8_C(3)
#define XX_DWARF_SECTION_LINE UINT8_C(4)
#define XX_DWARF_SECTION_LINE_STR UINT8_C(5)
#define XX_DWARF_SECTION_STR_OFFSETS UINT8_C(6)
#define XX_DWARF_SECTION_ADDR UINT8_C(7)
#define XX_DWARF_SECTION_LOC UINT8_C(8)
#define XX_DWARF_SECTION_LOCLISTS UINT8_C(9)
#define XX_DWARF_SECTION_RANGES UINT8_C(10)
#define XX_DWARF_SECTION_RNGLISTS UINT8_C(11)
#define XX_DWARF_SECTION_FRAME UINT8_C(12)
#define XX_DWARF_SECTION_COUNT UINT8_C(13)

/** Value used by the die_index, parent_index, first_child_index and
 * next_sibling_index fields when there is no such DIE. */
#define XX_DWARF_INDEX_NONE UINT32_MAX

typedef enum xx_dwarf_value_kind_e {
    XX_DWARF_VALUE_NONE = 0,
    XX_DWARF_VALUE_UNSIGNED,
    XX_DWARF_VALUE_SIGNED,
    XX_DWARF_VALUE_STRING,
    /* ref1/2/4/8/udata: unsigned_value is normalized to an offset in the
     * referencing DIE's section. ref_addr always targets .debug_info,
     * regardless of attribute.section (which identifies the stored bytes).
     * ref_sup4/8 and GNU_ref_alt target an unloaded supplementary file. */
    XX_DWARF_VALUE_REFERENCE,
    XX_DWARF_VALUE_BLOCK,
    /* Unresolved addrx/GNU_addr_index: unsigned_value is an index, NEVER an
     * address. Resolved values have kind UNSIGNED and retain the original
     * index in data_offset. */
    XX_DWARF_VALUE_ADDRESS_INDEX,
    /* strx/GNU_str_index: unsigned_value remains an index. string_value is
     * the resolved string, or NULL when the table/entry is unavailable. */
    XX_DWARF_VALUE_STRING_INDEX,
    /* loclistx/rnglistx: unsigned_value is a table index, not an offset. */
    XX_DWARF_VALUE_LOCLIST_INDEX,
    XX_DWARF_VALUE_RNGLIST_INDEX,
    /* DW_FORM_ref_sig8: unsigned_value holds the 8-byte type signature; use
     * xx_dwarf_resolve_type_signature() to find the referenced type DIE. */
    XX_DWARF_VALUE_TYPE_SIGNATURE
} xx_dwarf_value_kind_t;

typedef struct xx_dwarf_attribute {
    uint64_t name;
    uint64_t form;
    xx_dwarf_value_kind_t kind;
    uint64_t unsigned_value;
    int64_t signed_value;
    uint64_t data_offset;
    uint64_t data_size;
    const char *string_value;
    uint32_t unit_index;
    uint8_t section;
} xx_dwarf_attribute;

typedef struct xx_dwarf_die {
    uint64_t offset;
    uint64_t abbreviation_code;
    uint64_t tag;
    uint32_t unit_index;
    uint32_t depth;
    uint32_t attribute_index;
    uint32_t attribute_count;
    bool has_children;
    uint32_t parent_index;
    uint32_t first_child_index;
    uint32_t next_sibling_index;
    uint8_t section;
} xx_dwarf_die;

typedef struct xx_dwarf_unit {
    uint64_t offset;
    uint64_t length;
    uint64_t abbreviation_offset;
    uint64_t type_signature;
    uint64_t type_offset;
    uint64_t dwo_id;
    uint64_t statement_list;
    uint64_t string_offsets_base;
    uint64_t address_base;
    uint64_t range_lists_base;
    uint64_t location_lists_base;
    uint32_t die_index;
    uint32_t die_count;
    uint16_t version;
    uint8_t unit_type;
    uint8_t address_size;
    uint8_t offset_size;
    const char *name;
    const char *compilation_directory;
    const char *producer;
    uint8_t section;
} xx_dwarf_unit;

typedef struct xx_dwarf_abbreviation {
    uint64_t table_offset;
    uint64_t offset;
    uint64_t code;
    uint64_t tag;
    uint32_t attribute_spec_index;
    uint32_t attribute_spec_count;
    bool has_children;
} xx_dwarf_abbreviation;

typedef struct xx_dwarf_attribute_spec {
    uint64_t name;
    uint64_t form;
    int64_t implicit_constant;
} xx_dwarf_attribute_spec;

typedef struct xx_dwarf_line_file {
    uint64_t line_program_offset;
    uint64_t directory_index;
    uint64_t timestamp;
    uint64_t size;
    uint8_t md5[16];
    bool has_md5;
    const char *name;
    const char *path;
} xx_dwarf_line_file;

typedef struct xx_dwarf_line_row {
    uint64_t line_program_offset;
    uint64_t address;
    uint64_t discriminator;
    uint32_t file_index;
    uint32_t line;
    uint32_t column;
    uint32_t isa;
    bool is_statement;
    bool basic_block;
    bool end_sequence;
    bool prologue_end;
    bool epilogue_begin;
} xx_dwarf_line_row;

/** One debug section supplied by the caller of xx_dwarf_open_sections().
 * name uses the container spelling (".debug_info", ".debug_info.dwo",
 * ".zdebug_info" or the Mach-O "__debug_*" / "__zdebug_*" forms); data is copied by the
 * reader, so the caller keeps ownership.  address is the load address of the
 * section (0 inside relocatable objects) and is currently informational. */
typedef struct xx_dwarf_section {
    const char *name;
    const uint8_t *data;
    uint64_t size;
    uint64_t address;
} xx_dwarf_section;

/** A caller-supplied set of debug sections.  big_endian describes the byte
 * order of the DWARF data; address_size (1, 2, 4 or 8) is the fallback pointer
 * size for line programs that no compile unit claims. */
typedef struct xx_dwarf_section_set {
    const xx_dwarf_section *sections;
    uint64_t section_count;
    bool big_endian;
    uint8_t address_size;
} xx_dwarf_section_set;

typedef struct xx_dwarf xx_dwarf;

/** Detect the container (ELF 32/64 LE/BE, PE image, COFF object, Mach-O 32/64
 * or the first slice of a fat Mach-O) and load its DWARF sections.  ELF
 * relocations of relocatable files are applied, SHF_COMPRESSED (zlib and
 * zstd), ELF .zdebug_ and Mach-O __zdebug_ (zlib-gnu: "ZLIB" + big-endian
 * size + zlib) sections are decoded; simple Mach-O object relocations
 * (unsigned absolute) are applied, others are left unrelocated and counted by
 * xx_dwarf_get_number_of_unhandled_relocations().  Split DWARF .dwo files are
 * opened on their own through their ".debug_*.dwo" sections.  Supports DWARF
 * 2 through 5 units (including DWARF 4 .debug_types and DWARF 5 type units),
 * abbreviations and forms, and DWARF 2 through 5 line programs. */
XXFC_API xx_dwarf *xx_dwarf_open(xx_io_device *device, xx_pd_struct *pd);
/** Like xx_dwarf_open(), but with the two container behaviours the Qt
 * XDWARF reader (behind xdwarfdump --export) has: relocations of
 * relocatable files are left unapplied so attribute values keep the bytes
 * stored in the file, and when a debug section name repeats only the first
 * section is kept instead of concatenating the contributions. This is the
 * view the declaration exporter uses. */
XXFC_API xx_dwarf *xx_dwarf_open_unrelocated(xx_io_device *device, xx_pd_struct *pd);
/** Like xx_dwarf_open(), but picks slice slice_index of a fat Mach-O (slice 0
 * is also used for thin files). */
XXFC_API xx_dwarf *xx_dwarf_open_fat_slice(xx_io_device *device, uint32_t slice_index, xx_pd_struct *pd);
/** Build a reader from caller-supplied sections.  Section data is copied;
 * ".zdebug_" and "__zdebug_" sections are zlib-decoded. Repeated .debug_info/.debug_types
 * sections are concatenated in input order; returned offsets refer to this
 * combined view. The caller applies relocations. */
XXFC_API xx_dwarf *xx_dwarf_open_sections(const xx_dwarf_section_set *sections, xx_pd_struct *pd);
/** Status of the additive checked opens; legacy opens keep their contract. */
typedef enum xx_dwarf_open_status {
    XX_DWARF_OPEN_OK = 0,
    XX_DWARF_OPEN_OUT_OF_MEMORY = 1,
    XX_DWARF_OPEN_BAD_FORMAT = 2
} xx_dwarf_open_status;
/** Checked opens report this reader's allocation failures (including optional
 * line parsing) and return no reader on failure. Callback allocations do not
 * affect the status. Nested ELF/container allocations are checked; zlib/zstd
 * decoder-internal OOM cannot be distinguished from malformed compressed data.
 * shared_sections is the OR of (UINT32_C(1) << XX_DWARF_SECTION_x). Selected
 * unique uncompressed sections are borrowed and must outlive the reader.
 * Masked .zdebug_/__zdebug_ sections are copied and decoded. Every borrowed or
 * copied section has the same 512 MiB input/decoded limit. Other sections are
 * copied as in xx_dwarf_open_sections(). Duplicate borrowed unit sections fail.
 */
XXFC_API xx_dwarf *xx_dwarf_open_sections_shared(const xx_dwarf_section_set *sections, xx_pd_struct *pd,
                                               uint32_t shared_sections, xx_dwarf_open_status *status);
/** Also borrow the already parsed line files/rows/index from lines (non-NULL),
 * without parsing .debug_line again. lines and all borrowed bytes must outlive
 * the returned reader. Use for split CUs inheriting the skeleton line context.
 * Lifetimes are transitive: if lines itself borrows from another reader, that
 * reader must outlive the result too. The source-file list of the returned
 * reader holds only its own units' names, not the files of the borrowed rows.
 * A NULL status keeps the legacy rule for all opens: a usable reader is still
 * returned after an allocation failure in optional line parsing. */
XXFC_API xx_dwarf *xx_dwarf_open_sections_shared_lines(const xx_dwarf_section_set *sections, xx_pd_struct *pd,
                                                     uint32_t shared_sections, const xx_dwarf *lines,
                                                     xx_dwarf_open_status *status);
/** Checked device opens with the same container behaviour as their legacy
 * counterparts. A non-NULL status rejects all reader allocation failures,
 * including optional line parsing; NULL retains the legacy open contract. */
XXFC_API xx_dwarf *xx_dwarf_open_checked(xx_io_device *device, xx_pd_struct *pd, xx_dwarf_open_status *status);
XXFC_API xx_dwarf *xx_dwarf_open_unrelocated_checked(xx_io_device *device, xx_pd_struct *pd, xx_dwarf_open_status *status);
XXFC_API xx_dwarf *xx_dwarf_open_fat_slice_checked(xx_io_device *device, uint32_t slice_index,
                                                 xx_pd_struct *pd, xx_dwarf_open_status *status);
/** Build a reader from an already opened ELF image (see xx_elf.h). */
XXFC_API xx_dwarf *xx_dwarf_open_elf(const struct xx_elf *elf, xx_pd_struct *pd);
XXFC_API void xx_dwarf_free(xx_dwarf *dwarf);
/** Byte order of the loaded DWARF sections (false for NULL). */
XXFC_API bool xx_dwarf_is_big_endian(const xx_dwarf *dwarf);
/** Borrow the loaded, decompressed and container-relocated section bytes.
 * Valid until xx_dwarf_free(); size may be NULL. Returns NULL and writes 0
 * for an absent section, invalid ID or NULL reader. INFO/TYPES may contain
 * concatenated contributions; other repeated sections retain the first.
 * Location/range/frame payloads are exposed without decoding their contents. */
XXFC_API const uint8_t *xx_dwarf_get_section_data(const xx_dwarf *dwarf, uint32_t section, uint64_t *size);

/** True when .debug_line was absent or every present line program was valid.
 * A malformed optional line table is isolated from otherwise valid DIE data. */
XXFC_API bool xx_dwarf_has_valid_line_table(const xx_dwarf *dwarf);
/** Number of container relocations that were recognized but not applied
 * (unsupported kind); the affected values stay as stored in the file. */
XXFC_API uint64_t xx_dwarf_get_number_of_unhandled_relocations(const xx_dwarf *dwarf);

XXFC_API uint64_t xx_dwarf_get_number_of_units(const xx_dwarf *dwarf);
XXFC_API const xx_dwarf_unit *xx_dwarf_get_unit(const xx_dwarf *dwarf, uint64_t index);
XXFC_API uint64_t xx_dwarf_get_number_of_abbreviations(const xx_dwarf *dwarf);
XXFC_API const xx_dwarf_abbreviation *xx_dwarf_get_abbreviation(const xx_dwarf *dwarf, uint64_t index);
XXFC_API const xx_dwarf_attribute_spec *xx_dwarf_get_abbreviation_attribute(const xx_dwarf *dwarf, const xx_dwarf_abbreviation *abbreviation, uint64_t index);
XXFC_API uint64_t xx_dwarf_get_number_of_dies(const xx_dwarf *dwarf);
XXFC_API const xx_dwarf_die *xx_dwarf_get_die(const xx_dwarf *dwarf, uint64_t index);
XXFC_API const xx_dwarf_attribute *xx_dwarf_get_die_attribute(const xx_dwarf *dwarf, const xx_dwarf_die *die, uint64_t index);
XXFC_API const xx_dwarf_attribute *xx_dwarf_find_die_attribute(const xx_dwarf *dwarf, const xx_dwarf_die *die, uint64_t name);
/** Return a bounded view of an expression or block attribute.  The pointer is
 * owned by dwarf and remains valid until xx_dwarf_free(). */
XXFC_API const uint8_t *xx_dwarf_get_attribute_block(const xx_dwarf *dwarf, const xx_dwarf_attribute *attribute);
XXFC_API const xx_dwarf_die *xx_dwarf_find_die(const xx_dwarf *dwarf, uint64_t tag, const char *name, uint64_t start_index);
/** Locate the DIE that starts at section offset offset of the XX_DWARF_SECTION_*
 * section, using binary searches over the unit and DIE tables. */
XXFC_API const xx_dwarf_die *xx_dwarf_find_die_at_offset(const xx_dwarf *dwarf, uint32_t section, uint64_t offset);

/** Tree navigation; return NULL when there is no such DIE. */
XXFC_API const xx_dwarf_die *xx_dwarf_get_die_parent(const xx_dwarf *dwarf, const xx_dwarf_die *die);
XXFC_API const xx_dwarf_die *xx_dwarf_get_die_first_child(const xx_dwarf *dwarf, const xx_dwarf_die *die);
XXFC_API const xx_dwarf_die *xx_dwarf_get_die_next_sibling(const xx_dwarf *dwarf, const xx_dwarf_die *die);

/** Find the DWARF 4/DWARF 5 type unit whose header carries type signature. */
XXFC_API const xx_dwarf_unit *xx_dwarf_find_unit_by_signature(const xx_dwarf *dwarf, uint64_t signature);
/** Resolve a DW_FORM_ref_sig8 value to the type DIE of its type unit. */
XXFC_API const xx_dwarf_die *xx_dwarf_resolve_type_signature(const xx_dwarf *dwarf, uint64_t signature);

XXFC_API uint64_t xx_dwarf_get_number_of_line_files(const xx_dwarf *dwarf);
XXFC_API const xx_dwarf_line_file *xx_dwarf_get_line_file(const xx_dwarf *dwarf, uint64_t index);
XXFC_API uint64_t xx_dwarf_get_number_of_line_rows(const xx_dwarf *dwarf);
XXFC_API const xx_dwarf_line_row *xx_dwarf_get_line_row(const xx_dwarf *dwarf, uint64_t index);
/** Return the address-line view used by debugger/source lookup consumers.
 * The first row for an address is retained, later rows with that address and
 * the same line are omitted, and rows for a different line are retained. */
XXFC_API uint64_t xx_dwarf_get_number_of_address_line_rows(const xx_dwarf *dwarf);
XXFC_API const xx_dwarf_line_row *xx_dwarf_get_address_line_row(const xx_dwarf *dwarf, uint64_t index);
/** Unique source paths referenced by address-line rows plus compilation-unit
 * source paths.  Strings are owned by dwarf. */
XXFC_API uint64_t xx_dwarf_get_number_of_source_files(const xx_dwarf *dwarf);
XXFC_API const char *xx_dwarf_get_source_file(const xx_dwarf *dwarf, uint64_t index);
/** Return the non-end-sequence row with the greatest biased address <= address
 * across all programs/sequences (last row wins ties). Sequence ends do not
 * bound the search, so gaps/past-end queries may return an earlier sequence's
 * row. Rows whose address + address_bias overflows are ignored. */
XXFC_API const xx_dwarf_line_row *xx_dwarf_find_line_row(const xx_dwarf *dwarf, uint64_t address, uint64_t address_bias);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_DWARF_H */
