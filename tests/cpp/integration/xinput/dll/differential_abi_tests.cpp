#include "diff_capture_parser.hpp"
#include "diff_references.hpp"
#include "diff_verification.hpp"
#include "file_identity.hpp"
#include "runtime/abi/xinput/api.hpp"
#include "test_support.hpp"
#include <input_next_core.h>
#include <input_next_effects.h>

#include <Windows.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef INPUTNEXT_XINPUT_BUNDLE_DIRECTORY
#    error INPUTNEXT_XINPUT_BUNDLE_DIRECTORY must identify the actual production output directory.
#endif
#ifndef INPUTNEXT_XINPUT_CONTROLLED_RUNTIME_FIXTURE_PATH
#    error INPUTNEXT_XINPUT_CONTROLLED_RUNTIME_FIXTURE_PATH must identify the controlled runtime fixture DLL.
#endif
#ifndef INPUTNEXT_XINPUT_INVALID_VERSION_FIXTURE_PATH
#    error INPUTNEXT_XINPUT_INVALID_VERSION_FIXTURE_PATH must identify the invalid-version fixture DLL.
#endif
#ifndef INPUTNEXT_XINPUT_INVALID_SIZE_FIXTURE_PATH
#    error INPUTNEXT_XINPUT_INVALID_SIZE_FIXTURE_PATH must identify the invalid-size fixture DLL.
#endif
#ifndef INPUTNEXT_XINPUT_EXTERNAL_CALLBACK_FIXTURE_PATH
#    error INPUTNEXT_XINPUT_EXTERNAL_CALLBACK_FIXTURE_PATH must identify the external callback fixture DLL.
#endif

namespace {

using namespace inputnext::xinput_dll_tests;
using namespace inputnext::xinput_test;

struct controlled_disconnected_pair final {
    parsed_capture steady;
    parsed_capture cycled;
};

[[nodiscard]] std::filesystem::path bundle_directory() {
    return utf8_to_native_path(INPUTNEXT_XINPUT_BUNDLE_DIRECTORY);
}

[[nodiscard]] std::filesystem::path controlled_runtime_fixture_path() {
    return utf8_to_native_path(INPUTNEXT_XINPUT_CONTROLLED_RUNTIME_FIXTURE_PATH);
}

[[nodiscard]] std::filesystem::path invalid_version_fixture_path() {
    return utf8_to_native_path(INPUTNEXT_XINPUT_INVALID_VERSION_FIXTURE_PATH);
}

[[nodiscard]] std::filesystem::path invalid_size_fixture_path() {
    return utf8_to_native_path(INPUTNEXT_XINPUT_INVALID_SIZE_FIXTURE_PATH);
}

[[nodiscard]] parsed_capture parse_capture_output(const std::string_view output) {
    const auto parsed = try_parse_capture_output(output);
    INFO("parse_capture_output failed: " << (parsed ? "" : parsed.error()));
    REQUIRE(parsed.has_value());
    return *parsed;
}

[[nodiscard]] child_result run_diff_probe_checked(const std::vector<std::wstring>& args,
    std::filesystem::path working_directory = {}) {
    auto result = run_diff_probe(args, std::chrono::seconds{30}, std::move(working_directory));
    INFO(result.output);
    INFO(result.errors);
    REQUIRE(!result.process.timed_out);
    REQUIRE(result.process.cleanup_confirmed);
    REQUIRE(result.process.exit_code == 0U);
    return result;
}

[[nodiscard]] parsed_capture run_and_parse_probe(const std::vector<std::wstring>& args,
    std::filesystem::path working_directory = {}) {
    const auto result = run_diff_probe_checked(args, std::move(working_directory));
    return parse_capture_output(result.output);
}

void stage_facade_bundle(const std::filesystem::path& directory) {
    for (const auto& flavor : all_flavors) {
        copy_fixture(bundle_directory() / flavor.dll_name, directory / flavor.dll_name);
    }
}

void stage_controlled_runtime_bundle(const std::filesystem::path& directory) {
    stage_facade_bundle(directory);
    copy_fixture(controlled_runtime_fixture_path(), directory / L"inputnext_runtime.dll");
}

[[nodiscard]] controlled_disconnected_pair run_controlled_disconnected_pair(
    const std::filesystem::path& controlled_dir,
    const flavor_info& flavor) {
    const auto controlled_facade = controlled_dir / flavor.dll_name;
    const auto staged_runtime_dll = controlled_dir / L"inputnext_runtime.dll";

    auto steady =
        run_and_parse_probe({L"disconnected", L"dir", flavor.wide_label, controlled_dir.native()},
            controlled_dir);
    verify_disconnected_invariants(steady, controlled_facade, flavor.label);
    verify_expected_module_identity(steady.runtime, staged_runtime_dll);
    CHECK(steady.controlled_runtime_ready);
    CHECK(!steady.runtime_disconnect_cycled);

    auto cycled = run_and_parse_probe({L"disconnected",
                                          L"dir",
                                          flavor.wide_label,
                                          controlled_dir.native(),
                                          L"--exercise-disconnect"},
        controlled_dir);
    verify_disconnected_invariants(cycled, controlled_facade, flavor.label);
    verify_expected_module_identity(cycled.runtime, staged_runtime_dll);
    CHECK(cycled.controlled_runtime_ready);
    CHECK(cycled.runtime_disconnect_cycled);

    return {.steady = std::move(steady), .cycled = std::move(cycled)};
}

} // namespace

