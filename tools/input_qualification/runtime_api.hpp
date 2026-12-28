#pragma once

#include <GameInput.h>
#include <Windows.h>

#include "gameinput/input_qualification.hpp"
#include <inputnext/device_metadata.hpp>

#include <string>

namespace inputnext::input_qualification::diagnostic {

struct runtime_api final {
    HMODULE module{};
    GameInput::v4::IGameInput* input{};
    std::string path;
    std::string file_version;
    metadata_field<gameinput_detail::input_version> input_runtime_version{};
    runtime_api() = default;
    runtime_api(const runtime_api&) = delete;
    runtime_api& operator=(const runtime_api&) = delete;
    runtime_api(runtime_api&&) = delete;
    runtime_api& operator=(runtime_api&&) = delete;
    ~runtime_api();

    [[nodiscard]] bool initialize();
};

} // namespace inputnext::input_qualification::diagnostic
