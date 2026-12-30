# Hosted runtime and image readers needed by a selected native emulator.
option(XXFC_EMUL_WIDGETS "Include process I/O and thread services for hosted emulator widgets" OFF)
option(XXFC_EMUL_DEBUGSCRIPT "Include the interpreter and file helpers for emulator debugger scripts" OFF)
option(XXFC_EMUL_FILESYSTEM "Include directory listings and path helpers" OFF)
option(XXFC_EMUL_IMAGES "Include the common image codecs (BMP, PNM, PNG, QOI, TGA, JPEG)" OFF)
option(XXFC_EMUL_SETTINGS "Include the settings store and the shortcut lists" OFF)
option(XXFC_EMUL_DIE "Include the Detect It Easy signature scanner" OFF)
set(_xxfc_native_windows OFF)
if(NOT DEFINED XXFC_EMUL_READERS OR "windows" IN_LIST XXFC_EMUL_READERS)
    set(_xxfc_native_windows ON)
endif()
if(XXFC_EMUL_WIDGETS)
    list(APPEND XXFC_EMUL_WIDGET_SOURCES src/io/xx_io_process.c)
endif()
# VM stepping and the Windows CAB reader both use thread services.
if(XXFC_EMUL_WIDGETS OR XXFC_EMUL_DEBUGSCRIPT OR XXFC_EMUL_DEX OR XXFC_EMUL_DOTNET OR _xxfc_native_windows)
    list(APPEND XXFC_EMUL_WIDGET_SOURCES src/threads/xx_threads.c)
    if(WIN32)
        list(APPEND XXFC_EMUL_WIDGET_SOURCES src/threads/platforms/xx_threads_windows.c)
    else()
        list(APPEND XXFC_EMUL_WIDGET_SOURCES src/threads/platforms/xx_threads_posix.c)
    endif()
endif()

if(XXFC_EMUL_FILESYSTEM)
    list(APPEND XXFC_EMUL_WIDGET_SOURCES src/buf/xx_buf.c src/fs/xx_fs.c)
    if(WIN32)
        list(APPEND XXFC_EMUL_WIDGET_SOURCES src/fs/platforms/xx_fs_windows.c)
    else()
        list(APPEND XXFC_EMUL_WIDGET_SOURCES src/fs/platforms/xx_fs_posix.c)
    endif()
endif()
# The Windows guest decompresses its built-in font even in a console build.
if(XXFC_EMUL_IMAGES OR _xxfc_native_windows)
    list(APPEND XXFC_EMUL_WIDGET_SOURCES
        src/algo/deflate/xx_deflate.c src/algo/deflate/xx_zlib_stream.c
        src/algo/deflate/xx_deflate_dec.c src/algo/deflate/xx_deflate_enc.c
        src/algo/deflate/platforms/xx_deflate_sse2.c
        src/algo/deflate/platforms/xx_deflate_avx2.c
        src/algo/deflate/platforms/xx_deflate_neon.c)
endif()
if(XXFC_EMUL_IMAGES)
    list(APPEND XXFC_EMUL_WIDGET_SOURCES
        src/formats/image/xx_image.c src/formats/image/xx_image_codecs.c
        src/formats/image/bmp/xx_bmp_codec.c src/formats/image/bmp/xx_bmp_rle.c
        src/formats/image/pnm/xx_pnm_codec.c src/formats/image/png/xx_png_codec.c
        src/formats/image/qoi/xx_qoi_codec.c src/formats/image/tga/xx_tga_codec.c
        src/formats/image/jpeg/xx_jpeg_codec.c)
    list(APPEND XXFC_EMUL_DEFINITIONS XXFC_IMAGE_BASIC_CODECS=1)
endif()
if(XXFC_EMUL_SETTINGS)
    list(APPEND XXFC_EMUL_WIDGET_SOURCES
        src/settings/xx_settings.c src/settings/xx_settings_ini.c
        src/settings/xx_settings_value.c src/settings/xx_shortcuts.c
        src/global/xx_settings_global.c)
    if(WIN32)
        list(APPEND XXFC_EMUL_WIDGET_SOURCES
            src/settings/platforms/xx_settings_file_windows.c src/settings/platforms/xx_settings_windows.c)
    else()
        list(APPEND XXFC_EMUL_WIDGET_SOURCES src/settings/platforms/xx_settings_file_posix.c)
        if(APPLE)
            list(APPEND XXFC_EMUL_WIDGET_SOURCES src/settings/platforms/xx_settings_macos.c)
        else()
            list(APPEND XXFC_EMUL_WIDGET_SOURCES src/settings/platforms/xx_settings_posix.c)
        endif()
    endif()
endif()

if(XXFC_EMUL_DEX)
    include("${CMAKE_CURRENT_LIST_DIR}/xxfclib_apk_emul_sources.cmake")