// Hardware differential comparison (`hardware` mode) is intentionally excluded from default
// automated tests and must be invoked explicitly only when physical controllers are connected.
TEST_CASE("xinput.dll.differential_contract_vs_references",
    "[integration][xinput][dll][process][abi][differential]") {
    const auto inputnext14_dll = bundle_directory() / L"xinput1_4.dll";
    const auto next14_capture =
        run_and_parse_probe({L"contract", L"dir", L"1.4", bundle_directory().native()});
    verify_contract_invariants(next14_capture, inputnext14_dll, "1.4");

    for (const auto& flavor : all_flavors) {
        const auto inputnext_dll = bundle_directory() / flavor.dll_name;
        verify_inputnext_public_exports(inputnext_dll, flavor.label);

        const parsed_capture next_capture =
            flavor.label == "1.4"
                ? next14_capture
                : run_and_parse_probe(
                      {L"contract", L"dir", flavor.wide_label, bundle_directory().native()});
        if (flavor.label != "1.4") {
            verify_contract_invariants(next_capture, inputnext_dll, flavor.label);
            verify_expected_module_identity(next_capture.companion14, inputnext14_dll);
        }

        const auto system_dll = system_xinput_path(flavor.dll_name);
        if (flavor.label == "1.4") {
            REQUIRE(std::filesystem::exists(system_dll));
        }
        if (!std::filesystem::exists(system_dll)) {
            WARN("System inbox XInput " << flavor.label << " DLL not present on host OS: "
                                        << native_path_to_utf8(system_dll));
            continue;
        }

        check_differential_pe_exports(system_dll, inputnext_dll, flavor.label);
        std::vector<std::wstring> probe_args{L"contract", L"system", flavor.wide_label};
        if (flavor.label == "9.1.0") {
            probe_args.emplace_back(L"--safe-null-dsound");
        }
        auto ms_capture = run_and_parse_probe(probe_args);
        if (flavor.label == "1.3" && !should_skip_inbox_13_null_dsound(ms_capture)) {
            probe_args.emplace_back(L"--safe-null-dsound");
            ms_capture = run_and_parse_probe(probe_args);
        }
        if (flavor.label != "1.4" && ms_capture.companion14.present) {
            verify_expected_module_identity(ms_capture.companion14,
                system_xinput_path(L"xinput1_4.dll"));
        }
        verify_contract_parity(flavor.label,
            reference_kind::win_inbox,
            {.reference = ms_capture,
                .expected_reference_dll = system_dll,
                .target = next_capture,
                .expected_target_dll = inputnext_dll});
    }
}

