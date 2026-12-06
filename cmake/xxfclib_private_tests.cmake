# Register the surviving private tests here. The legacy private_tests list also
# names deleted LZ4 and JSON sources; keep those dead targets out of the build.
include_guard(GLOBAL)

set(_xxfc_radare2_fixture_dir "${CMAKE_CURRENT_SOURCE_DIR}/private_tests/fixtures")

function(xxfc_add_radare2_private_test target source)
    add_executable(${target} "${CMAKE_CURRENT_SOURCE_DIR}/private_tests/${source}")
    target_link_libraries(${target} PRIVATE xxfclib::xxfclib)
    if(MSVC)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -UNDEBUG)
    endif()
endfunction()

xxfc_add_radare2_private_test(xxfc_private_radare2_formats test_radare2_formats.c)
add_test(NAME xxfc_private_radare2_formats
    COMMAND xxfc_private_radare2_formats "${_xxfc_radare2_fixture_dir}/format_cases.tsv")

xxfc_add_radare2_private_test(xxfc_private_radare2_pe_exception test_radare2_pe_exception.c)
set(XXFC_RADARE2_TESTBINS "" CACHE PATH
    "Optional Radare2 testbins checkout used by private format compatibility tests")
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_pe_exception
        COMMAND xxfc_private_radare2_pe_exception "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_pe_exception COMMAND xxfc_private_radare2_pe_exception)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_macho_exceptions test_radare2_macho_exceptions.c)
add_test(NAME xxfc_private_radare2_macho_exceptions
    COMMAND xxfc_private_radare2_macho_exceptions "${_xxfc_radare2_fixture_dir}/mach0_ClassCpp.out")

xxfc_add_radare2_private_test(xxfc_private_radare2_elf_core_notes test_radare2_elf_core_notes.c)
add_test(NAME xxfc_private_radare2_elf_core_notes
    COMMAND xxfc_private_radare2_elf_core_notes "${_xxfc_radare2_fixture_dir}/elf_core_notes.tsv")

xxfc_add_radare2_private_test(xxfc_private_radare2_axml_unit test_radare2_axml_unit.c)
add_test(NAME xxfc_private_radare2_axml_unit COMMAND xxfc_private_radare2_axml_unit)

xxfc_add_radare2_private_test(xxfc_private_radare2_asn1 test_radare2_asn1.c)
add_test(NAME xxfc_private_radare2_asn1 COMMAND xxfc_private_radare2_asn1)

xxfc_add_radare2_private_test(xxfc_private_radare2_portable_formats test_radare2_portable_formats.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_portable_formats
        COMMAND xxfc_private_radare2_portable_formats
            "${_xxfc_radare2_fixture_dir}/pef_vim_imports.tsv"
            "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_portable_formats COMMAND xxfc_private_radare2_portable_formats)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_cil_smd test_radare2_cil_smd.c)
add_test(NAME xxfc_private_radare2_cil_smd
    COMMAND xxfc_private_radare2_cil_smd "${_xxfc_radare2_fixture_dir}")

xxfc_add_radare2_private_test(xxfc_private_dotnet_metadata test_dotnet_metadata.c)
add_test(NAME xxfc_private_dotnet_metadata
    COMMAND xxfc_private_dotnet_metadata "${_xxfc_radare2_fixture_dir}/dotnet_all_tables.exe")

xxfc_add_radare2_private_test(xxfc_private_radare2_linear_formats test_radare2_linear_formats.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_linear_formats
        COMMAND xxfc_private_radare2_linear_formats "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_linear_formats COMMAND xxfc_private_radare2_linear_formats)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_testbin_formats test_radare2_testbin_formats.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_testbin_formats
        COMMAND xxfc_private_radare2_testbin_formats
            "${_xxfc_radare2_fixture_dir}/testbin_format_matrix.tsv"
            "${XXFC_RADARE2_TESTBINS}")
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_ne test_radare2_ne.c)
# The NE DataStructs checks need the .xxds scripts, which live in the
# xxdatastructs library next to xxfclib. Without it they are skipped.
get_filename_component(_xxfc_xxdatastructs_dir "${CMAKE_CURRENT_LIST_DIR}/../../xxdatastructs" ABSOLUTE)
if(NOT TARGET xxdatastructs::xxdatastructs AND EXISTS "${_xxfc_xxdatastructs_dir}/CMakeLists.txt")
    set(XXDATASTRUCTS_BUILD_TESTS OFF)
    set(XXDATASTRUCTS_BUILD_TOOLS OFF)
    add_subdirectory("${_xxfc_xxdatastructs_dir}" "${CMAKE_CURRENT_BINARY_DIR}/xxdatastructs" EXCLUDE_FROM_ALL)
