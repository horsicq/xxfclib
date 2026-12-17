# Sony PlayStation 4 PKG primary records (read only).
include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../xxfclib_family_console.cmake")
xxfclib_add_family_console(sony_ps4_pkg
    FORMATS SONY_PS4_PKG
    SORT
    SOURCES
        src/formats/game/sony_ps4_pkg/xx_sony_ps4_pkg.c
        src/formats/game/sony_ps4_pkg/xx_sony_ps4_pkg_extractor.c)
