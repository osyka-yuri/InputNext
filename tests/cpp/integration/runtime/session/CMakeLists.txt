add_executable(inputnext_runtime_session_tests
    system_input_companion_tests.cpp
    system_input_bridge_tests.cpp
    system_input_job_tests.cpp
    system_input_sendinput_qualification.cpp
    system_input_transport_tests.cpp
    system_input_wire_tests.cpp
    native_tests.cpp
    native_progress_tests.cpp
    native_drain_tests.cpp
    native_profile_tests.cpp
    native_audio_tests.cpp
    native_dinput_tests.cpp
)

# The isolated peer checks real named-pipe frames without injecting operating system input.
add_executable(inputnext_system_input_bridge_test_peer
    system_input_bridge_test_peer.cpp
)
target_link_libraries(inputnext_system_input_bridge_test_peer PRIVATE inputnext_runtime_session)
set_target_properties(inputnext_system_input_bridge_test_peer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bridge-test-peer"
    OUTPUT_NAME "inputnext-delivery"
)
target_include_directories(inputnext_system_input_bridge_test_peer PRIVATE
    "${PROJECT_SOURCE_DIR}/src"
)
inputnext_configure_target(inputnext_system_input_bridge_test_peer)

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
add_dependencies(inputnext_runtime_session_tests
    inputnext_delivery_companion
    inputnext_system_input_bridge_test_peer
)
target_compile_definitions(inputnext_runtime_session_tests PRIVATE
    "INPUTNEXT_SYSTEM_INPUT_TEST_EXECUTABLE=L\"${INPUTNEXT_SYSTEM_INPUT_EXECUTABLE}\""
    "INPUTNEXT_SYSTEM_INPUT_BRIDGE_PEER_EXECUTABLE=L\"$<TARGET_FILE:inputnext_system_input_bridge_test_peer>\"")

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/results")
set(runtime_session_discovery_options
    ADD_TAGS_AS_LABELS
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/results"
    OUTPUT_SUFFIX .txt
)
catch_discover_tests(inputnext_runtime_session_tests
    TEST_SPEC "~[.owned-child]~[.system-input-qualification]~[system-input-process]"
    PROPERTIES TIMEOUT 30
    ${runtime_session_discovery_options}
)
catch_discover_tests(inputnext_runtime_session_tests
    TEST_SPEC "[system-input-process]"
    PROPERTIES TIMEOUT 30 RESOURCE_LOCK inputnext_system_input_delivery
    ${runtime_session_discovery_options}
)
