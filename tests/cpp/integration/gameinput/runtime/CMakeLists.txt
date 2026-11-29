add_executable(inputnext_gameinput_runtime_tests
    runtime_tests.cpp
    runtime_keyboard_tests.cpp
    runtime_metadata_tests.cpp
    runtime_output_tests.cpp
    runtime_raw_output_tests.cpp
    runtime_history_tests.cpp
    runtime_input_profile_tests.cpp
)
target_link_libraries(inputnext_gameinput_runtime_tests PRIVATE
    inputnext_gameinput_runtime inputnext_gameinput_rumble inputnext_gameinput_dualsense_usb
    inputnext_history Catch2::Catch2WithMain
)
target_include_directories(inputnext_gameinput_runtime_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_SOURCE_DIR}/src/history"
    "${PROJECT_SOURCE_DIR}/tests"
)
inputnext_configure_target(inputnext_gameinput_runtime_tests)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/results")
catch_discover_tests(inputnext_gameinput_runtime_tests
    ADD_TAGS_AS_LABELS
    PROPERTIES TIMEOUT 30
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/results"
    OUTPUT_SUFFIX .txt
)