TEST_CASE("xinput.dll.differential_contract_vs_dxsdk_redist",
    "[integration][xinput][dll][process][abi][differential][dxsdk]") {
    std::array<resolved_dxsdk_target, 2U> targets{};
    if (!acquire_dxsdk_targets(targets)) {
        return;
    }

    const auto inputnext14_dll = bundle_directory() / L"xinput1_4.dll";
    for (const auto& target : targets) {
        const auto& flavor = target.flavor;
        const auto inputnext_dll = bundle_directory() / flavor.dll_name;
        check_differential_pe_exports(target.dll_path, inputnext_dll, flavor.label);

        const auto next_capture = run_and_parse_probe(
            {L"contract", L"dir", flavor.wide_label, bundle_directory().native()});
        verify_contract_invariants(next_capture, inputnext_dll, flavor.label);
        verify_expected_module_identity(next_capture.companion14, inputnext14_dll);

        const auto dxsdk_capture = run_and_parse_probe({L"contract",
            L"dll",
            flavor.wide_label,
            target.dll_path.native(),
            L"--safe-null-dsound"});
        CHECK(!dxsdk_capture.companion14.present);
        verify_contract_parity(flavor.label,
            reference_kind::dxsdk_redist,
            {.reference = dxsdk_capture,
                .expected_reference_dll = target.dll_path,
                .target = next_capture,
                .expected_target_dll = inputnext_dll});
    }
}

TEST_CASE("xinput.dll.differential_disconnected_vs_references",
    "[integration][xinput][dll][process][abi][differential]") {
    temporary_directory controlled_dir{L"diff-controlled-disconn"};
    stage_controlled_runtime_bundle(controlled_dir.path());

    temporary_directory missing_runtime_dir{L"diff-missing-disconn"};
    stage_facade_bundle(missing_runtime_dir.path());

    std::vector<std::string_view> occupied_host_flavors;
    std::vector<std::string_view> any_device_blocked_flavors;
    for (const auto& flavor : all_flavors) {
        const auto controlled_facade = controlled_dir.path() / flavor.dll_name;
        const auto missing_facade = missing_runtime_dir.path() / flavor.dll_name;
        const auto controlled = run_controlled_disconnected_pair(controlled_dir.path(), flavor);

        const auto missing_disconn = run_and_parse_probe(
            {L"disconnected", L"dir", flavor.wide_label, missing_runtime_dir.path().native()},
            missing_runtime_dir.path());
        verify_disconnected_invariants(missing_disconn, missing_facade, flavor.label);
        CHECK(!missing_disconn.runtime.present);
        CHECK(!missing_disconn.controlled_runtime_ready);

        const auto system_dll = system_xinput_path(flavor.dll_name);
        if (flavor.label == "1.4") {
            REQUIRE(std::filesystem::exists(system_dll));
        }
        if (!std::filesystem::exists(system_dll)) {
            WARN("System inbox XInput " << flavor.label << " DLL not present on host OS: "
                                        << native_path_to_utf8(system_dll));
            continue;
        }

        const auto ms_disconn =
            run_and_parse_probe({L"disconnected", L"system", flavor.wide_label});
        verify_reference_capture_identity(ms_disconn,
            system_dll,
            flavor.label,
            reference_kind::win_inbox);
        if (is_all_slots_occupied_skip(ms_disconn)) {
            occupied_host_flavors.push_back(flavor.label);
            continue;
        }
        if ((flavor.label == "1.3" || flavor.label == "1.4") && ms_disconn.connected_count > 0U) {
            any_device_blocked_flavors.push_back(flavor.label);
        }

        verify_disconnected_parity(flavor.label,
            reference_kind::win_inbox,
            {.reference = ms_disconn,
                .expected_reference_dll = system_dll,
                .target = controlled.steady,
                .expected_target_dll = controlled_facade});
        verify_disconnected_parity(flavor.label,
            reference_kind::win_inbox,
            {.reference = ms_disconn,
                .expected_reference_dll = system_dll,
                .target = controlled.cycled,
                .expected_target_dll = controlled_facade});
        verify_disconnected_parity(flavor.label,
            reference_kind::win_inbox,
            {.reference = ms_disconn,
                .expected_reference_dll = system_dll,
                .target = missing_disconn,
                .expected_target_dll = missing_facade});
    }

    CHECK(controlled_dir.cleanup().value() == 0);
    CHECK(missing_runtime_dir.cleanup().value() == 0);
    report_host_disconnected_gaps("Windows inbox XInput",
        {.occupied_flavors = occupied_host_flavors,
            .any_device_blocked_flavors = any_device_blocked_flavors});
}

