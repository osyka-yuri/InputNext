#include "diff_capture_parser.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace inputnext::xinput_dll_tests {
namespace {

template <typename IntType>
[[nodiscard]] std::expected<IntType, std::string> try_parse_int(const std::string_view text,
    const std::string_view label) {
    if (text.empty()) {
        return std::unexpected{"empty " + std::string{label} + " field"};
    }
    IntType value{};
    const char* const begin = text.data();
    const char* const finish = begin + text.size();
    const auto [ptr, ec] = std::from_chars(begin, finish, value);
    if (ec != std::errc{} || ptr != finish) {
        return std::unexpected{"invalid " + std::string{label} + ": '" + std::string{text} + "'"};
    }
    return value;
}

[[nodiscard]] std::expected<std::uint32_t, std::string> try_parse_u32(const std::string_view text) {
    return try_parse_int<std::uint32_t>(text, "unsigned integer");
}

[[nodiscard]] std::expected<std::int32_t, std::string> try_parse_i32(const std::string_view text) {
    return try_parse_int<std::int32_t>(text, "signed integer");
}

[[nodiscard]] std::expected<void, std::string> validate_state_value(const std::string_view value) {
    if (value != "na" && value != "untouched" && value != "zeroed" && value != "modified") {
        return std::unexpected{"invalid 'state' value: '" + std::string{value} + "'"};
    }
    return {};
}

[[nodiscard]] std::expected<void, std::string> validate_tail_value(const std::string_view value) {
    if (value != "na" && value != "intact" && value != "corrupted") {
        return std::unexpected{"invalid 'tail' value: '" + std::string{value} + "'"};
    }
    return {};
}

[[nodiscard]] std::expected<std::string_view, std::string>
take_case_field(std::string_view& remaining, const std::string_view prefix, const bool is_last) {
    const auto comma = remaining.find(',');
    if (!is_last && comma == std::string_view::npos) {
        return std::unexpected{"missing required case field before '" + std::string{prefix} + "'"};
    }
    if (is_last && comma != std::string_view::npos) {
        return std::unexpected{
            "unexpected trailing case field: '" + std::string{remaining.substr(comma + 1U)} + "'"};
    }
    const auto token = comma == std::string_view::npos ? remaining : remaining.substr(0U, comma);
    remaining = comma == std::string_view::npos ? std::string_view{} : remaining.substr(comma + 1U);
    if (!token.starts_with(prefix)) {
        return std::unexpected{
            "expected case field '" + std::string{prefix} + "', got '" + std::string{token} + "'"};
    }
    const auto val = token.substr(prefix.size());
    if (val.empty()) {
        return std::unexpected{"empty value for case field '" + std::string{prefix} + "'"};
    }
    return val;
}

[[nodiscard]] std::expected<bool, std::string> parse_bool01(const std::string_view value) {
    if (value == "0") {
        return false;
    }
    if (value == "1") {
        return true;
    }
    return std::unexpected{"invalid boolean value: '" + std::string{value} + "'"};
}

struct kv_pair final {
    std::string_view key;
    std::string_view value;
};

[[nodiscard]] std::expected<std::optional<kv_pair>, std::string> next_kv_line(
    std::string_view& remaining) {
    if (remaining.empty()) {
        return std::optional<kv_pair>{};
    }
    const auto newline = remaining.find('\n');
    auto line = newline == std::string_view::npos ? remaining : remaining.substr(0U, newline);
    remaining =
        newline == std::string_view::npos ? std::string_view{} : remaining.substr(newline + 1U);
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1U);
    }
    const auto equals = line.find('=');
    if (equals == std::string_view::npos || equals == 0U) {
        return std::unexpected{"malformed capture line: '" + std::string{line} + "'"};
    }
    return std::optional<kv_pair>{
        kv_pair{.key = line.substr(0U, equals), .value = line.substr(equals + 1U)}};
}

[[nodiscard]] std::expected<std::string_view, std::string>
expect_kv_line(std::string_view& remaining, const std::string_view expected_key) {
    const auto next = next_kv_line(remaining);
    if (!next) {
        return std::unexpected{next.error()};
    }
    if (!next->has_value()) {
        return std::unexpected{"missing expected key: '" + std::string{expected_key} + "'"};
    }
    if ((*next)->key != expected_key) {
        return std::unexpected{"expected key '" + std::string{expected_key} + "', got '" +
                               std::string{(*next)->key} + "'"};
    }
    return (*next)->value;
}

[[nodiscard]] std::expected<bool, std::string> expect_bool_line(std::string_view& remaining,
    const std::string_view expected_key) {
    const auto value = expect_kv_line(remaining, expected_key);
    if (!value) {
        return std::unexpected{value.error()};
    }
    return parse_bool01(*value);
}

