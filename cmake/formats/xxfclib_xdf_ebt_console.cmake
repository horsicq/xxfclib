# XDF EBT archive family (readers only).
include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../xxfclib_family_console.cmake")
xxfclib_add_family_console(xdf_ebt
    FORMATS XDF_EBT
    CODECS adler32 deflate lzma sha
    SOURCES
        src/formats/archive/7zip/xx_7zip_branch.c
        src/formats/archive/xdf_ebt/xx_xdf_ebt.c
        src/formats/archive/xdf_ebt/xx_xdf_ebt_extractor.c)
