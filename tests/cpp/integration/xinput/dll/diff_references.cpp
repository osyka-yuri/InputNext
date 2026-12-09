#include "diff_references.hpp"

#include "file_identity.hpp"

#include <Windows.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace inputnext::xinput_dll_tests {
namespace {

using namespace inputnext::xinput_test;

struct dxsdk_reference_spec final {
    flavor_info flavor;
    const wchar_t* arch_env_var{};
    const wchar_t* generic_env_var{};
    const char* expected_sha256{};
    const char* other_arch_sha256{};
};

[[nodiscard]] constexpr std::array<dxsdk_reference_spec, 2U> dxsdk_reference_specs() noexcept {
#ifdef _M_IX86
    return {{
        {.flavor = flavor_13,
            .arch_env_var = L"INPUTNEXT_DXSDK_XINPUT13_X86_PATH",
            .generic_env_var = L"INPUTNEXT_DXSDK_XINPUT13_PATH",
            .expected_sha256 = "8d540d484ea41e374fd0107d55d253f87ded4ce780d515d8fd59bbe8c98970a7",
            .other_arch_sha256 =
                "756cad002e1553cfa1a91ebe8c1b9380ffabe0b4b1916c4a4db802396ddfbef8"},
        {.flavor = flavor_910,
            .arch_env_var = L"INPUTNEXT_DXSDK_XINPUT910_X86_PATH",
            .generic_env_var = L"INPUTNEXT_DXSDK_XINPUT910_PATH",
            .expected_sha256 = "9c14c5afd282be3e16117ff35d9896a96bdef497c45da950a730d279bd0e0cf6",
            .other_arch_sha256 =
                "81c6dfcd7bcb4f2b2580a98c8e66a3eb624b44f48b80f42a1f8134e448171cc9"},
    }};
#else
    return {{
        {.flavor = flavor_13,
            .arch_env_var = L"INPUTNEXT_DXSDK_XINPUT13_X64_PATH",
            .generic_env_var = L"INPUTNEXT_DXSDK_XINPUT13_PATH",
            .expected_sha256 = "756cad002e1553cfa1a91ebe8c1b9380ffabe0b4b1916c4a4db802396ddfbef8",
            .other_arch_sha256 =
                "8d540d484ea41e374fd0107d55d253f87ded4ce780d515d8fd59bbe8c98970a7"},
        {.flavor = flavor_910,
            .arch_env_var = L"INPUTNEXT_DXSDK_XINPUT910_X64_PATH",
            .generic_env_var = L"INPUTNEXT_DXSDK_XINPUT910_PATH",
            .expected_sha256 = "81c6dfcd7bcb4f2b2580a98c8e66a3eb624b44f48b80f42a1f8134e448171cc9",
            .other_arch_sha256 =
                "9c14c5afd282be3e16117ff35d9896a96bdef497c45da950a730d279bd0e0cf6"},
    }};
#endif
}

[[nodiscard]] std::optional<std::wstring> read_wide_env(const wchar_t* const name) {
    if (name == nullptr) {
        return std::nullopt;
    }
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0U);
    if (required == 0U) {
        return std::nullopt;
    }
    std::wstring value(static_cast<std::size_t>(required), L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), required);
    if (written == 0U || written >= required) {
        return std::nullopt;
    }
    value.resize(written);
    return value;
}

[[nodiscard]] bool require_dxsdk_references_enabled() {
#ifdef INPUTNEXT_REQUIRE_DXSDK_REFERENCES_ENABLED
    return true;
#else
    const auto flag = read_wide_env(L"INPUTNEXT_REQUIRE_DXSDK_REFERENCES");
    if (!flag) {
        return false;
    }
    return *flag == L"1" || *flag == L"true" || *flag == L"TRUE";
#endif
}

