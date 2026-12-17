option(XXFC_BUILD_ELF_IMPORT_EXPORT_TESTS "Build ELF import/export stream tests" ${XXFC_BUILD_TESTS})
if(XXFC_BUILD_ELF_IMPORT_EXPORT_TESTS)
    xxfclib_require_streams(xxfclib::xxfclib IMPORT EXPORT)
    enable_testing()
    add_executable(test_elf_import_export "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_elf_import_export.c")
    target_link_libraries(test_elf_import_export PRIVATE xxfclib::xxfclib)
    if(MSVC)
        target_compile_definitions(test_elf_import_export PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(test_elf_import_export PRIVATE /W4 /utf-8)
    endif()
    add_test(NAME xxfc_elf_import_export COMMAND test_elf_import_export "${CMAKE_CURRENT_BINARY_DIR}/elf-import-export-output")
    # This surviving ELF regression carries its fixture bytes in the lane.
    add_executable(test_elf_core_notes "${CMAKE_CURRENT_SOURCE_DIR}/private_tests/test_radare2_elf_core_notes.c")
    target_link_libraries(test_elf_core_notes PRIVATE xxfclib::xxfclib)
    if(XXFC_BUILD_PROFILE STREQUAL "native_emul")
        # The focused reader profile does not otherwise include inspection.
        target_sources(test_elf_core_notes PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/formats/executable/elf/xx_elf_inspect.c")
    endif()
    if(MSVC)
        target_compile_definitions(test_elf_core_notes PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    add_test(NAME xxfc_elf_core_notes COMMAND test_elf_core_notes "${CMAKE_CURRENT_SOURCE_DIR}/private_tests/fixtures/elf_core_notes.tsv")
endif()

# BEGIN ELF TABLES AND NOTES API TESTS

if(XXFC_BUILD_ELF_IMPORT_EXPORT_TESTS)
    add_executable(test_elf_tables "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_elf_tables.c")
    target_link_libraries(test_elf_tables PRIVATE xxfclib::xxfclib)
    if(MSVC)
        target_compile_definitions(test_elf_tables PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(test_elf_tables PRIVATE /W4 /utf-8)
    endif()
    add_test(NAME xxfc_elf_tables COMMAND test_elf_tables)
    add_executable(test_elf_notes "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_elf_notes.c")
    target_link_libraries(test_elf_notes PRIVATE xxfclib::xxfclib)
    if(MSVC)
        target_compile_definitions(test_elf_notes PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(test_elf_notes PRIVATE /W4 /utf-8)
    endif()
    add_test(NAME xxfc_elf_notes COMMAND test_elf_notes)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME xxfc_elf_zero_metadata_oracle
            COMMAND "${Python3_EXECUTABLE}" -I -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_zero_metadata_oracle.py"
                --runner "$<TARGET_FILE:test_elf_tables>"
                --output "${CMAKE_CURRENT_BINARY_DIR}/elf-zero-metadata-output")
        set_tests_properties(xxfc_elf_zero_metadata_oracle PROPERTIES TIMEOUT 600)
        set_tests_properties(xxfc_elf_import_export PROPERTIES FIXTURES_SETUP xxfc_elf_import_export_fixtures)
        add_test(NAME xxfc_elf_tables_fixtures_oracle
            COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_tables_oracle.py"
                --runner "$<TARGET_FILE:test_elf_tables>"
                --fixtures "${CMAKE_CURRENT_BINARY_DIR}/elf-import-export-output"
                --output "${CMAKE_CURRENT_BINARY_DIR}/elf-tables-fixture-output")
        set_tests_properties(xxfc_elf_tables_fixtures_oracle PROPERTIES
            FIXTURES_REQUIRED xxfc_elf_import_export_fixtures TIMEOUT 600)
        set(XXFC_ELF_TABLES_CORPUS_DIR "" CACHE PATH "Optional read-only ELF corpus for independent table checks")
        set(XXFC_ELF_TABLES_MANIFEST "" CACHE FILEPATH "Optional corpus build manifest checked by the ELF table oracle")
        if(XXFC_ELF_TABLES_CORPUS_DIR)
            set(_xxfc_elf_tables_manifest_args)
            if(XXFC_ELF_TABLES_MANIFEST)
                list(APPEND _xxfc_elf_tables_manifest_args --manifest "${XXFC_ELF_TABLES_MANIFEST}")
            endif()
            add_test(NAME xxfc_elf_tables_corpus_oracle
                COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_tables_oracle.py"
                    --runner "$<TARGET_FILE:test_elf_tables>"
                    --corpus "${XXFC_ELF_TABLES_CORPUS_DIR}"
                    ${_xxfc_elf_tables_manifest_args}
                    --output "${CMAKE_CURRENT_BINARY_DIR}/elf-tables-corpus-output")
            set_tests_properties(xxfc_elf_tables_corpus_oracle PROPERTIES TIMEOUT 1200)
            add_test(NAME xxfc_elf_notes_corpus_oracle
                COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_notes_oracle.py"
                    --exe "$<TARGET_FILE:test_elf_notes>" --corpus "${XXFC_ELF_TABLES_CORPUS_DIR}"
                    --output-dir "${CMAKE_CURRENT_BINARY_DIR}/elf-notes-corpus-output")
            set_tests_properties(xxfc_elf_notes_corpus_oracle PROPERTIES TIMEOUT 600)
        endif()
    endif()
endif()
# END ELF TABLES AND NOTES API TESTS