TEST_CASE("xinput.dll.differential_disconnected_vs_dxsdk_redist",
    "[integration][xinput][dll][process][abi][differential][dxsdk]") {
    std::array<resolved_dxsdk_target, 2U> targets{};
    if (!acquire_dxsdk_targets(targets)) {
        return;
    }

    temporary_directory controlled_dir{L"dxsdk-controlled-disconn"};
    stage_controlled_runtime_bundle(controlled_dir.path());

    std::vector<std::string_view> occupied_host_flavors;
    std::vector<std::string_view> any_device_blocked_flavors;
    for (const auto& target : targets) {
        const auto& flavor = target.flavor;
        const auto controlled_facade = controlled_dir.path() / flavor.dll_name;
        const auto controlled = run_controlled_disconnected_pair(controlled_dir.path(), flavor);

        const auto dxsdk_disconn = run_and_parse_probe(
            {L"disconnected", L"dll", flavor.wide_label, target.dll_path.native()});
        verify_reference_capture_identity(dxsdk_disconn,
            target.dll_path,
            flavor.label,
            reference_kind::dxsdk_redist);
        if (is_all_slots_occupied_skip(dxsdk_disconn)) {
            occupied_host_flavors.push_back(flavor.label);
            continue;
        }
        if ((flavor.label == "1.3" || flavor.label == "1.4") &&
            dxsdk_disconn.connected_count > 0U) {
            any_device_blocked_flavors.push_back(flavor.label);
        }

        verify_disconnected_parity(flavor.label,
            reference_kind::dxsdk_redist,
            {.reference = dxsdk_disconn,
                .expected_reference_dll = target.dll_path,
                .target = controlled.steady,
                .expected_target_dll = controlled_facade});
        verify_disconnected_parity(flavor.label,
            reference_kind::dxsdk_redist,
            {.reference = dxsdk_disconn,
                .expected_reference_dll = target.dll_path,
                .target = controlled.cycled,
                .expected_target_dll = controlled_facade});
    }

    CHECK(controlled_dir.cleanup().value() == 0);
    report_host_disconnected_gaps("Historical DXSDK XInput",
        {.occupied_flavors = occupied_host_flavors,
            .any_device_blocked_flavors = any_device_blocked_flavors});
}

TEST_CASE("xinput.dll.missing_runtime_all_facades",
    "[integration][xinput][dll][process][abi][missing-runtime]") {
    temporary_directory temp_dir{L"missing-runtime-\u0442\u0435\u0441\u0442"};
    const auto utf8_temp = native_path_to_utf8(temp_dir.path());
    const auto roundtripped_temp = utf8_to_native_path(utf8_temp);
    CHECK(paths_equal_nocase(roundtripped_temp, temp_dir.path()));

    stage_facade_bundle(temp_dir.path());

    const auto expected_staged14_dll = temp_dir.path() / L"xinput1_4.dll";
    for (const auto& flavor : all_flavors) {
        const auto staged_dll = temp_dir.path() / flavor.dll_name;
        const auto expected_sha256 = compute_file_sha256_hex(bundle_directory() / flavor.dll_name);

        const auto contract_capture =
            run_and_parse_probe({L"contract", L"dir", flavor.wide_label, temp_dir.path().native()},
                temp_dir.path());
        verify_contract_invariants(contract_capture, staged_dll, flavor.label);
        CHECK(contract_capture.module.sha256 == expected_sha256);
        if (flavor.label != "1.4") {
            verify_expected_module_identity(contract_capture.companion14, expected_staged14_dll);
        }

        const auto disconn_capture = run_and_parse_probe(
            {L"disconnected", L"dir", flavor.wide_label, temp_dir.path().native()},
            temp_dir.path());
        verify_disconnected_invariants(disconn_capture, staged_dll, flavor.label);
        CHECK(!disconn_capture.runtime.present);
        CHECK(!disconn_capture.controlled_runtime_ready);
        CHECK(!disconn_capture.runtime_disconnect_cycled);
        CHECK(disconn_capture.module.sha256 == expected_sha256);
        if (flavor.label != "1.4") {
            verify_expected_module_identity(disconn_capture.companion14, expected_staged14_dll);
        }
    }

    CHECK(temp_dir.cleanup().value() == 0);
}

