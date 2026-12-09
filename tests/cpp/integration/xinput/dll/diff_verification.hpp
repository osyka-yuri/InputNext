#pragma once

#include "diff_capture_parser.hpp"
#include "diff_references.hpp"

#include <filesystem>
#include <string_view>

namespace inputnext::xinput_dll_tests {

struct parity_pair final {
    const parsed_capture& reference;
    const std::filesystem::path& expected_reference_dll;
    const parsed_capture& target;
    const std::filesystem::path& expected_target_dll;
};

[[nodiscard]] const case_result& require_case(const parsed_capture& capture,
    std::string_view case_name);
void verify_inputnext_public_exports(const std::filesystem::path& inputnext_dll,
    std::string_view flavor);
void check_differential_pe_exports(const std::filesystem::path& reference_dll,
    const std::filesystem::path& inputnext_dll,
    std::string_view flavor);
void verify_expected_module_identity(const module_identity_info& actual,
    const std::filesystem::path& expected_dll);
void verify_reference_capture_identity(const parsed_capture& capture,
    const std::filesystem::path& expected_dll,
    std::string_view flavor,
    reference_kind ref_kind);
[[nodiscard]] bool should_skip_inbox_13_null_dsound(const parsed_capture& inbox_capture);
void verify_contract_invariants(const parsed_capture& capture,
    const std::filesystem::path& expected_dll,
    std::string_view flavor);
void verify_contract_parity(std::string_view flavor,
    reference_kind ref_kind,
    const parity_pair& pair);
void verify_disconnected_invariants(const parsed_capture& capture,
    const std::filesystem::path& expected_dll,
    std::string_view flavor);
void verify_disconnected_parity(std::string_view flavor,
    reference_kind ref_kind,
    const parity_pair& pair);
[[nodiscard]] bool is_all_slots_occupied_skip(const parsed_capture& capture);

} // namespace inputnext::xinput_dll_tests
