add_executable(inputnext_runtime_abi_unit_tests
    runtime_api_tests.cpp
    pe_image_tests.cpp
    "${PROJECT_SOURCE_DIR}/tests/support/abi/pe_image.cpp"
)
target_link_libraries(inputnext_runtime_abi_unit_tests PRIVATE Catch2::Catch2WithMain)
target_include_directories(inputnext_runtime_abi_unit_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_SOURCE_DIR}/tests/support"
)
inputnext_configure_target(inputnext_runtime_abi_unit_tests)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/results")
catch_discover_tests(inputnext_runtime_abi_unit_tests
    ADD_TAGS_AS_LABELS
    PROPERTIES TIMEOUT 15
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/results"
    OUTPUT_SUFFIX .txt
)
