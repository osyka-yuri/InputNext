#include "remap_parser.hpp"

#include "gesture_parser.hpp"
#include "input/gestures/types.hpp"
#include "input/keyboard_key.hpp"
#include "input/program.hpp"
#include "input/remappable_buttons.hpp"
#include "input/route_constraints.hpp"
#include "input/sources.hpp"
#include "input_control_names.hpp"
#include "located_diagnostic.hpp"
#include "profiles/parser.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace inputnext::profiles::detail {
namespace {

using input::is_trigger_source;
using input::program_builder;
using input::remappable_buttons;
using input::route;
using input::source;
using input::target_kind;

[[nodiscard]] std::optional<input::mouse_button> parse_mouse_button(
    const std::string_view name) noexcept {
    if (name == "left") {
        return input::mouse_button::left;
    }
    if (name == "right") {
        return input::mouse_button::right;
    }
    if (name == "middle") {
        return input::mouse_button::middle;
    }
    if (name == "x1") {
        return input::mouse_button::x1;
    }
    if (name == "x2") {
        return input::mouse_button::x2;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<input::wheel_direction> parse_wheel_direction(
    const std::string_view name) noexcept {
    if (name == "up") {
        return input::wheel_direction::up;
    }
    if (name == "down") {
        return input::wheel_direction::down;
    }
    if (name == "left") {
        return input::wheel_direction::left;
    }
    if (name == "right") {
        return input::wheel_direction::right;
    }
    return std::nullopt;
}

using seen_sources = std::array<bool, static_cast<std::size_t>(source::count)>;

[[nodiscard]] std::optional<route> parse_target_name(const std::string_view name,
    const control_layout& layout) noexcept {
    if (name == "disabled") {
        return route{.kind = target_kind::disabled};
    }
    const auto control = resolve_control(name, layout);
    if (!control.has_value()) {
        return std::nullopt;
    }
    if (is_trigger_source(*control)) {
        return route{.kind = target_kind::trigger,
            .right_trigger = *control == source::right_trigger};
    }
    const auto index = static_cast<std::size_t>(*control);
    if (index < remappable_buttons.size()) {
        return route{.kind = target_kind::button, .button = remappable_buttons[index].button};
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<double> parse_threshold(const toml::node& node,
    std::vector<diagnostic>& diagnostics) {
    double value{};
    if (const auto integer = node.value_exact<std::int64_t>()) {
        value = static_cast<double>(*integer);
    } else if (const auto floating = node.value_exact<double>()) {
        value = *floating;
    } else {
        diagnostics.push_back(
            located_diagnostic(node, "Input remap threshold must be a TOML number"));
        return std::nullopt;
    }
    if (!std::isfinite(value) || value <= 0.0 || value > 1.0) {
        diagnostics.push_back(
            located_diagnostic(node, "Input remap threshold must be finite and in (0, 1]"));
        return std::nullopt;
    }
    return value;
}

struct rule_fields final {
    const toml::node* from{};
    const toml::node* to{};
    const toml::node* threshold{};
};

[[nodiscard]] std::optional<rule_fields> read_rule_fields(const toml::table& table,
    std::vector<diagnostic>& diagnostics) {
    rule_fields fields{};
    bool valid = true;
    for (const auto& [key, value] : table) {
        const std::string_view name = key.str();
        if (name == "from") {
            fields.from = &value;
        } else if (name == "to") {
            fields.to = &value;
        } else if (name == "threshold") {
            fields.threshold = &value;
        } else {
            diagnostics.push_back(located_diagnostic(value,
                "Unknown input remap rule field: '" + std::string(name) + "'"));
            valid = false;
        }
    }
    return valid ? std::optional{fields} : std::nullopt;
}

[[nodiscard]] std::optional<route> parse_system_target(const toml::table& table,
    std::vector<diagnostic>& diagnostics) {
    constexpr auto invalid_destination =
        "System input destination must contain exactly one 'key', 'mouse_button', "
        "or 'mouse_wheel' field";
    if (table.size() != 1U) {
        diagnostics.push_back(located_diagnostic(table, invalid_destination));
        return std::nullopt;
    }
    // The table iterator owns the entry proxy.
    const auto entry = table.begin();
    const auto& [field, node] = *entry;
    const auto kind = field.str();
    if (kind != "key" && kind != "mouse_button" && kind != "mouse_wheel") {
        diagnostics.push_back(located_diagnostic(table, invalid_destination));
        return std::nullopt;
    }
    const auto name = node.value_exact<std::string>();
    if (!name.has_value()) {
        diagnostics.push_back(located_diagnostic(node,
            "System input field '" + std::string(kind) + "' must be a TOML string"));
        return std::nullopt;
    }
    if (kind == "key") {
        if (const auto key = input::parse_keyboard_key(*name); key.has_value()) {
            return route{.kind = target_kind::keyboard, .key = *key};
        }
    } else if (kind == "mouse_button") {
        if (const auto button = parse_mouse_button(*name); button.has_value()) {
            return route{.kind = target_kind::mouse, .mouse = *button};
        }
    } else {
        if (const auto direction = parse_wheel_direction(*name); direction.has_value()) {
            return route{.kind = target_kind::wheel, .wheel = *direction};
        }
    }
    diagnostics.push_back(located_diagnostic(node,
        "Unknown or unsupported '" + std::string(kind) + "' destination '" + *name + "'"));
    return std::nullopt;
}

[[nodiscard]] std::optional<route> parse_target_node(const toml::node& node,
    const control_layout& layout,
    std::vector<diagnostic>& diagnostics) {
    if (const auto* table = node.as_table(); table != nullptr) {
        return parse_system_target(*table, diagnostics);
    }
    const auto target_name = node.value_exact<std::string>();
    if (!target_name.has_value()) {
        diagnostics.push_back(located_diagnostic(node,
            "Input remap destination must be a TOML string or system-input table"));
        return std::nullopt;
    }
    auto target = parse_target_name(*target_name, layout);
    if (!target.has_value()) {
        diagnostics.push_back(
            located_diagnostic(node, "Unknown input remap destination: '" + *target_name + "'"));
    }
    return target;
}

[[nodiscard]] std::optional<std::vector<route>> parse_targets(const toml::node& node,
    const control_layout& layout,
    std::vector<diagnostic>& diagnostics) {
    std::vector<route> targets;
    if (const auto* array = node.as_array(); array != nullptr) {
        if (array->empty()) {
            diagnostics.push_back(located_diagnostic(node,
                "Input remap destination array must contain at least one action"));
            return std::nullopt;
        }
        targets.reserve(array->size());
        for (const auto& member : *array) {
            if (member.is_array()) {
                diagnostics.push_back(
                    located_diagnostic(member, "Input remap destination arrays cannot be nested"));
                return std::nullopt;
            }
            auto target = parse_target_node(member, layout, diagnostics);
            if (!target.has_value()) {
                return std::nullopt;
            }
            targets.push_back(*target);
        }
    } else {
        auto target = parse_target_node(node, layout, diagnostics);
        if (!target.has_value()) {
            return std::nullopt;
        }
        targets.push_back(*target);
    }

    if (targets.size() > 1U && std::ranges::any_of(targets, [](const route& target) {
            return target.kind == target_kind::disabled;
        })) {
        diagnostics.push_back(
            located_diagnostic(node, "Disabled cannot be combined with other input remap actions"));
        return std::nullopt;
    }
    return targets;
}

[[nodiscard]] bool apply_threshold(const toml::node* threshold_node,
    const source input_source,
    const std::span<route> targets,
    std::vector<diagnostic>& diagnostics) {
    if (threshold_node == nullptr) {
        return true;
    }
    if (!input::allows_trigger_threshold(input_source, std::span<const route>{targets})) {
        diagnostics.push_back(located_diagnostic(*threshold_node,
            "Threshold is allowed only for an analog trigger mapped to a gamepad button or system "
            "input"));
        return false;
    }
    const auto threshold = parse_threshold(*threshold_node, diagnostics);
    if (!threshold.has_value()) {
        return false;
    }
    for (auto& target : targets) {
        target.threshold = *threshold;
    }
    return true;
}

[[nodiscard]] std::optional<std::vector<route>> parse_routes(const rule_fields& fields,
    const source input_source,
    const control_layout& layout,
    const toml::node& context,
    std::vector<diagnostic>& diagnostics) {
    if (fields.to == nullptr) {
        diagnostics.push_back(located_diagnostic(context, "Input remap rule requires 'to'"));
        return std::nullopt;
    }
    auto targets = parse_targets(*fields.to, layout, diagnostics);
    if (!targets.has_value()) {
        return std::nullopt;
    }
    if (input::is_gesture_source(input_source) &&
        !input::allows_gesture_targets(std::span<const route>{*targets})) {
        diagnostics.push_back(located_diagnostic(*fields.to,
            "A touchpad gesture must map to a key, mouse button, mouse wheel, or disabled"));
        return std::nullopt;
    }
    if (!apply_threshold(fields.threshold, input_source, *targets, diagnostics)) {
        return std::nullopt;
    }
    return targets;
}

[[nodiscard]] std::optional<std::uint32_t> parse_chord_members(const toml::array& array,
    const control_layout& layout,
    std::vector<diagnostic>& diagnostics) {
    if (array.size() < 2U) {
        diagnostics.push_back(located_diagnostic(array,
            "An input chord must contain at least two distinct physical controls"));
        return std::nullopt;
    }

    std::uint32_t members{};
    for (const auto& node : array) {
        const auto name = node.value_exact<std::string>();
        if (!name.has_value()) {
            diagnostics.push_back(
                located_diagnostic(node, "Input chord members must be control-name strings"));
            return std::nullopt;
        }
        const auto input_source = resolve_control(*name, layout);
        if (!input_source.has_value() ||
            static_cast<std::size_t>(*input_source) >= input::physical_source_count) {
            diagnostics.push_back(located_diagnostic(node,
                "Unknown or non-holdable input chord member: '" + *name + "'"));
            return std::nullopt;
        }
        const auto bit = std::uint32_t{1U} << static_cast<std::uint32_t>(*input_source);
        if ((members & bit) != 0U) {
            diagnostics.push_back(located_diagnostic(node,
                "Duplicate input chord member after name resolution: '" + *name + "'"));
            return std::nullopt;
        }
        members |= bit;
    }
    if (std::popcount(members & input::touch_source_mask) > 1) {
        diagnostics.push_back(located_diagnostic(array,
            "An input chord can contain at most one touchpad click source"));
        return std::nullopt;
    }
    return members;
}

void parse_chord_rule(const toml::node& node,
    const toml::array& array,
    const rule_fields& fields,
    const control_layout& layout,
    program_builder& builder,
    std::vector<diagnostic>& diagnostics) {
    const auto members = parse_chord_members(array, layout, diagnostics);
    if (!members.has_value() || fields.to == nullptr) {
        if (fields.to == nullptr) {
            diagnostics.push_back(located_diagnostic(node, "Input remap rule requires 'to'"));
        }
        return;
    }

    auto destinations = parse_targets(*fields.to, layout, diagnostics);
    if (!destinations.has_value()) {
        return;
    }
    if (fields.threshold != nullptr) {
        if ((*members & input::trigger_source_mask) == 0U) {
            diagnostics.push_back(located_diagnostic(*fields.threshold,
                "Threshold is allowed only when an input chord contains an analog trigger"));
            return;
        }
        const auto parsed_threshold = parse_threshold(*fields.threshold, diagnostics);
        if (!parsed_threshold.has_value()) {
            return;
        }
        for (auto& destination : *destinations) {
            destination.threshold = *parsed_threshold;
        }
    }
    if (!builder.add_chord(*members, *destinations)) {
        diagnostics.push_back(
            located_diagnostic(node, "Invalid or duplicate input chord assignment"));
    }
}

[[nodiscard]] bool register_source(const source input_source,
    const std::string_view name,
    const toml::node& location,
    seen_sources& seen,
    std::vector<diagnostic>& diagnostics) {
    const auto index = static_cast<std::size_t>(input_source);
    if (seen[index]) {
        diagnostics.push_back(located_diagnostic(location,
            "Duplicate input remap source: '" + std::string(name) + "'"));
        return false;
    }
    seen[index] = true;
    return true;
}

void apply_gesture_rule(const toml::node& node,
    const rule_fields& fields,
    const input::gesture_selector& selector,
    const control_layout& layout,
    program_builder& builder,
    seen_sources& seen,
    bool& has_double_tap,
    std::vector<diagnostic>& diagnostics) {
    has_double_tap |= selector.gesture == input::gesture_type::double_tap;
    if (fields.threshold != nullptr) {
        diagnostics.push_back(located_diagnostic(*fields.threshold,
            "Threshold is not supported for structured gesture selectors"));
        return;
    }
    if (fields.to == nullptr) {
        diagnostics.push_back(located_diagnostic(node, "Input remap rule requires 'to'"));
        return;
    }
    auto targets = parse_targets(*fields.to, layout, diagnostics);
    if (!targets.has_value()) {
        return;
    }
    if (!input::allows_gesture_targets(std::span<const route>{*targets})) {
        diagnostics.push_back(located_diagnostic(*fields.to,
            "A touchpad gesture must map to a key, mouse button, mouse wheel, or disabled"));
        return;
    }

    if (const auto legacy_source = input::legacy_gesture_source(selector);
        legacy_source.has_value()) {
        if (!register_source(*legacy_source, "gesture selector", *fields.from, seen, diagnostics)) {
            return;
        }
        if (!builder.set(*legacy_source, *targets)) {
            diagnostics.push_back(located_diagnostic(node, "Invalid input remap assignment"));
        }
        return;
    }
    if (!builder.add_gesture(selector, *targets)) {
        diagnostics.push_back(located_diagnostic(node, "Invalid or duplicate gesture assignment"));
    }
}

void parse_rule(const toml::node& node,
    const control_layout& layout,
    program_builder& builder,
    seen_sources& seen,
    bool& has_double_tap,
    std::vector<diagnostic>& diagnostics) {
    const auto* table = node.as_table();
    if (table == nullptr) {
        diagnostics.push_back(
            located_diagnostic(node, "Each input.remap entry must be a TOML table"));
        return;
    }

    const auto fields = read_rule_fields(*table, diagnostics);
    if (!fields.has_value()) {
        return;
    }
    if (fields->from == nullptr) {
        diagnostics.push_back(located_diagnostic(node, "Input remap rule requires 'from'"));
        return;
    }
    if (fields->from->as_table() != nullptr) {
        const auto selector = parse_gesture_selector(*fields->from, layout, diagnostics);
        if (selector.has_value()) {
            apply_gesture_rule(node,
                *fields,
                *selector,
                layout,
                builder,
                seen,
                has_double_tap,
                diagnostics);
        }
        return;
    }
    if (const auto* array = fields->from->as_array(); array != nullptr) {
        parse_chord_rule(node, *array, *fields, layout, builder, diagnostics);
        return;
    }
    const auto source_name = fields->from->value_exact<std::string>();
    if (!source_name.has_value()) {
        diagnostics.push_back(located_diagnostic(*fields->from,
            "Input remap source must be a TOML string or an array of strings"));
        return;
    }
    const auto input_source = resolve_control(*source_name, layout);
    if (!input_source.has_value()) {
        const auto gesture = parse_gesture_name(*source_name);
        if (!gesture.has_value()) {
            diagnostics.push_back(located_diagnostic(*fields->from,
                "Unknown input remap source: '" + *source_name + "'"));
            return;
        }
        const auto selector = default_gesture_selector(*gesture);
        if (!input::valid_gesture_selector(selector)) {
            diagnostics.push_back(located_diagnostic(*fields->from,
                "Invalid gesture selector combination: check gesture and default fingers"));
            return;
        }
        apply_gesture_rule(node,
            *fields,
            selector,
            layout,
            builder,
            seen,
            has_double_tap,
            diagnostics);
        return;
    }
    if (!register_source(*input_source, *source_name, *fields->from, seen, diagnostics)) {
        return;
    }
    const auto targets = parse_routes(*fields, *input_source, layout, node, diagnostics);
    if (targets.has_value() && !builder.set(*input_source, *targets)) {
        diagnostics.push_back(located_diagnostic(node, "Invalid input remap assignment"));
    }
}

} // namespace

bool parse_remap(const toml::node& node,
    const control_layout& layout,
    input::program_builder& builder,
    std::vector<diagnostic>& diagnostics) {
    const auto* array = node.as_array();
    if (array == nullptr) {
        diagnostics.push_back(located_diagnostic(node, "input.remap must be an array of rules"));
        return false;
    }
    seen_sources seen{};
    bool has_double_tap{};
    for (const auto& rule : *array) {
        parse_rule(rule, layout, builder, seen, has_double_tap, diagnostics);
    }
    return has_double_tap;
}

} // namespace inputnext::profiles::detail
