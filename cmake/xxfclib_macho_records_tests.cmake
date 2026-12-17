option(XXFC_BUILD_MACHO_RECORDS_TESTS "Build bounded Mach-O linkedit record tests" OFF)
if(XXFC_BUILD_TESTS OR XXFC_BUILD_MACHO_RECORDS_TESTS)
    enable_testing()
    add_executable(test_macho_records tests/test_macho_records.c)
    target_link_libraries(test_macho_records PRIVATE xxfclib::xxfclib)
    if(MSVC)
        target_compile_options(test_macho_records PRIVATE /W4 /WX)
        target_compile_definitions(test_macho_records PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    add_test(NAME xxfc.macho.records COMMAND test_macho_records)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME xxfc.macho_records_oracle
            COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_macho_records_oracle.py"
                $<TARGET_FILE:test_macho_records> "F:/ownCloud_build/CXMachOViewer/testfiles/bin"
                "${CMAKE_CURRENT_BINARY_DIR}/macho_records_oracle")
        set_tests_properties(xxfc.macho_records_oracle PROPERTIES TIMEOUT 300)
    endif()
endif()
