# Bat To Exe Converter archives (read only).
include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../xxfclib_family_console.cmake")
xxfclib_add_family_console(bat_to_exe
    FORMATS BAT_TO_EXE
    CODECS md5
    SOURCES
        src/formats/executable/bat_to_exe/xx_bat_to_exe.c
        src/formats/executable/bat_to_exe/xx_bat_to_exe_extractor.c)