[[nodiscard]] std::expected<void, std::string> read_module_identity(std::string_view& remaining,
    const std::string_view prefix,
    module_identity_info& target) {
    const auto present = expect_bool_line(remaining, std::string{prefix} + ".present");
    if (!present) {
        return std::unexpected{present.error()};
    }
    target.present = *present;
    if (!target.present) {
        return {};
    }

    const std::array<std::pair<const char*, std::string*>, 6U> fields{{
        {"path", &target.path},
        {"real_path", &target.real_path},
        {"machine", &target.machine},
        {"timestamp", &target.timestamp},
        {"size_of_image", &target.size_of_image},
        {"sha256", &target.sha256},
    }};
    for (const auto& [field_name, destination] : fields) {
        const std::string full_key = std::string{prefix} + "." + field_name;
        const auto value = expect_kv_line(remaining, full_key);
        if (!value) {
            return std::unexpected{value.error()};
        }
        if (value->empty()) {
            return std::unexpected{"empty module field: '" + full_key + "'"};
        }
        *destination = std::string{*value};
    }
    return {};
}

[[nodiscard]] std::expected<void, std::string> append_case_entry(const kv_pair& entry,
    parsed_capture& parsed) {
    const std::string_view case_name = entry.key.substr(5U);
    if (case_name.empty()) {
        return std::unexpected{"empty differential scenario ID"};
    }
    if (std::ranges::any_of(parsed.cases,
            [&](const auto& existing) { return existing.name == case_name; })) {
        return std::unexpected{"duplicate differential scenario ID: " + std::string{case_name}};
    }
    const auto outcome = try_parse_case_value(entry.value);
    if (!outcome) {
        return std::unexpected{"case '" + std::string{case_name} + "': " + outcome.error()};
    }
    parsed.cases.push_back({.name = std::string{case_name}, .outcome = *outcome});
    return {};
}

[[nodiscard]] std::expected<void, std::string> consume_case_entries(std::string_view& remaining,
    parsed_capture& parsed) {
    while (!remaining.empty()) {
        std::string_view lookahead = remaining;
        const auto peek = next_kv_line(lookahead);
        if (!peek) {
            return std::unexpected{peek.error()};
        }
        if (!peek->has_value() || !(*peek)->key.starts_with("case.")) {
            break;
        }
        remaining = lookahead;
        if (const auto added = append_case_entry(**peek, parsed); !added) {
            return added;
        }
    }
    return {};
}

[[nodiscard]] std::expected<void, std::string> read_contract_body(std::string_view& remaining,
    parsed_capture& parsed) {
    if (const auto status = consume_case_entries(remaining, parsed); !status) {
        return status;
    }
    const auto runtime_loaded = expect_bool_line(remaining, "contract_runtime_loaded");
    if (!runtime_loaded) {
        return std::unexpected{runtime_loaded.error()};
    }
    parsed.contract_runtime_loaded = *runtime_loaded;
    if (parsed.flavor != "9.1.0") {
        const auto enable_val = expect_kv_line(remaining, "case.enable.true");
        if (!enable_val) {
            return std::unexpected{enable_val.error()};
        }
        if (const auto added =
                append_case_entry(kv_pair{.key = "case.enable.true", .value = *enable_val}, parsed);
            !added) {
            return added;
        }
    }
    return {};
}

[[nodiscard]] std::expected<void, std::string> read_disconnected_body(std::string_view& remaining,
    parsed_capture& parsed) {
    if (const auto status = read_module_identity(remaining, "runtime", parsed.runtime); !status) {
        return status;
    }
    const auto ready = expect_bool_line(remaining, "controlled_runtime_ready");
    if (!ready) {
        return std::unexpected{ready.error()};
    }
    parsed.controlled_runtime_ready = *ready;

    const auto cycled = expect_bool_line(remaining, "runtime_disconnect_cycled");
    if (!cycled) {
        return std::unexpected{cycled.error()};
    }
    parsed.runtime_disconnect_cycled = *cycled;

    const auto count_val = expect_kv_line(remaining, "connected_count");
    if (!count_val) {
        return std::unexpected{count_val.error()};
    }
    const auto count = try_parse_u32(*count_val);
    if (!count || *count > 4U) {
        return std::unexpected{"invalid connected_count: '" + std::string{*count_val} + "'"};
    }
    parsed.connected_count = *count;

    const auto slot_val = expect_kv_line(remaining, "disconnected_slot");
    if (!slot_val) {
        return std::unexpected{slot_val.error()};
    }
    if (*slot_val != "none" && *slot_val != "0" && *slot_val != "1" && *slot_val != "2" &&
        *slot_val != "3") {
        return std::unexpected{"invalid disconnected_slot: '" + std::string{*slot_val} + "'"};
    }
    parsed.disconnected_slot = std::string{*slot_val};

    const auto skip_val = expect_kv_line(remaining, "disconnected_skipped_reason");
    if (!skip_val) {
        return std::unexpected{skip_val.error()};
    }
    if (*skip_val != "none" && *skip_val != "all_slots_occupied") {
        return std::unexpected{
            "unexpected disconnected_skipped_reason: '" + std::string{*skip_val} + "'"};
    }
    parsed.disconnected_skipped_reason = std::string{*skip_val};

    if (parsed.disconnected_skipped_reason == "none") {
        if (const auto status = consume_case_entries(remaining, parsed); !status) {
            return status;
        }
    }
    return {};
}

} // namespace

