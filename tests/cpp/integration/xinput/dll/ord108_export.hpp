#pragma once

#include <Windows.h>

#if defined(INPUTNEXT_TEST_UBSAN_EXPORTS) && INPUTNEXT_TEST_UBSAN_EXPORTS
#    include "abi/pe_exports.hpp"
#    include "abi/ubsan_runtime_exports.hpp"

#    include <algorithm>
#    include <cstdint>
#    include <filesystem>
#    include <string>
#    include <string_view>
#endif

namespace inputnext::xinput_test {

#if defined(INPUTNEXT_TEST_UBSAN_EXPORTS) && INPUTNEXT_TEST_UBSAN_EXPORTS
[[nodiscard]] inline bool is_ubsan_runtime_export_only(
    const inputnext::test::abi::pe_export_entry* const entry) noexcept {
    if (entry == nullptr || entry->names.size() != 1U) {
        return false;
    }
    const std::string_view name{entry->names.front()};
    return std::ranges::find(inputnext::test::abi::ubsan_runtime_export_names, name) !=
           inputnext::test::abi::ubsan_runtime_export_names.end();
}
#endif

[[nodiscard]] inline bool has_xinput_ord108_export(const HMODULE module) {
#if defined(INPUTNEXT_TEST_UBSAN_EXPORTS) && INPUTNEXT_TEST_UBSAN_EXPORTS
    // UBSan runtime exports may occupy otherwise unused XInput ordinals.
    if (GetProcAddress(module, MAKEINTRESOURCEA(108U)) == nullptr) {
        return false;
    }
    std::wstring buffer(512U, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0U) {
            return true;
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        if (buffer.size() >= 32'768U) {
            return true;
        }
        buffer.resize(buffer.size() * 2U);
    }
    inputnext::test::abi::pe_export_snapshot snapshot{};
    if (!inputnext::test::abi::read_pe_exports(std::filesystem::path{buffer}, snapshot).empty()) {
        return true;
    }
    const auto match = std::ranges::find(snapshot.active_entries,
        std::uint32_t{108U},
        &inputnext::test::abi::pe_export_entry::ordinal);
    return match != snapshot.active_entries.end() && !is_ubsan_runtime_export_only(&*match);
#else
    return GetProcAddress(module, MAKEINTRESOURCEA(108U)) != nullptr;
#endif
}

} // namespace inputnext::xinput_test
