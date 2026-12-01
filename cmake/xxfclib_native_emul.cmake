# Hosted runtime and image readers needed by a selected native emulator.
option(XXFC_EMUL_WIDGETS "Include process I/O and thread services for hosted emulator widgets" OFF)
if(XXFC_EMUL_WIDGETS)
    set(XXFC_EMUL_WIDGET_SOURCES
        src/io/xx_io_process.c
        src/threads/xx_threads.c)
    if(WIN32)
        list(APPEND XXFC_EMUL_WIDGET_SOURCES src/threads/platforms/xx_threads_windows.c)
    else()
        list(APPEND XXFC_EMUL_WIDGET_SOURCES src/threads/platforms/xx_threads_posix.c)
    endif()
endif()

if(XXFC_EMUL_DEX)
    include("${CMAKE_CURRENT_LIST_DIR}/xxfclib_apk_emul_sources.cmake")
endif()
if(XXFC_EMUL_DOTNET)
    include("${CMAKE_CURRENT_LIST_DIR}/xxfclib_dotnet_emul_sources.cmake")
endif()
if(NOT DEFINED XXFC_EMUL_READERS OR "windows" IN_LIST XXFC_EMUL_READERS)
    list(APPEND XXFC_EMUL_FORMAT_SOURCES src/formats/executable/pe/xx_pe_make.c)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/xxfclib_emul_common.cmake")