// These checks validate ABI query table version/size rejection, not binary mixing of real builds.
TEST_CASE("xinput.dll.runtime_abi_table_guards",
    "[integration][xinput][dll][process][abi][differential]") {
    const auto runtime_result = run_diff_probe_checked(
        {L"runtime-abi", (bundle_directory() / L"inputnext_runtime.dll").native()});
    const auto parsed_runtime = try_parse_runtime_abi_output(runtime_result.output);
    INFO("try_parse_runtime_abi_output failed: " << (parsed_runtime ? "" : parsed_runtime.error()));
    REQUIRE(parsed_runtime.has_value());

    CHECK(parsed_runtime->xinput_v0 == "null");
    CHECK(parsed_runtime->xinput_v2 == "null");
    CHECK(parsed_runtime->xinput_vmax == "null");
    CHECK(parsed_runtime->effects_v0 == "null");
    CHECK(parsed_runtime->effects_vbad == "null");
    CHECK(parsed_runtime->core_v0 == "null");
    CHECK(parsed_runtime->core_vbad == "null");
    CHECK(parsed_runtime->xinput_v1 ==
          ("size:" + std::to_string(sizeof(input_next_runtime_api_v1)) + ",abi:1"));
    CHECK(parsed_runtime->effects_v1 ==
          ("size:" + std::to_string(sizeof(input_next_effects_api_v1)) + ",abi:1"));
    CHECK(parsed_runtime->core_v1 ==
          ("size:" + std::to_string(sizeof(input_next_core_api_v1)) + ",abi:1"));

    const std::array<std::pair<const wchar_t*, std::filesystem::path>, 2U> malformed_cases{{
        {L"diff-invalid-ver", invalid_version_fixture_path()},
        {L"diff-invalid-size", invalid_size_fixture_path()},
    }};
    for (const auto& [label, fixture_path] : malformed_cases) {
        temporary_directory temp_dir{label};
        const auto staged14 = temp_dir.path() / L"xinput1_4.dll";
        copy_fixture(bundle_directory() / L"xinput1_4.dll", staged14);
        copy_fixture(fixture_path, temp_dir.path() / L"inputnext_runtime.dll");
        copy_fixture(utf8_to_native_path(INPUTNEXT_XINPUT_EXTERNAL_CALLBACK_FIXTURE_PATH),
            temp_dir.path() / L"inputnext_external_callback.dll");

        const auto parsed =
            run_and_parse_probe({L"disconnected", L"dir", L"1.4", temp_dir.path().native()},
                temp_dir.path());
        verify_expected_module_identity(parsed.module, staged14);
        const auto& v1_disconn_case = require_case(parsed, "ord108.v1_disconn");
        CHECK(v1_disconn_case.status == ERROR_DEVICE_NOT_CONNECTED);
        CHECK(v1_disconn_case.state == "untouched");
        CHECK(v1_disconn_case.tail == "intact");

        const auto contract_parsed =
            run_and_parse_probe({L"contract", L"dir", L"1.4", temp_dir.path().native()},
                temp_dir.path());
        verify_contract_invariants(contract_parsed, staged14, "1.4");
        const auto& bad_ver_case = require_case(contract_parsed, "ord108.bad_ver_0");
        CHECK(bad_ver_case.status == ERROR_INVALID_DATA);
        CHECK(bad_ver_case.state == "untouched");
        CHECK(bad_ver_case.tail == "intact");
        CHECK(temp_dir.cleanup().value() == 0);
    }
}

TEST_CASE("xinput.dll.differential_host_slot_skip_state",
    "[integration][xinput][dll][abi][differential]") {
    const auto occupied_capture =
        try_parse_capture_output("arch=x64\n"
                                 "flavor=1.4\n"
                                 "mode=disconnected\n"
                                 "module.present=0\n"
                                 "ord108_present=1\n"
                                 "runtime.present=0\n"
                                 "controlled_runtime_ready=0\n"
                                 "runtime_disconnect_cycled=0\n"
                                 "connected_count=4\n"
                                 "disconnected_slot=none\n"
                                 "disconnected_skipped_reason=all_slots_occupied\n");
    REQUIRE(occupied_capture.has_value());
    CHECK(is_all_slots_occupied_skip(*occupied_capture));
}
