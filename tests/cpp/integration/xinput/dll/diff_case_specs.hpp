#pragma once

#include <Windows.h>

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace inputnext::xinput_dll_tests {

struct expected_case_spec final {
    std::string_view name;
    std::int32_t x86_stack_bytes{};
    DWORD expected_status{};
    std::string_view expected_state;
};

[[nodiscard]] std::vector<expected_case_spec> expected_contract_cases(std::string_view flavor,
    bool include_null_dsound);
[[nodiscard]] std::vector<expected_case_spec> expected_disconnected_cases(std::string_view flavor,
    bool has_no_connected_devices);
[[nodiscard]] const expected_case_spec* find_case_spec(std::span<const expected_case_spec> specs,
    std::string_view case_name) noexcept;

[[nodiscard]] constexpr std::int32_t expected_stack_for(const expected_case_spec& spec) noexcept {
#ifdef _M_IX86
    return spec.x86_stack_bytes;
#else
    static_cast<void>(spec);
    return 0;
#endif
}

} // namespace inputnext::xinput_dll_tests
