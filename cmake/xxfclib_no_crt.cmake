# Standard-name compatibility is private to the /NODEFAULTLIB DLL.
# No startup/exit object is included: /ENTRY:DllMain remains the owner.
set(XXFC_NO_CRT_SOURCES
    src/crt/xx_crt_fmt.c
    src/crt/xx_crt_scan.c
    src/crt/xx_crt_strtod.c
    src/crt/xx_crt_conv.c
    src/crt/xx_crt_qsort.c
    src/crt/xx_crt_ctype.c
    src/crt/xx_crt_string.c
    src/crt/xx_crt_math.c
    src/crt/xx_ms_log2.c
    src/crt/xx_crt_time.c
    src/crt/xx_crt_scale.c
    src/crt/platforms/xx_crt_windows.c
    src/crt/platforms/xx_crt_stdio_windows.c
    src/crt/platforms/xx_crt_tls_windows.c
    src/crt/platforms/xx_crt_math_windows.c)

# Reusing the cores must not expand the DLL's public export surface.
# XXFC_STATIC takes precedence over XXFC_BUILD_SHARED in XXFC_API.
# TARGET_DIRECTORY is available starting with CMake 3.18. Guard the
# definition by consuming target as well, since directory scope may contain
# other targets compiling the same source. Keep the 3.14 project minimum.
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.18")
    set_source_files_properties(${XXFC_NO_CRT_SOURCES}
        TARGET_DIRECTORY ${target} PROPERTIES COMPILE_DEFINITIONS
        "$<$<STREQUAL:$<TARGET_PROPERTY:NAME>,${target}>:XXFC_STATIC>")
else()
    set_source_files_properties(${XXFC_NO_CRT_SOURCES}
        PROPERTIES COMPILE_DEFINITIONS
        "$<$<STREQUAL:$<TARGET_PROPERTY:NAME>,${target}>:XXFC_STATIC>")
endif()
