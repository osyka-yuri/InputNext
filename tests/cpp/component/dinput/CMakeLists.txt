function(inputnext_add_dinput_system_fixture target output_name def_name x86_def_name)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        set(fixture_def "fixtures/${x86_def_name}")
    else()
        set(fixture_def "fixtures/${def_name}")
    endif()
    add_library(${target} SHARED
        fixtures/system_dinput_fixture.cpp
        "${fixture_def}"
    )
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME "${output_name}"
        PREFIX ""
        WINDOWS_EXPORT_ALL_SYMBOLS OFF
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixtures"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixtures"
        PDB_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixtures"
    )
    # Mock system DLLs model exact Win32/Wine export ordinals without sanitizer runtime exports.
    inputnext_configure_target(${target} WITHOUT_SANITIZER)
endfunction()

inputnext_add_dinput_system_fixture(
    inputnext_dinput_system_ordinal1_fixture dinput8_ordinal1 ordinal1.def ordinal1_x86.def)
inputnext_add_dinput_system_fixture(
    inputnext_dinput_system_ordinal1_6_fixture dinput8_ordinal1_6 ordinal1_6.def ordinal1_6_x86.def)
inputnext_add_dinput_system_fixture(
    inputnext_dinput_system_ordinal6_only_fixture dinput8_ordinal6_only ordinal6_only.def ordinal6_only_x86.def)

add_executable(inputnext_dinput_root_tests
    root_tests.cpp
    buffered_events_tests.cpp
    discovery_tests.cpp
    system_input_tests.cpp)
target_include_directories(inputnext_dinput_root_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/tests")
target_compile_definitions(inputnext_dinput_root_tests PRIVATE
    INPUTNEXT_DINPUT_FIXTURE_DIRECTORY="$<TARGET_FILE_DIR:inputnext_dinput_system_ordinal1_fixture>")
target_link_libraries(inputnext_dinput_root_tests PRIVATE
    inputnext_dinput dinput8 dxguid Catch2::Catch2WithMain)
inputnext_configure_target(inputnext_dinput_root_tests)
add_dependencies(inputnext_dinput_root_tests
    inputnext_dinput_system_ordinal1_fixture
    inputnext_dinput_system_ordinal1_6_fixture
    inputnext_dinput_system_ordinal6_only_fixture)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/results")
catch_discover_tests(inputnext_dinput_root_tests
    ADD_TAGS_AS_LABELS
    PROPERTIES TIMEOUT 20
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/results"
    OUTPUT_SUFFIX .txt)
