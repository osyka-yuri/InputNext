add_executable(inputnext_system_input_frame_queue_unit_tests
    frame_queue_tests.cpp
    "${PROJECT_SOURCE_DIR}/src/runtime/system_input/frame_queue.cpp"
)
target_link_libraries(inputnext_system_input_frame_queue_unit_tests PRIVATE Catch2::Catch2WithMain)
target_include_directories(inputnext_system_input_frame_queue_unit_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
inputnext_configure_target(inputnext_system_input_frame_queue_unit_tests)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/results")
catch_discover_tests(inputnext_system_input_frame_queue_unit_tests
    ADD_TAGS_AS_LABELS
    PROPERTIES TIMEOUT 10
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/results"
    OUTPUT_SUFFIX .txt
)
