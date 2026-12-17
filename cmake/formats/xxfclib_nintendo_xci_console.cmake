# Nintendo Switch gamecard images (read only).
include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../xxfclib_family_console.cmake")
xxfclib_add_family_console(nintendo_xci
    FORMATS NINTENDO_XCI
    CODECS sha
    SOURCES
        src/formats/game/nintendo_xci/xx_nintendo_xci.c
        src/formats/game/nintendo_xci/xx_nintendo_xci_extractor.c)
