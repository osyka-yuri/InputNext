#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>

namespace inputnext::xinput_dll_tests {

struct flavor_info final {
    std::string_view label;
    const wchar_t* wide_label{};
    const wchar_t* dll_name{};
};

inline constexpr flavor_info flavor_14{
    .label = "1.4",
    .wide_label = L"1.4",
    .dll_name = L"xinput1_4.dll",
};
inline constexpr flavor_info flavor_13{
    .label = "1.3",
    .wide_label = L"1.3",
    .dll_name = L"xinput1_3.dll",
};
inline constexpr flavor_info flavor_910{
    .label = "9.1.0",
    .wide_label = L"9.1.0",
    .dll_name = L"xinput9_1_0.dll",
};

inline constexpr std::array<flavor_info, 3U> all_flavors{{
    flavor_14,
    flavor_13,
    flavor_910,
}};

struct resolved_dxsdk_target final {
    flavor_info flavor;
    std::filesystem::path dll_path;
};

enum class reference_kind : std::uint8_t {
    win_inbox = 0U,
    dxsdk_redist = 1U,
};

struct host_disconnected_gaps final {
    std::span<const std::string_view> occupied_flavors;
    std::span<const std::string_view> any_device_blocked_flavors;
};

[[nodiscard]] std::string_view expected_arch_label() noexcept;
[[nodiscard]] std::filesystem::path system_xinput_path(const wchar_t* dll_name);
[[nodiscard]] bool acquire_dxsdk_targets(std::array<resolved_dxsdk_target, 2U>& targets);
void report_host_disconnected_gaps(std::string_view reference_kind_label,
    const host_disconnected_gaps& gaps);

} // namespace inputnext::xinput_dll_tests