endif()
unset(_xxfc_xxdatastructs_dir)
if(TARGET xxdatastructs::xxdatastructs)
    target_link_libraries(xxfc_private_radare2_ne PRIVATE xxdatastructs::xxdatastructs)
    target_compile_definitions(xxfc_private_radare2_ne PRIVATE XXFC_TEST_HAS_XXDATASTRUCTS=1)
endif()
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_ne
        COMMAND xxfc_private_radare2_ne "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_ne COMMAND xxfc_private_radare2_ne)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_small_formats test_radare2_small_formats.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_small_formats
        COMMAND xxfc_private_radare2_small_formats "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_small_formats COMMAND xxfc_private_radare2_small_formats)
endif()

xxfc_add_radare2_private_test(xxfc_private_data_struct_metadata test_data_struct_metadata.c)
add_test(NAME xxfc_private_data_struct_metadata COMMAND xxfc_private_data_struct_metadata)

xxfc_add_radare2_private_test(xxfc_private_radare2_bflt_cgc test_radare2_bflt_cgc.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_bflt_cgc
        COMMAND xxfc_private_radare2_bflt_cgc "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_bflt_cgc COMMAND xxfc_private_radare2_bflt_cgc)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_nro_nso test_radare2_nro_nso.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_nro_nso
        COMMAND xxfc_private_radare2_nro_nso "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_nro_nso COMMAND xxfc_private_radare2_nro_nso)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_dmp64 test_radare2_dmp64.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_dmp64
        COMMAND xxfc_private_radare2_dmp64 "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_dmp64 COMMAND xxfc_private_radare2_dmp64)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_qnx_lmf test_radare2_qnx_lmf.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_qnx_lmf
        COMMAND xxfc_private_radare2_qnx_lmf "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_qnx_lmf COMMAND xxfc_private_radare2_qnx_lmf)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_nintendo_rel test_radare2_nintendo_rel.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_nintendo_rel
        COMMAND xxfc_private_radare2_nintendo_rel "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_nintendo_rel COMMAND xxfc_private_radare2_nintendo_rel)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_pebble_som test_radare2_pebble_som.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_pebble_som
        COMMAND xxfc_private_radare2_pebble_som "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_pebble_som COMMAND xxfc_private_radare2_pebble_som)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_gresource_firmware test_radare2_gresource_firmware.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_gresource_firmware
        COMMAND xxfc_private_radare2_gresource_firmware
            "${_xxfc_radare2_fixture_dir}/gresource_firmware_cases.tsv"
            "${XXFC_RADARE2_TESTBINS}")
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_xcoff test_radare2_xcoff.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_xcoff
        COMMAND xxfc_private_radare2_xcoff "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_xcoff COMMAND xxfc_private_radare2_xcoff)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_omf_xtac test_radare2_omf_xtac.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_omf_xtac
        COMMAND xxfc_private_radare2_omf_xtac "${XXFC_RADARE2_TESTBINS}")
else()
    add_test(NAME xxfc_private_radare2_omf_xtac COMMAND xxfc_private_radare2_omf_xtac)
endif()

xxfc_add_radare2_private_test(xxfc_private_radare2_dwarf test_radare2_dwarf.c)
xxfc_add_radare2_private_test(xxfc_private_radare2_dwarf_analysis test_radare2_dwarf_analysis.c)
xxfc_add_radare2_private_test(xxfc_private_radare2_dwarf_loclists test_radare2_dwarf_loclists.c)
if(XXFC_RADARE2_TESTBINS)
    add_test(NAME xxfc_private_radare2_dwarf
        COMMAND xxfc_private_radare2_dwarf "${XXFC_RADARE2_TESTBINS}")
    add_test(NAME xxfc_private_radare2_dwarf_analysis
        COMMAND xxfc_private_radare2_dwarf_analysis "${XXFC_RADARE2_TESTBINS}")
    add_test(NAME xxfc_private_radare2_dwarf_loclists
        COMMAND xxfc_private_radare2_dwarf_loclists "${XXFC_RADARE2_TESTBINS}")
endif()

set_tests_properties(xxfc_private_radare2_formats xxfc_private_radare2_bflt_cgc
    PROPERTIES SKIP_RETURN_CODE 77)

unset(_xxfc_radare2_fixture_dir)
