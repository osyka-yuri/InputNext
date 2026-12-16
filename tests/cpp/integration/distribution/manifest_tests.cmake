cmake_minimum_required(VERSION 4.4.4)

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef run)
set(TEST_ROOT "${TEST_ROOT}/${run}")
set(PACKAGE_SYMBOLS_MODE ON)

function(verify expected_success label)
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DPACKAGE_ROOT=${TEST_ROOT}"
        -DPACKAGE_ARCHITECTURE=x64 "-DPACKAGE_SYMBOLS=${PACKAGE_SYMBOLS_MODE}"
        -P "${PROJECT_ROOT}/cmake/VerifyPackageManifest.cmake"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    if(expected_success AND NOT result EQUAL 0)
        message(FATAL_ERROR "${label} failed: ${output}${errors}")
    elseif(NOT expected_success AND result EQUAL 0)
        message(FATAL_ERROR "${label} incorrectly passed.")
    endif()
endfunction()

file(MAKE_DIRECTORY "${TEST_ROOT}/symbols")
foreach(name IN ITEMS inputnext_runtime xinput1_3 xinput1_4 xinput9_1_0 dinput8)
    file(WRITE "${TEST_ROOT}/symbols/${name}.pdb" "controlled symbol bytes")
endforeach()
file(WRITE "${TEST_ROOT}/build-info.json"
    "{\"architecture\":\"x64\",\"configuration\":\"Release\",\"optimization\":\"LTCG\",\"pgo\":\"Off\"}")
set(CMAKE_INSTALL_PREFIX "${TEST_ROOT}")
include("${PROJECT_ROOT}/cmake/WritePackageManifest.cmake")
verify(TRUE "valid package")
file(READ "${TEST_ROOT}/manifest.json" original_manifest)
file(APPEND "${TEST_ROOT}/symbols/inputnext_runtime.pdb" "corruption")
verify(FALSE "changed bytes")
file(WRITE "${TEST_ROOT}/symbols/inputnext_runtime.pdb" "controlled symbol bytes")
file(WRITE "${TEST_ROOT}/unexpected.dll" "unlisted")
verify(FALSE "unlisted file")
file(REMOVE "${TEST_ROOT}/unexpected.dll")
file(RENAME "${TEST_ROOT}/symbols/xinput1_3.pdb" "${TEST_ROOT}/symbols/renamed.pdb")
verify(FALSE "missing file")
include("${PROJECT_ROOT}/cmake/WritePackageManifest.cmake")
verify(FALSE "missing required file with matching hashes")
file(RENAME "${TEST_ROOT}/symbols/renamed.pdb" "${TEST_ROOT}/symbols/xinput1_3.pdb")
file(READ "${TEST_ROOT}/build-info.json" original_info)
string(REPLACE "Off" "Instrument" changed_info "${original_info}")
file(WRITE "${TEST_ROOT}/build-info.json" "${changed_info}")
include("${PROJECT_ROOT}/cmake/WritePackageManifest.cmake")
verify(FALSE "instrumented build")
string(REPLACE "x64" "x86" changed_info "${original_info}")
file(WRITE "${TEST_ROOT}/build-info.json" "${changed_info}")
include("${PROJECT_ROOT}/cmake/WritePackageManifest.cmake")
verify(FALSE "wrong architecture")
file(WRITE "${TEST_ROOT}/build-info.json" "${original_info}")
file(WRITE "${TEST_ROOT}/manifest.json" "${original_manifest}")
string(JSON traversal SET "${original_manifest}" files "../outside" "\"0000000000000000000000000000000000000000000000000000000000000000\"")
file(WRITE "${TEST_ROOT}/manifest.json" "${traversal}")
verify(FALSE "parent path")
file(WRITE "${TEST_ROOT}/manifest.json" "${original_manifest}")
verify(TRUE "restored package")

set(PACKAGE_SYMBOLS_MODE OFF)
set(TEST_ROOT "${TEST_ROOT}/runtime")
set(runtime_files
    bin/inputnext_runtime.dll
    bin/xinput1_3.dll
    bin/xinput1_4.dll
    bin/xinput9_1_0.dll
    bin/dinput8.dll
    bin/inputnext-delivery.exe
    bin/GameInputRedist.dll
    bin/GameInputRawInputProxy.exe
    LICENSE
    README.md
    THIRD_PARTY_NOTICES.md
    sdk/input_next_core.h
    sdk/input_next_effects.h
    examples/inputnext.toml
    examples/touchpad-gestures.toml
    examples/CMakeLists.txt
    licenses/third-party/Microsoft-GameInput.txt
    licenses/third-party/MIT-GameInput.txt
    licenses/third-party/NOTICE-GameInput.txt
    licenses/third-party/MIT-tomlplusplus.txt
    licenses/third-party/MIT-windows-rs.txt
    examples/core/core_example.cpp
    examples/core/core_reader.c
    examples/core/core_reader.h
    examples/effects/effects_example.cpp
    examples/effects/effects_demo.c
    examples/effects/effects_demo.h
)
foreach(path IN LISTS runtime_files)
    get_filename_component(parent "${TEST_ROOT}/${path}" DIRECTORY)
    file(MAKE_DIRECTORY "${parent}")
    file(WRITE "${TEST_ROOT}/${path}" "controlled runtime package bytes")
endforeach()
file(WRITE "${TEST_ROOT}/build-info.json"
    "{\"architecture\":\"x64\",\"configuration\":\"Release\",\"optimization\":\"LTCG\",\"pgo\":\"Off\"}")
set(CMAKE_INSTALL_PREFIX "${TEST_ROOT}")
include("${PROJECT_ROOT}/cmake/WritePackageManifest.cmake")
verify(TRUE "valid runtime package")
file(REMOVE "${TEST_ROOT}/examples/touchpad-gestures.toml")
include("${PROJECT_ROOT}/cmake/WritePackageManifest.cmake")
verify(FALSE "runtime package requires the gesture profile")
file(WRITE "${TEST_ROOT}/examples/touchpad-gestures.toml" "controlled runtime package bytes")
file(REMOVE "${TEST_ROOT}/bin/dinput8.dll")
include("${PROJECT_ROOT}/cmake/WritePackageManifest.cmake")
verify(FALSE "runtime package requires dinput8.dll")
