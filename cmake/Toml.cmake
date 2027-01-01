include(FetchContent)

FetchContent_Declare(tomlplusplus
    URL https://codeload.github.com/marzer/tomlplusplus/tar.gz/refs/tags/v${INPUTNEXT_TOML_VERSION}
    URL_HASH SHA256=0ba539d97d351fb66484f8331ba5225706d4ec7060dfa544738efa2846675919
    PATCH_COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=<SOURCE_DIR>"
        -P "${PROJECT_SOURCE_DIR}/cmake/LimitTomlTables.cmake"
    SYSTEM
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(tomlplusplus)