endif()
if(XXFC_EMUL_DOTNET OR XXFC_EMUL_DEBUGSCRIPT)
    include("${CMAKE_CURRENT_LIST_DIR}/xxfclib_dotnet_emul_sources.cmake")
endif()
if(XXFC_EMUL_DEBUGSCRIPT)
    include("${CMAKE_CURRENT_LIST_DIR}/xxfclib_family_sources.cmake")
    list(APPEND XXFC_EMUL_FORMAT_SOURCES
        src/js/xx_js_deps.c src/js/xx_js_engine.c src/js/xx_js_lex.c
        src/js/xx_js_parse.c src/js/xx_js_interp.c src/js/xx_js_value.c
        src/js/xx_js_builtins.c src/js/xx_js_bytecode.c src/js/xx_js_code.c
        src/regex/xx_regex.c src/regex/xx_regex_search.c src/regex/xx_regex_unicode.c
        src/regex/xx_regex_unicode16.c src/regex/xx_regex_js.c
        src/regex/xx_regex_js_lex.c src/regex/xx_regex_js_strings.c
        ${XXFCLIB_FAMILY_DIRECTORY_src_algo_aes} ${XXFCLIB_FAMILY_DIRECTORY_src_algo_aes_platforms}
        ${XXFCLIB_FAMILY_DIRECTORY_src_algo_lzma} ${XXFCLIB_FAMILY_DIRECTORY_src_algo_lzma_platforms}
        ${XXFCLIB_FAMILY_DIRECTORY_src_algo_lzip} ${XXFCLIB_FAMILY_DIRECTORY_src_algo_lzmat}
        ${XXFCLIB_FAMILY_DIRECTORY_src_algo_aplib}
        ${XXFCLIB_FAMILY_DIRECTORY_src_algo_andpakk_cm}
        src/formats/archive/gz/xx_gz.c)
endif()
if(_xxfc_native_windows)
    list(APPEND XXFC_EMUL_FORMAT_SOURCES
        src/algo/sha512/xx_sha512.c
        src/algo/sha/xx_sha.c src/algo/sha/xx_sha_simd.c
        src/algo/sha/platforms/xx_sha_neon.c src/algo/sha/platforms/xx_sha_arm_crypto.c
        src/algo/adler32/xx_adler32.c
        src/algo/adler32/platforms/xx_adler32_sse2.c src/algo/adler32/platforms/xx_adler32_avx2.c
        src/algo/adler32/platforms/xx_adler32_neon.c src/algo/adler32/platforms/xx_adler32_arm_dotprod.c
        src/formats/executable/pe/xx_pe_make.c
        src/formats/image/bmp/xx_bmp_rle.c
        src/formats/archive/cab/xx_cab.c
        src/algo/store/xx_store.c
        src/algo/lzx/xx_lzx.c
        src/algo/quantum/xx_quantum.c)
endif()
if("win16" IN_LIST XXFC_EMUL_READERS)
    list(APPEND XXFC_EMUL_FORMAT_SOURCES src/algo/mscompress/xx_mscompress.c)
endif()
# xxemul loads S19 images with its M680x core, whatever the guest platforms are.
list(APPEND XXFC_EMUL_FORMAT_SOURCES
    src/formats/firmware/srec/xx_srec.c
    src/algo/store/xx_store.c)
include("${CMAKE_CURRENT_LIST_DIR}/xxfclib_emul_common.cmake")

if(XXFC_EMUL_SETTINGS AND APPLE)
    target_link_libraries(xxfclib PUBLIC "-framework CoreFoundation")
endif()

if(XXFC_EMUL_DIE)
    target_include_directories(xxfclib PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/algo/bzip2")
    target_link_libraries(xxfclib PRIVATE cdisasm::cdisasm)
    if(APPLE)
        target_link_libraries(xxfclib PUBLIC "-framework CoreFoundation")
    endif()
endif()

if(XXFC_EMUL_DEBUGSCRIPT)
    # The gzip translation unit shares a writer with bzip2 and XZ.
    # Select the normalized source path used by the target.
    get_target_property(_xxfc_gzip_source xxfclib SOURCES)
    list(FILTER _xxfc_gzip_source INCLUDE REGEX "/gz/xx_gz[.]c$")
    set_property(SOURCE ${_xxfc_gzip_source}
        APPEND PROPERTY COMPILE_DEFINITIONS XFU_SUPPORT_FORMAT_GZ=1)
endif()
if(XXFC_EMUL_DEBUGSCRIPT AND MSVC AND CMAKE_C_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|AMD64)$")
    enable_language(ASM_MASM)
    target_sources(xxfclib PRIVATE src/algo/lzma/asm/lzma_windows_x64.asm)
endif()
