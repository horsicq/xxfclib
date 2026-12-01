option(XXFC_BUILD_CTYPE_TESTS "Build the format-neutral C/C++ type writer regression test" OFF)
if(XXFC_BUILD_CTYPE_TESTS)
    enable_testing()
    add_executable(xxfc_ctype_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ctype.c")
    set_target_properties(xxfc_ctype_test PROPERTIES EXCLUDE_FROM_ALL FALSE)
    target_link_libraries(xxfc_ctype_test PRIVATE xxfclib::xxfclib)
    if(MSVC)
        target_compile_options(xxfc_ctype_test PRIVATE /W4 /utf-8)
        target_compile_definitions(xxfc_ctype_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(xxfc_ctype_test PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME xxfc_ctype COMMAND xxfc_ctype_test)
    set_tests_properties(xxfc_ctype PROPERTIES LABELS ctype TIMEOUT 60)

    add_executable(xxfc_ctype_walk_test tests/test_ctype_walk.c)
    target_compile_definitions(xxfc_ctype_walk_test PRIVATE XXFC_STATIC)
    set_target_properties(xxfc_ctype_walk_test PROPERTIES EXCLUDE_FROM_ALL FALSE)
    target_link_libraries(xxfc_ctype_walk_test PRIVATE xxfclib::xxfclib)
    if(MSVC)
        target_compile_options(xxfc_ctype_walk_test PRIVATE /W4 /WX /utf-8)
        target_compile_definitions(xxfc_ctype_walk_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(xxfc_ctype_walk_test PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME xxfc_ctype_walk COMMAND xxfc_ctype_walk_test)
    set_tests_properties(xxfc_ctype_walk PROPERTIES LABELS ctype TIMEOUT 5)

    add_executable(xxfc_ctype_oom_test
        tests/test_ctype_oom.c
        src/types/xx_ctype.c
        src/types/xx_ctype_header.c
        src/types/xx_ctype_header_msvc.inc
        src/memory/xx_arena.c
        src/memory/xx_mem_array.c
        src/buf/xx_buf.c
        src/buf/xx_buf_text.c)
    set_target_properties(xxfc_ctype_oom_test PROPERTIES EXCLUDE_FROM_ALL FALSE)
    target_include_directories(xxfc_ctype_oom_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_definitions(xxfc_ctype_oom_test PRIVATE XXFC_STATIC)
    if(MSVC)
        target_compile_options(xxfc_ctype_oom_test PRIVATE /W4 /WX /utf-8)
        target_compile_definitions(xxfc_ctype_oom_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(xxfc_ctype_oom_test PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME xxfc_ctype_oom COMMAND xxfc_ctype_oom_test)
    set_tests_properties(xxfc_ctype_oom PROPERTIES LABELS ctype TIMEOUT 60)
endif()
