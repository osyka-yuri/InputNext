#include "gyro_parser.hpp"

#include "input/gyro_settings.hpp"
#include "input/sources.hpp"
#include "input_control_names.hpp"
#include "located_diagnostic.hpp"
#include "profiles/parser.hpp"

#include <toml++/toml.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace inputnext::profiles::detail {
namespace {

struct gyro_parse_state final {
    input::gyro_settings settings{};
    bool valid{true};
    bool threshold_present{};
};

[[nodiscard]] bool parse_number(const toml::node& node,
    const std::string_view field,
    double& target,
    const input::gyro_numeric_range& range,
    std::vector<diagnostic>& diagnostics) {
    double value{};
    if (const auto integer = node.value_exact<std::int64_t>()) {
        value = static_cast<double>(*integer);
    } else if (const auto floating = node.value_exact<double>()) {
        value = *floating;
    } else {
        diagnostics.push_back(located_diagnostic(node,
            "input.gyro." + std::string(field) + " must be a TOML number"));
        return false;
    }
    if (!range.contains(value)) {
        const auto* const lower_bound = range.minimum_inclusive ? "[" : "(";
        diagnostics.push_back(located_diagnostic(node,
            "input.gyro." + std::string(field) + " must be finite and in " + lower_bound +
                std::to_string(range.minimum) + ", " + std::to_string(range.maximum) + "]"));
        return false;
    }
    target = value;
    return true;
}

[[nodiscard]] bool parse_boolean(const toml::node& node,
    const std::string_view field,
    bool& target,
    std::vector<diagnostic>& diagnostics) {
    if (const auto value = node.value_exact<bool>()) {
        target = *value;
        return true;
    }
    diagnostics.push_back(
        located_diagnostic(node, "input.gyro." + std::string(field) + " must be a TOML boolean"));
    return false;
}

[[nodiscard]] bool parse_activation(const toml::node& node,
    const control_layout& layout,
    input::gyro_settings& settings,
    std::vector<diagnostic>& diagnostics) {
    const auto name = node.value_exact<std::string>();
    if (!name.has_value()) {
        diagnostics.push_back(located_diagnostic(node,
            "input.gyro.activation must be a TOML string naming a physical control"));
        return false;
    }
    const auto activation = resolve_control(*name, layout);
    if (!activation.has_value() || !input::is_gyro_activation_source(*activation)) {
        diagnostics.push_back(located_diagnostic(node,
            "input.gyro.activation must name an ordinary button or analog trigger"));
        return false;
    }
    settings.activation = *activation;
    return true;
}

void parse_field(const std::string_view field,
    const toml::node& node,
    const control_layout& layout,
    gyro_parse_state& state,
    std::vector<diagnostic>& diagnostics) {
    bool valid = true;
    if (field == "enabled") {
        valid = parse_boolean(node, field, state.settings.enabled, diagnostics);
    } else if (field == "activation") {
        valid = parse_activation(node, layout, state.settings, diagnostics);
    } else if (field == "threshold") {
        state.threshold_present = true;
        valid = parse_number(node,
            field,
            state.settings.threshold,
            input::gyro_threshold_range,
            diagnostics);
    } else if (field == "sensitivity_x" || field == "sensitivity_y") {
        double& target =
            field == "sensitivity_x" ? state.settings.sensitivity_x : state.settings.sensitivity_y;
        valid = parse_number(node, field, target, input::gyro_sensitivity_range, diagnostics);
    } else if (field == "invert_x" || field == "invert_y") {
        bool& target = field == "invert_x" ? state.settings.invert_x : state.settings.invert_y;
        valid = parse_boolean(node, field, target, diagnostics);
    } else if (field == "deadzone") {
        valid = parse_number(node,
            field,
            state.settings.deadzone,
            input::gyro_deadzone_range,
            diagnostics);
    } else {
        diagnostics.push_back(
            located_diagnostic(node, "Unknown input.gyro field: '" + std::string(field) + "'"));
        valid = false;
    }
    state.valid = valid && state.valid;
}

} // namespace

std::optional<input::gyro_settings> parse_gyro_settings(const toml::node& node,
    const control_layout& layout,
    std::vector<diagnostic>& diagnostics) {
    const auto* const table = node.as_table();
    if (table == nullptr) {
        diagnostics.push_back(located_diagnostic(node, "input.gyro must be a TOML table"));
        return std::nullopt;
    }

    gyro_parse_state state{};
    for (const auto& [key, value] : *table) {
        parse_field(key.str(), value, layout, state, diagnostics);
    }

    if (state.threshold_present && !input::is_trigger_source(state.settings.activation)) {
        diagnostics.push_back(located_diagnostic(node,
            "input.gyro.threshold is allowed only for a trigger activation"));
        state.valid = false;
    }
    return state.valid && input::valid_gyro_settings(state.settings) ? std::optional{state.settings}
                                                                     : std::nullopt;
}

} // namespace inputnext::profiles::detail