std::expected<case_result, std::string> try_parse_case_value(const std::string_view value) {
    std::string_view remaining = value;
    const auto status_raw = take_case_field(remaining, "status:", false);
    if (!status_raw) {
        return std::unexpected{status_raw.error()};
    }
    const auto status = try_parse_u32(*status_raw);
    if (!status) {
        return std::unexpected{status.error()};
    }
    const auto stack_raw = take_case_field(remaining, "stack:", false);
    if (!stack_raw) {
        return std::unexpected{stack_raw.error()};
    }
    const auto stack = try_parse_i32(*stack_raw);
    if (!stack) {
        return std::unexpected{stack.error()};
    }
    const auto state_raw = take_case_field(remaining, "state:", false);
    if (!state_raw) {
        return std::unexpected{state_raw.error()};
    }
    if (const auto valid = validate_state_value(*state_raw); !valid) {
        return std::unexpected{valid.error()};
    }
    const auto tail_raw = take_case_field(remaining, "tail:", true);
    if (!tail_raw) {
        return std::unexpected{tail_raw.error()};
    }
    if (const auto valid = validate_tail_value(*tail_raw); !valid) {
        return std::unexpected{valid.error()};
    }
    return case_result{
        .status = *status,
        .stack = *stack,
        .state = std::string{*state_raw},
        .tail = std::string{*tail_raw},
    };
}

std::expected<parsed_capture, std::string> try_parse_capture_output(const std::string_view output) {
    parsed_capture parsed{};
    std::string_view remaining = output;

    const auto arch = expect_kv_line(remaining, "arch");
    if (!arch) {
        return std::unexpected{arch.error()};
    }
    if (*arch != "x64" && *arch != "x86") {
        return std::unexpected{"invalid arch: '" + std::string{*arch} + "'"};
    }
    parsed.arch = std::string{*arch};

    const auto flavor = expect_kv_line(remaining, "flavor");
    if (!flavor) {
        return std::unexpected{flavor.error()};
    }
    if (*flavor != "1.3" && *flavor != "1.4" && *flavor != "9.1.0") {
        return std::unexpected{"invalid flavor: '" + std::string{*flavor} + "'"};
    }
    parsed.flavor = std::string{*flavor};

    const auto mode = expect_kv_line(remaining, "mode");
    if (!mode) {
        return std::unexpected{mode.error()};
    }
    if (*mode != "contract" && *mode != "disconnected") {
        return std::unexpected{"invalid mode: '" + std::string{*mode} + "'"};
    }
    parsed.mode = std::string{*mode};

    if (const auto status = read_module_identity(remaining, "module", parsed.module); !status) {
        return std::unexpected{status.error()};
    }
    const auto ord108 = expect_bool_line(remaining, "ord108_present");
    if (!ord108) {
        return std::unexpected{ord108.error()};
    }
    parsed.ord108_present = *ord108;

    const auto body_status = parsed.mode == "contract" ? read_contract_body(remaining, parsed)
                                                       : read_disconnected_body(remaining, parsed);
    if (!body_status) {
        return std::unexpected{body_status.error()};
    }

    if (parsed.flavor != "1.4") {
        if (const auto status = read_module_identity(remaining, "companion14", parsed.companion14);
            !status) {
            return std::unexpected{status.error()};
        }
    }
    if (!remaining.empty()) {
        return std::unexpected{"unexpected trailing capture output"};
    }
    return parsed;
}

std::expected<runtime_abi_capture, std::string> try_parse_runtime_abi_output(
    const std::string_view output) {
    struct expected_field final {
        std::string_view key;
        std::string_view runtime_abi_capture::* target = nullptr;
    };

    static constexpr std::array<expected_field, 10U> kFields{{
        {.key = "xinput.v0", .target = &runtime_abi_capture::xinput_v0},
        {.key = "xinput.v2", .target = &runtime_abi_capture::xinput_v2},
        {.key = "xinput.vmax", .target = &runtime_abi_capture::xinput_vmax},
        {.key = "xinput.v1", .target = &runtime_abi_capture::xinput_v1},
        {.key = "effects.v0", .target = &runtime_abi_capture::effects_v0},
        {.key = "effects.vbad", .target = &runtime_abi_capture::effects_vbad},
        {.key = "effects.v1", .target = &runtime_abi_capture::effects_v1},
        {.key = "core.v0", .target = &runtime_abi_capture::core_v0},
        {.key = "core.vbad", .target = &runtime_abi_capture::core_vbad},
        {.key = "core.v1", .target = &runtime_abi_capture::core_v1},
    }};

    runtime_abi_capture parsed{};
    std::string_view remaining = output;
    for (const auto& field : kFields) {
        const auto value = expect_kv_line(remaining, field.key);
        if (!value) {
            return std::unexpected{value.error()};
        }
        if (value->empty()) {
            return std::unexpected{"empty value for key: '" + std::string{field.key} + "'"};
        }
        parsed.*field.target = *value;
    }
    if (!remaining.empty()) {
        return std::unexpected{"unexpected trailing runtime ABI output"};
    }
    return parsed;
}

} // namespace inputnext::xinput_dll_tests
