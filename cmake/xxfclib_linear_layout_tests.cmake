# LE/LX raw layout accessors (xx_linear_get_* / xx_linear_expand_page):
# damaged copies of real corpus files (written in memory by the test) and an
# independent Python oracle over the real LE/LX corpus.
option(XXFC_BUILD_LINEAR_LAYOUT_TESTS "Build LE/LX layout accessor tests" ${XXFC_BUILD_TESTS})
set(XXFC_LINEAR_CORPUS_DIR "F:/out_iso/out_tmp2" CACHE PATH "Real LE/LX corpus root (LE and LX subfolders)")
if(XXFC_BUILD_LINEAR_LAYOUT_TESTS)
    enable_testing()
    add_executable(test_linear_layout "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_linear_layout.c")
    target_link_libraries(test_linear_layout PRIVATE xxfclib::xxfclib)
    if(MSVC)
        target_compile_definitions(test_linear_layout PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(test_linear_layout PRIVATE /W4)
    endif()
    set(_xxfc_linear_files
        "${XXFC_LINEAR_CORPUS_DIR}/LE/Operation system/Windows[80386, 16SEG, EXE]/fc85cf3efbe4a3606b85df290ae0e496_S3INFO.VXD"
        "${XXFC_LINEAR_CORPUS_DIR}/LE/Compiler/Open Watcom C_C++[1988-2002]/75fad7093386de3da4901d513ca9820c_MOVETABL.EXE"
        "${XXFC_LINEAR_CORPUS_DIR}/LX/Operation system/OS_2[80386, 32-bit, EXE]/536071c10adc28f7e862d53a749b9949_STARSHIP.DLL"
        "${XXFC_LINEAR_CORPUS_DIR}/LX/Operation system/OS_2[80386, 32-bit, EXE]/189573cdc75c9ed36eaa2ed2ebe89cb7_PMGAME.DLL")
    set(_xxfc_linear_have ON)
    foreach(_file IN LISTS _xxfc_linear_files)
        if(NOT EXISTS "${_file}")
            set(_xxfc_linear_have OFF)
        endif()
    endforeach()
    if(_xxfc_linear_have)
        add_test(NAME xxfc.linear.layout COMMAND test_linear_layout ${_xxfc_linear_files})
        set_tests_properties(xxfc.linear.layout PROPERTIES TIMEOUT 900)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(NAME xxfc.linear.layout_oracle
                COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/linear_layout_oracle.py"
                    "$<TARGET_FILE:test_linear_layout>" --root "${XXFC_LINEAR_CORPUS_DIR}/LX" ${_xxfc_linear_files})
            set_tests_properties(xxfc.linear.layout_oracle PROPERTIES TIMEOUT 1800)
        endif()
    else()
        message(STATUS "xxfclib: LE/LX corpus not found under ${XXFC_LINEAR_CORPUS_DIR}; layout tests not registered")
    endif()
    unset(_xxfc_linear_files)
    unset(_xxfc_linear_have)
endif()