[[nodiscard]] bool resolve_dxsdk_reference(const dxsdk_reference_spec& spec,
    std::filesystem::path& resolved_path,
    std::string& missing_reason) {
    if (const auto arch_specific = read_wide_env(spec.arch_env_var)) {
        std::filesystem::path path{*arch_specific};
        INFO("Arch-specific DXSDK path: " << native_path_to_utf8(path));
        REQUIRE(std::filesystem::exists(path));
        const std::string actual_sha256 = compute_file_sha256_hex(path);
        INFO("actual_sha256=" << actual_sha256 << " expected_sha256=" << spec.expected_sha256);
        REQUIRE(actual_sha256 == spec.expected_sha256);
        resolved_path = std::move(path);
        return true;
    }
    if (const auto generic_env = read_wide_env(spec.generic_env_var)) {
        std::filesystem::path path{*generic_env};
        INFO("Generic DXSDK path: " << native_path_to_utf8(path));
        REQUIRE(std::filesystem::exists(path));
        const std::string actual_sha256 = compute_file_sha256_hex(path);
        if (actual_sha256 == spec.other_arch_sha256) {
            missing_reason = wide_to_utf8(spec.generic_env_var) +
                             " points to a non-matching PE architecture; configure " +
                             wide_to_utf8(spec.arch_env_var);
            return false;
        }
        INFO("actual_sha256=" << actual_sha256 << " expected_sha256=" << spec.expected_sha256);
        REQUIRE(actual_sha256 == spec.expected_sha256);
        resolved_path = std::move(path);
        return true;
    }
    missing_reason = wide_to_utf8(spec.arch_env_var) + " and " +
                     wide_to_utf8(spec.generic_env_var) + " are unset";
    return false;
}

[[nodiscard]] std::string join_flavors(const std::span<const std::string_view> flavors) {
    std::string joined;
    for (std::size_t idx = 0U; idx < flavors.size(); ++idx) {
        if (idx > 0U) {
            joined.append(", ");
        }
        joined.append(flavors[idx]);
    }
    return joined;
}

} // namespace

std::string_view expected_arch_label() noexcept {
#ifdef _M_IX86
    return "x86";
#else
    return "x64";
#endif
}

std::filesystem::path system_xinput_path(const wchar_t* const dll_name) {
    std::wstring directory(512U, L'\0');
#ifdef _M_IX86
    BOOL is_wow64 = FALSE;
    const UINT length =
        (IsWow64Process(GetCurrentProcess(), &is_wow64) != FALSE && is_wow64 != FALSE)
            ? GetSystemWow64DirectoryW(directory.data(), static_cast<UINT>(directory.size()))
            : GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size()));
#else
    const UINT length = GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size()));
#endif
    REQUIRE(length > 0U);
    directory.resize(length);
    return std::filesystem::path{directory} / dll_name;
}

bool acquire_dxsdk_targets(std::array<resolved_dxsdk_target, 2U>& targets) {
    constexpr auto specs = dxsdk_reference_specs();
    std::array<std::string, 2U> missing_reasons;
    const bool ok13 = resolve_dxsdk_reference(specs[0U], targets[0U].dll_path, missing_reasons[0U]);
    const bool ok910 =
        resolve_dxsdk_reference(specs[1U], targets[1U].dll_path, missing_reasons[1U]);
    targets[0U].flavor = specs[0U].flavor;
    targets[1U].flavor = specs[1U].flavor;

    if (ok13 && ok910) {
        return true;
    }

    std::string message = "Historical DXSDK reference comparison incomplete for architecture ";
    message.append(expected_arch_label());
    message.append(":");
    if (!ok13) {
        message.append(" [1.3 Jun2010: ");
        message.append(missing_reasons[0U]);
        message.append("]");
    }
    if (!ok910) {
        message.append(" [9.1.0 Oct2005: ");
        message.append(missing_reasons[1U]);
        message.append("]");
    }
    if (require_dxsdk_references_enabled()) {
        FAIL(message);
    } else {
        SKIP(message);
    }
    return false;
}

void report_host_disconnected_gaps(const std::string_view reference_kind_label,
    const host_disconnected_gaps& gaps) {
    if (!gaps.any_device_blocked_flavors.empty()) {
        std::string message = "Live-host XUSER_INDEX_ANY zero-device parity incomplete for ";
        message.append(reference_kind_label);
        message.append(" (");
        message.append(expected_arch_label());
        message.append(") because host had 1..3 connected controllers for flavor(s): ");
        message.append(join_flavors(gaps.any_device_blocked_flavors));
        message.append(". Disconnect all controllers for full release verification.");
        if (require_dxsdk_references_enabled()) {
            FAIL_CHECK(message);
        } else {
            WARN(message);
        }
    }

    if (gaps.occupied_flavors.empty()) {
        return;
    }
    std::string message = "Live-host disconnected comparison incomplete for ";
    message.append(reference_kind_label);
    message.append(" (");
    message.append(expected_arch_label());
    message.append(") because all four XInput controller slots were occupied for flavor(s): ");
    message.append(join_flavors(gaps.occupied_flavors));
    message.append(". Disconnect all controllers for full release verification.");
    if (require_dxsdk_references_enabled()) {
        FAIL(message);
    } else {
        SKIP(message);
    }
}

} // namespace inputnext::xinput_dll_tests
