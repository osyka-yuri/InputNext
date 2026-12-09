#pragma once

#include <Windows.h>

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

namespace inputnext::xinput_diff_probe {

enum class dll_flavor : std::uint8_t {
    v1_3 = 0U,
    v1_4 = 1U,
    v9_1_0 = 2U,
};

enum class dll_source : std::uint8_t {
    system = 0U,
    directory = 1U,
    explicit_file = 2U,
    runtime_abi = 3U,
};

enum class probe_mode : std::uint8_t {
    contract = 0U,
    disconnected = 1U,
    hardware = 2U,
    runtime_abi = 3U,
};

struct probe_options final {
    dll_flavor flavor{dll_flavor::v1_4};
    dll_source source{dll_source::system};
    probe_mode mode{probe_mode::contract};
    std::filesystem::path target_path;
    bool safe_null_dsound{false};
    bool exercise_disconnect{false};
};

struct invocation_outcome final {
    DWORD status{};
    std::int32_t stack_cleanup_bytes{};
};

[[nodiscard]] inline std::wstring_view flavor_dll_name(const dll_flavor flavor) noexcept {
    switch (flavor) {
    case dll_flavor::v1_3:
        return L"xinput1_3.dll";
    case dll_flavor::v1_4:
        return L"xinput1_4.dll";
    case dll_flavor::v9_1_0:
        return L"xinput9_1_0.dll";
    }
    return L"";
}

[[nodiscard]] inline std::string_view flavor_label(const dll_flavor flavor) noexcept {
    switch (flavor) {
    case dll_flavor::v1_3:
        return "1.3";
    case dll_flavor::v1_4:
        return "1.4";
    case dll_flavor::v9_1_0:
        return "9.1.0";
    }
    return "unknown";
}

[[nodiscard]] inline std::string_view mode_label(const probe_mode mode) noexcept {
    switch (mode) {
    case probe_mode::contract:
        return "contract";
    case probe_mode::disconnected:
        return "disconnected";
    case probe_mode::hardware:
        return "hardware";
    case probe_mode::runtime_abi:
        return "runtime-abi";
    }
    return "unknown";
}

inline void emit_case(const std::string_view case_name,
    const invocation_outcome& outcome,
    const std::string_view buffer_state,
    const std::string_view tail_state) {
    std::cout << "case." << case_name << "=status:" << outcome.status
              << ",stack:" << outcome.stack_cleanup_bytes << ",state:" << buffer_state
              << ",tail:" << tail_state << '\n';
}

} // namespace inputnext::xinput_diff_probe
