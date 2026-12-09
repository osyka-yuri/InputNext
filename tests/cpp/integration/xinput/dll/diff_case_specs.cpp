#include "diff_case_specs.hpp"

#include <Windows.h>

#include <span>
#include <string_view>
#include <vector>

namespace inputnext::xinput_dll_tests {

std::vector<expected_case_spec> expected_contract_cases(const std::string_view flavor,
    const bool include_null_dsound) {
    std::vector<expected_case_spec> cases{
        {.name = "get_state.bad_index",
            .x86_stack_bytes = 8,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "untouched"},
        {.name = "get_state.null_out",
            .x86_stack_bytes = 8,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "na"},
        {.name = "set_state.bad_index",
            .x86_stack_bytes = 8,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "na"},
        {.name = "set_state.null_in",
            .x86_stack_bytes = 8,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "na"},
        {.name = "get_caps.bad_index",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "untouched"},
        {.name = "get_caps.bad_index_bad_flags",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "untouched"},
        {.name = "get_caps.bad_flags",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "untouched"},
        {.name = "get_caps.bad_index_null",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "na"},
        {.name = "get_caps.flags_before_null",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "na"},
        {.name = "get_caps.null_out",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "na"},
    };
    if (flavor == "1.3" || flavor == "1.4") {
        cases.insert(cases.end(),
            {
                {.name = "get_battery.bad_index",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "get_battery.bad_index_unknown_type",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "get_battery.null_out",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "get_keystroke.bad_index",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "get_keystroke.null_out",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "get_keystroke.bad_index_null",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "ord100.bad_index",
                    .x86_stack_bytes = 8,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "ord100.null_out",
                    .x86_stack_bytes = 8,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "ord101.bad_index",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "ord101.null_ctx",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "ord101.bad_index_null",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "ord102.bad_index",
                    .x86_stack_bytes = 4,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "ord103.bad_index",
                    .x86_stack_bytes = 4,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "enable.true",
                    .x86_stack_bytes = 4,
                    .expected_status = 0U,
                    .expected_state = "na"},
            });
    }
    if (flavor == "1.4") {
        cases.insert(cases.end(),
            {
                {.name = "get_audio.bad_index",
                    .x86_stack_bytes = 20,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "get_audio.bad_index_all_null",
                    .x86_stack_bytes = 20,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "get_audio.all_null_counts",
                    .x86_stack_bytes = 20,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "get_audio.render_buf_no_count",
                    .x86_stack_bytes = 20,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "get_audio.capture_buf_no_count",
                    .x86_stack_bytes = 20,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "ord108.bad_index_precedence",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "ord108.bad_flags_precedence",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "ord108.flags_null_precedence",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "ord108.null_out_precedence",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
                {.name = "ord108.bad_ver_0",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_INVALID_DATA,
                    .expected_state = "untouched"},
                {.name = "ord108.bad_ver_2",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_INVALID_DATA,
                    .expected_state = "untouched"},
                {.name = "ord108.v1_bad_index",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "ord108.v1_bad_flags",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "untouched"},
                {.name = "ord108.v1_null_out",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_BAD_ARGUMENTS,
                    .expected_state = "na"},
            });
    }
    if (flavor == "1.3" || flavor == "9.1.0") {
        cases.push_back({.name = "get_dsound.bad_index",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_BAD_ARGUMENTS,
            .expected_state = "untouched"});
        if (include_null_dsound) {
            cases.insert(cases.end(),
                {
                    {.name = "get_dsound.bad_index_null_capture",
                        .x86_stack_bytes = 12,
                        .expected_status = ERROR_BAD_ARGUMENTS,
                        .expected_state = "untouched"},
                    {.name = "get_dsound.null_capture",
                        .x86_stack_bytes = 12,
                        .expected_status = ERROR_BAD_ARGUMENTS,
                        .expected_state = "untouched"},
                    {.name = "get_dsound.null_render",
                        .x86_stack_bytes = 12,
                        .expected_status = ERROR_BAD_ARGUMENTS,
                        .expected_state = "untouched"},
                    {.name = "get_dsound.both_null",
                        .x86_stack_bytes = 12,
                        .expected_status = ERROR_BAD_ARGUMENTS,
                        .expected_state = "na"},
                });
        }
    }
    return cases;
}

std::vector<expected_case_spec> expected_disconnected_cases(const std::string_view flavor,
    const bool has_no_connected_devices) {
    std::vector<expected_case_spec> cases{
        {.name = "get_state.disconn",
            .x86_stack_bytes = 8,
            .expected_status = ERROR_DEVICE_NOT_CONNECTED,
            .expected_state = "untouched"},
        {.name = "set_state.disconn",
            .x86_stack_bytes = 8,
            .expected_status = ERROR_DEVICE_NOT_CONNECTED,
            .expected_state = "na"},
        {.name = "get_caps.disconn",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_DEVICE_NOT_CONNECTED,
            .expected_state = "untouched"},
        {.name = "get_caps.disconn_gamepad",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_DEVICE_NOT_CONNECTED,
            .expected_state = "untouched"},
    };
    if (flavor == "1.3" || flavor == "1.4") {
        cases.insert(cases.end(),
            {
                {.name = "get_battery.disconn_gamepad",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_DEVICE_NOT_CONNECTED,
                    .expected_state = "zeroed"},
                {.name = "get_battery.disconn_headset",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_DEVICE_NOT_CONNECTED,
                    .expected_state = "zeroed"},
                {.name = "get_battery.disconn_unknown_type",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_DEVICE_NOT_CONNECTED,
                    .expected_state = "zeroed"},
                {.name = "get_keystroke.disconn",
                    .x86_stack_bytes = 12,
                    .expected_status = ERROR_DEVICE_NOT_CONNECTED,
                    .expected_state = "untouched"},
                {.name = "ord100.disconn",
                    .x86_stack_bytes = 8,
                    .expected_status = ERROR_DEVICE_NOT_CONNECTED,
                    .expected_state = "untouched"},
            });
        if (has_no_connected_devices) {
            cases.push_back({.name = "get_keystroke.any_no_devices",
                .x86_stack_bytes = 12,
                .expected_status = ERROR_EMPTY,
                .expected_state = "untouched"});
        }
    }
    if (flavor == "1.4") {
        cases.insert(cases.end(),
            {
                {.name = "get_audio.disconn",
                    .x86_stack_bytes = 20,
                    .expected_status = ERROR_DEVICE_NOT_CONNECTED,
                    .expected_state = "untouched"},
                {.name = "ord108.v1_disconn",
                    .x86_stack_bytes = 16,
                    .expected_status = ERROR_DEVICE_NOT_CONNECTED,
                    .expected_state = "untouched"},
            });
    }
    if (flavor == "1.3" || flavor == "9.1.0") {
        cases.push_back({.name = "get_dsound.disconn",
            .x86_stack_bytes = 12,
            .expected_status = ERROR_DEVICE_NOT_CONNECTED,
            .expected_state = "untouched"});
    }
    return cases;
}

const expected_case_spec* find_case_spec(const std::span<const expected_case_spec> specs,
    const std::string_view case_name) noexcept {
    for (const auto& spec : specs) {
        if (spec.name == case_name) {
            return &spec;
        }
    }
    return nullptr;
}

} // namespace inputnext::xinput_dll_tests
