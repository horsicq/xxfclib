# Sony SCEUF and SLB2 update packages (read only).
include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../xxfclib_family_console.cmake")
xxfclib_add_family_console(sony_pup
    FORMATS SONY_PS3_PUP
    SOURCES
        src/formats/game/sony_pup/xx_sony_pup.c
        src/formats/game/sony_pup/xx_sony_pup_extractor.c)
