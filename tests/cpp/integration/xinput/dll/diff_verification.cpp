#include "diff_verification.hpp"

#include "abi/pe_exports.hpp"
#include "abi_expected_exports.hpp"
#include "diff_capture_parser.hpp"
#include "diff_case_specs.hpp"
#include "diff_references.hpp"
#include "file_identity.hpp"

#include <Windows.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <system_error>

#if defined(INPUTNEXT_TEST_UBSAN_EXPORTS) && INPUTNEXT_TEST_UBSAN_EXPORTS
#    include "ord108_export.hpp"
#endif

namespace inputnext::xinput_dll_tests {
namespace {

using namespace inputnext::test::abi;
using namespace inputnext::xinput_test;

[[nodiscard]] std::string_view expected_machine_hex() noexcept {
#ifdef _M_IX86
    return "0x014c";
#else
    return "0x8664";
#endif
}

[[nodiscard]] std::span<const expected_export> expected_exports_for(
    const std::string_view flavor) noexcept {
    if (flavor == "1.3") {
        return xinput13_exports;
    }
    if (flavor == "1.4") {
        return xinput14_exports;
    }
    return xinput910_exports;
}

[[nodiscard]] const pe_export_entry* find_by_ordinal(const pe_export_snapshot& snapshot,
    const std::uint32_t ordinal) noexcept {
    const auto match =
        std::ranges::find(snapshot.active_entries, ordinal, &pe_export_entry::ordinal);
    return match == snapshot.active_entries.end() ? nullptr : &*match;
}

[[nodiscard]] const pe_export_entry* find_by_name(const pe_export_snapshot& snapshot,
    const std::string_view name) noexcept {
    for (const auto& entry : snapshot.active_entries) {
        if (std::ranges::find(entry.names, name) != entry.names.end()) {
            return &entry;
        }
    }
    return nullptr;
}

void verify_case_buffer_and_tail_shape(const expected_case_spec& spec, const case_result& outcome) {
    if (spec.expected_state == "na") {
        CHECK(outcome.tail == "na");
        CHECK(outcome.state == "na");
    } else {
        CHECK(outcome.tail == "intact");
        CHECK(outcome.state != "na");
    }
}

void verify_case_inventory(const parsed_capture& capture,
    const std::span<const expected_case_spec> expected,
    const std::string_view context_label) {
    for (std::size_t idx = 0U; idx < expected.size(); ++idx) {
        for (std::size_t dup = idx + 1U; dup < expected.size(); ++dup) {
            REQUIRE(expected[idx].name != expected[dup].name);
        }
    }

    INFO("Inventory=" << context_label << " expected_count=" << expected.size()
                      << " actual_count=" << capture.cases.size());
    CHECK(capture.cases.size() == expected.size());
    for (const auto& spec : expected) {
        static_cast<void>(require_case(capture, spec.name));
    }
    for (const auto& actual_entry : capture.cases) {
        const bool known = std::ranges::any_of(expected,
            [&](const auto& spec) { return spec.name == actual_entry.name; });
        INFO("Unexpected scenario emitted: " << actual_entry.name);
        CHECK(known);
    }
}

void verify_inputnext_specs(const parsed_capture& capture,
    const std::span<const expected_case_spec> specs,
    const std::string_view flavor) {
    for (const auto& spec : specs) {
        const auto& outcome = require_case(capture, spec.name);
        INFO("Flavor=" << flavor << " Case=" << spec.name);
        CHECK(outcome.stack == expected_stack_for(spec));
        verify_case_buffer_and_tail_shape(spec, outcome);
        CHECK(outcome.status == spec.expected_status);
        CHECK(outcome.state == spec.expected_state);
    }
}

[[nodiscard]] bool is_audited_win11_inbox_xinput13(const parsed_capture& capture) noexcept {
    constexpr std::string_view win11_24h2_x64_sha256 =
        "d0114b4f0c8b27ab50ed9068eda288f2b7615f32c70bb46f5a8e5d498a5cf16f";
    constexpr std::string_view win11_24h2_x86_sha256 =
        "e57a62db2bb560654372ef98f9b08cb1ad25f9c47f28086a83c6e18618319e45";
    return capture.module.sha256 == win11_24h2_x64_sha256 ||
           capture.module.sha256 == win11_24h2_x86_sha256;
}

void verify_parity_modules(const std::string_view flavor, const parity_pair& pair) {
    verify_expected_module_identity(pair.reference.module, pair.expected_reference_dll);
    verify_expected_module_identity(pair.target.module, pair.expected_target_dll);
    CHECK(pair.reference.arch == expected_arch_label());
    CHECK(pair.reference.flavor == flavor);
    CHECK(pair.reference.module.sha256 != pair.target.module.sha256);

    const auto ref_canonical =
        std::filesystem::weakly_canonical(utf8_to_native_path(pair.reference.module.real_path));
    const auto tgt_canonical =
        std::filesystem::weakly_canonical(utf8_to_native_path(pair.target.module.real_path));
    CHECK(!paths_equal_nocase(ref_canonical, tgt_canonical));
}

[[nodiscard]] const case_result& verify_ref_case_entry(const parsed_capture& reference,
    const expected_case_spec& ref_spec) {
    const auto& ref_outcome = require_case(reference, ref_spec.name);
    CHECK(ref_outcome.stack == expected_stack_for(ref_spec));
    verify_case_buffer_and_tail_shape(ref_spec, ref_outcome);
    return ref_outcome;
}

[[nodiscard]] bool handle_known_reference_divergence(const std::string_view mode_label,
    const std::string_view flavor,
    const reference_kind ref_kind,
    const parity_pair& pair,
    const expected_case_spec& spec,
    const case_result& ref_outcome) {
    if (ref_kind == reference_kind::win_inbox && pair.reference.companion14.present &&
        (flavor == "1.3" || flavor == "9.1.0") &&
        (spec.name == "get_dsound.bad_index" || spec.name == "get_dsound.disconn")) {
        const DWORD expected_ref_status =
            flavor == "1.3" ? ERROR_NOT_SUPPORTED : spec.expected_status;
        CHECK(ref_outcome.status == expected_ref_status);
        CHECK(ref_outcome.state == "zeroed");
        return true;
    }
    if (mode_label == "disconnected" && ref_kind == reference_kind::dxsdk_redist &&
        flavor == "1.3" && spec.name == "get_keystroke.disconn") {
        const bool audited_dxsdk_bug =
            ref_outcome.status == ERROR_SUCCESS && ref_outcome.state == "modified";
        const bool fixed_contract =
            ref_outcome.status == ERROR_DEVICE_NOT_CONNECTED && ref_outcome.state == "untouched";
        CHECK((audited_dxsdk_bug || fixed_contract));
        return true;
    }
    return false;
}

struct parity_case_specs final {
    std::span<const expected_case_spec> target;
    std::span<const expected_case_spec> reference;
};

void verify_parity_cases(const std::string_view mode_label,
    const std::string_view flavor,
    const reference_kind ref_kind,
    const parity_pair& pair,
    const parity_case_specs& specs) {
    for (const auto& spec : specs.target) {
        const auto& target_outcome = require_case(pair.target, spec.name);
        verify_case_buffer_and_tail_shape(spec, target_outcome);

        const auto* const ref_spec = find_case_spec(specs.reference, spec.name);
        if (ref_spec == nullptr) {
            CHECK(target_outcome.status == spec.expected_status);
            CHECK(target_outcome.state == spec.expected_state);
            continue;
        }

        INFO("Mode=" << mode_label << " Flavor=" << flavor << " Case=" << spec.name
                     << " RefSHA256=" << pair.reference.module.sha256);
        const auto& ref_outcome = verify_ref_case_entry(pair.reference, *ref_spec);
        if (handle_known_reference_divergence(mode_label,
                flavor,
                ref_kind,
                pair,
                spec,
                ref_outcome)) {
            CHECK(target_outcome.status == spec.expected_status);
            CHECK(target_outcome.state == spec.expected_state);
            continue;
        }

        CHECK(target_outcome.status == ref_outcome.status);
        CHECK(target_outcome.state == ref_outcome.state);
    }
}

} // namespace

const case_result& require_case(const parsed_capture& capture, const std::string_view case_name) {
    for (const auto& entry : capture.cases) {
        if (entry.name == case_name) {
            return entry.outcome;
        }
    }
    INFO("Missing case: " << case_name);
    REQUIRE(false);
    return capture.cases.front().outcome;
}

void verify_inputnext_public_exports(const std::filesystem::path& inputnext_dll,
    const std::string_view flavor) {
    pe_export_snapshot next_exports{};
    const auto read_error = read_pe_exports(inputnext_dll, next_exports);
    INFO(read_error);
    REQUIRE(read_error.empty());
    const auto policy_error = verify_public_exports(next_exports, expected_exports_for(flavor));
    INFO(policy_error);
    CHECK(policy_error.empty());
}

void check_differential_pe_exports(const std::filesystem::path& reference_dll,
    const std::filesystem::path& inputnext_dll,
    const std::string_view flavor) {
    const auto expected = expected_exports_for(flavor);
    pe_export_snapshot ms_exports{};
    pe_export_snapshot next_exports{};
    REQUIRE(read_pe_exports(reference_dll, ms_exports).empty());
    REQUIRE(read_pe_exports(inputnext_dll, next_exports).empty());
    const auto policy_error = verify_public_exports(next_exports, expected);
    INFO(policy_error);
    CHECK(policy_error.empty());

    for (const auto& item : expected) {
        if (item.noname) {
            INFO("Ordinal " << item.ordinal << " on flavor " << flavor);
            REQUIRE(find_by_ordinal(ms_exports, item.ordinal) != nullptr);
        } else {
            INFO("Export " << item.name << " on flavor " << flavor);
            const auto* const ms_entry = find_by_name(ms_exports, item.name);
            REQUIRE(ms_entry != nullptr);
            CHECK(ms_entry->ordinal == item.ordinal);
        }
    }
    if (flavor == "1.3") {
        CHECK(find_by_ordinal(ms_exports, 108U) == nullptr);
        const auto* const next_ord108 = find_by_ordinal(next_exports, 108U);
#if defined(INPUTNEXT_TEST_UBSAN_EXPORTS) && INPUTNEXT_TEST_UBSAN_EXPORTS
        if (next_ord108 != nullptr) {
            CHECK(is_ubsan_runtime_export_only(next_ord108));
        }
#else
        CHECK(next_ord108 == nullptr);
#endif
    }
}

void verify_expected_module_identity(const module_identity_info& actual,
    const std::filesystem::path& expected_dll) {
    REQUIRE(actual.present);
    CHECK(actual.machine == expected_machine_hex());
    CHECK(actual.sha256.size() == 64U);

    const auto actual_canonical =
        std::filesystem::weakly_canonical(utf8_to_native_path(actual.real_path));
    const auto expected_canonical = std::filesystem::weakly_canonical(expected_dll);
    INFO("Loaded module real_path='" << actual.real_path << "' expected='"
                                     << native_path_to_utf8(expected_canonical) << "'");
    CHECK(paths_equal_nocase(actual_canonical, expected_canonical));

    std::error_code eq_error;
    CHECK(std::filesystem::equivalent(actual_canonical, expected_canonical, eq_error));
    CHECK(!eq_error);
    CHECK(actual.sha256 == compute_file_sha256_hex(expected_canonical));
}

void verify_reference_capture_identity(const parsed_capture& capture,
    const std::filesystem::path& expected_dll,
    const std::string_view flavor,
    const reference_kind ref_kind) {
    CHECK(capture.arch == expected_arch_label());
    CHECK(capture.flavor == flavor);
    CHECK(capture.mode == "disconnected");
    verify_expected_module_identity(capture.module, expected_dll);
    if (ref_kind == reference_kind::dxsdk_redist) {
        CHECK(!capture.companion14.present);
    } else if (flavor != "1.4" && capture.companion14.present) {
        verify_expected_module_identity(capture.companion14, system_xinput_path(L"xinput1_4.dll"));
    }
}

bool should_skip_inbox_13_null_dsound(const parsed_capture& inbox_capture) {
    // Audited Windows 11 inbox XInput1_3.dll forwarder builds (companion14.present == true,
    // get_dsound returning ERROR_NOT_SUPPORTED) dereference null GUID pointers (0xC0000005).
    // InputNext preserves the DirectX SDK June 2010 1.3 validation contract (ERROR_BAD_ARGUMENTS).
    const auto& dsound_bad = require_case(inbox_capture, "get_dsound.bad_index");
    return is_audited_win11_inbox_xinput13(inbox_capture) ||
           (inbox_capture.companion14.present && dsound_bad.status == ERROR_NOT_SUPPORTED);
}

void verify_contract_invariants(const parsed_capture& capture,
    const std::filesystem::path& expected_dll,
    const std::string_view flavor) {
    CHECK(capture.arch == expected_arch_label());
    CHECK(capture.flavor == flavor);
    CHECK(capture.mode == "contract");
    verify_expected_module_identity(capture.module, expected_dll);
    CHECK(capture.ord108_present == (flavor == "1.4"));
    CHECK(!capture.contract_runtime_loaded);

    const auto expected_cases = expected_contract_cases(flavor, true);
    verify_case_inventory(capture, expected_cases, "inputnext-contract");
    verify_inputnext_specs(capture, expected_cases, flavor);
}

void verify_contract_parity(const std::string_view flavor,
    const reference_kind ref_kind,
    const parity_pair& pair) {
    verify_parity_modules(flavor, pair);
    CHECK(pair.reference.ord108_present == pair.target.ord108_present);

    const bool expect_ref_null_dsound = ref_kind != reference_kind::win_inbox || flavor != "1.3" ||
                                        !should_skip_inbox_13_null_dsound(pair.reference);
    const auto target_expected = expected_contract_cases(flavor, true);
    const auto ref_expected = expected_contract_cases(flavor, expect_ref_null_dsound);
    verify_case_inventory(pair.target, target_expected, "parity-target-contract");
    verify_case_inventory(pair.reference, ref_expected, "parity-reference-contract");
    verify_parity_cases("contract",
        flavor,
        ref_kind,
        pair,
        {.target = target_expected, .reference = ref_expected});
}

void verify_disconnected_invariants(const parsed_capture& capture,
    const std::filesystem::path& expected_dll,
    const std::string_view flavor) {
    CHECK(capture.arch == expected_arch_label());
    CHECK(capture.flavor == flavor);
    CHECK(capture.mode == "disconnected");
    verify_expected_module_identity(capture.module, expected_dll);
    CHECK(capture.connected_count == 0U);
    CHECK(capture.disconnected_slot == "0");
    CHECK(capture.disconnected_skipped_reason == "none");

    const auto expected_cases = expected_disconnected_cases(flavor, true);
    verify_case_inventory(capture, expected_cases, "inputnext-disconnected");
    verify_inputnext_specs(capture, expected_cases, flavor);
}

void verify_disconnected_parity(const std::string_view flavor,
    const reference_kind ref_kind,
    const parity_pair& pair) {
    verify_parity_modules(flavor, pair);
    CHECK(pair.reference.mode == "disconnected");
    CHECK(pair.reference.disconnected_skipped_reason == "none");
    CHECK(pair.target.connected_count == 0U);
    CHECK(pair.target.disconnected_slot == "0");
    CHECK(pair.target.disconnected_skipped_reason == "none");

    const bool ref_no_devices = pair.reference.connected_count == 0U;
    const auto target_expected = expected_disconnected_cases(flavor, true);
    const auto ref_expected = expected_disconnected_cases(flavor, ref_no_devices);
    verify_case_inventory(pair.target, target_expected, "parity-target-disconnected");
    verify_case_inventory(pair.reference, ref_expected, "parity-reference-disconnected");
    verify_parity_cases("disconnected",
        flavor,
        ref_kind,
        pair,
        {.target = target_expected, .reference = ref_expected});
}

bool is_all_slots_occupied_skip(const parsed_capture& capture) {
    if (capture.disconnected_skipped_reason == "all_slots_occupied") {
        CHECK(capture.connected_count == 4U);
        CHECK(capture.disconnected_slot == "none");
        CHECK(capture.cases.empty());
        return true;
    }
    CHECK(capture.disconnected_skipped_reason == "none");
    return false;
}

} // namespace inputnext::xinput_dll_tests
