add_executable(inputnext_runtime_session_tests
    keyboard_companion_tests.cpp
    keyboard_job_tests.cpp
    keyboard_sendinput_qualification.cpp
    keyboard_transport_tests.cpp
    keyboard_wire_tests.cpp
    native_session_tests.cpp
    native_session_progress_tests.cpp
    native_session_drain_tests.cpp
    native_session_profile_tests.cpp
    native_session_audio_tests.cpp
    native_session_dinput_tests.cpp
)
target_link_libraries(inputnext_runtime_session_tests PRIVATE
    inputnext_runtime_session inputnext_gameinput_probe_support Catch2::Catch2WithMain
)
target_include_directories(inputnext_runtime_session_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_SOURCE_DIR}/tests"
    "${PROJECT_SOURCE_DIR}/tests/support"
    "${PROJECT_SOURCE_DIR}/tools"
)
inputnext_configure_target(inputnext_runtime_session_tests)
add_dependencies(inputnext_runtime_session_tests inputnext_keyboard_companion)
target_compile_definitions(inputnext_runtime_session_tests PRIVATE
    "INPUTNEXT_KEYBOARD_TEST_EXECUTABLE=L\"${INPUTNEXT_KEYBOARD_EXECUTABLE}\"")

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/results")
set(runtime_session_discovery_options
    ADD_TAGS_AS_LABELS
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/results"
    OUTPUT_SUFFIX .txt
)
catch_discover_tests(inputnext_runtime_session_tests
    TEST_SPEC "~[.owned-child]~[.keyboard-qualification]~[keyboard-process]"
    PROPERTIES TIMEOUT 30
    ${runtime_session_discovery_options}
)
catch_discover_tests(inputnext_runtime_session_tests
    TEST_SPEC "[keyboard-process]"
    PROPERTIES TIMEOUT 30 RESOURCE_LOCK inputnext_keyboard_delivery
    ${runtime_session_discovery_options}
)
