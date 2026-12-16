option(XXFC_BUILD_QUICKLZ_TESTS "Build QuickLZ decoder tests" OFF)
if(XXFC_BUILD_TESTS OR XXFC_BUILD_QUICKLZ_TESTS)
    enable_testing()
    add_executable(test_quicklz "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_quicklz.c"
                               "${CMAKE_CURRENT_SOURCE_DIR}/src/algo/quicklz/xx_quicklz.c")
    target_include_directories(test_quicklz PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_definitions(test_quicklz PRIVATE XXFC_STATIC)
    add_test(NAME xxfc_quicklz COMMAND test_quicklz)
endif()
