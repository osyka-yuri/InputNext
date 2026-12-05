add_library(inputnext_runtime_session STATIC
    system_input/bootstrap.cpp
    system_input/bridge.cpp
    system_input/bridge_configuration.cpp
    system_input/frame_queue.cpp
    system_input/pipe_io.cpp
    system_input/transport.cpp
    system_input/wire.cpp
    session/native.cpp
    session/prepare.cpp
    session/maintenance.cpp
    session/shutdown.cpp
    session/native_paths.cpp
)
target_include_directories(inputnext_runtime_session
    PUBLIC "${PROJECT_SOURCE_DIR}/include"
    PRIVATE "${PROJECT_SOURCE_DIR}/src"
)
target_link_libraries(inputnext_runtime_session PRIVATE
    inputnext_gameinput_xinput
    inputnext_gameinput_output
    inputnext_output_authority
    inputnext_output_execution
    inputnext_focus
    inputnext_profiles
    inputnext_profile_application
    inputnext_core
    inputnext_dinput
    inputnext_effects
    inputnext_audio
    advapi32
    bcrypt
    ole32
)

inputnext_configure_target(inputnext_runtime_session)

add_library(inputnext_runtime_query_front STATIC bootstrap/query_front.cpp)
target_include_directories(inputnext_runtime_query_front
    PUBLIC "${PROJECT_SOURCE_DIR}/include"
    PRIVATE "${PROJECT_SOURCE_DIR}/src"
)

inputnext_configure_target(inputnext_runtime_query_front)

add_library(inputnext_runtime_core OBJECT
    abi/xinput/api.cpp
    abi/core/api.cpp
    abi/core/projection.cpp
    abi/dinput/api.cpp
    abi/session_access.cpp
    abi/effects/api.cpp
    abi/effects/api_context.cpp
    abi/effects/api_mutation.cpp
    abi/effects/api_progress.cpp
    abi/effects/projection.cpp
    abi/effects/projection_body.cpp
    abi/effects/projection_discrete.cpp
    abi/effects/projection_progress.cpp
    bootstrap/owner.cpp
)
target_include_directories(inputnext_runtime_core
    PUBLIC "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/sdk"
    PRIVATE "${PROJECT_SOURCE_DIR}/src"
)
target_link_libraries(inputnext_runtime_core PUBLIC
    inputnext_runtime_session inputnext_runtime_query_front
)

inputnext_configure_target(inputnext_runtime_core)

add_library(inputnext_runtime SHARED
    bootstrap/production_runtime.cpp
    inputnext_runtime.def
)
target_include_directories(inputnext_runtime PRIVATE
    "${PROJECT_SOURCE_DIR}/src"
)
target_link_libraries(inputnext_runtime PRIVATE inputnext_runtime_core)

set_target_properties(inputnext_runtime PROPERTIES
    LINKER_LANGUAGE CXX
    OUTPUT_NAME inputnext_runtime
    PREFIX ""
    WINDOWS_EXPORT_ALL_SYMBOLS OFF
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/xinput"
    ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib"
    PDB_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/symbols"
)
inputnext_configure_target(inputnext_runtime)
inputnext_deploy_gameinput(inputnext_runtime)

find_program(INPUTNEXT_CARGO_EXECUTABLE NAMES cargo REQUIRED)
if(inputnext_compiler_architecture STREQUAL "x86")
    set(system_input_rust_target i686-pc-windows-msvc)
else()
    set(system_input_rust_target x86_64-pc-windows-msvc)
endif()
set(system_input_cargo_dir "${PROJECT_BINARY_DIR}/delivery-cargo")
set(system_input_executable "${PROJECT_BINARY_DIR}/xinput/inputnext-delivery.exe")
file(GLOB_RECURSE system_input_rust_sources CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/crates/inputnext-delivery/src/*.rs")
string(TOUPPER "${system_input_rust_target}" system_input_linker_environment)
string(REPLACE "-" "_" system_input_linker_environment "${system_input_linker_environment}")
add_custom_command(OUTPUT "${system_input_executable}"
    COMMAND "${CMAKE_COMMAND}" -E env
        "CARGO_TARGET_${system_input_linker_environment}_LINKER=${CMAKE_LINKER}"
        "RUSTFLAGS=-Ctarget-feature=+crt-static"
        "${INPUTNEXT_CARGO_EXECUTABLE}" build --locked --release --package inputnext-delivery
        --target "${system_input_rust_target}" --target-dir "${system_input_cargo_dir}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${PROJECT_BINARY_DIR}/xinput"
    COMMAND "${CMAKE_COMMAND}" -E copy
        "${system_input_cargo_dir}/${system_input_rust_target}/release/inputnext-delivery.exe"
        "${system_input_executable}"
    DEPENDS ${system_input_rust_sources}
        "${PROJECT_SOURCE_DIR}/crates/inputnext-delivery/Cargo.toml"
        "${PROJECT_SOURCE_DIR}/Cargo.toml" "${PROJECT_SOURCE_DIR}/Cargo.lock"
        "${PROJECT_SOURCE_DIR}/rust-toolchain.toml" "${PROJECT_SOURCE_DIR}/.cargo/config.toml"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    VERBATIM
)
add_custom_target(inputnext_delivery_companion DEPENDS "${system_input_executable}")
add_dependencies(inputnext_runtime inputnext_delivery_companion)
set(INPUTNEXT_SYSTEM_INPUT_EXECUTABLE "${system_input_executable}" PARENT_SCOPE)
