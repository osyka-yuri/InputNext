#include "gesture_parser.hpp"

#include "input/gestures/types.hpp"
#include "input/sources.hpp"
#include "input_control_names.hpp"
#include "located_diagnostic.hpp"
#include "profiles/parser.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace inputnext::profiles::detail {
using input::gesture_type;
using input::gesture_zone;

std::optional<gesture_type> parse_gesture_name(const std::string_view name) noexcept {
    if (name == "swipe_left") {
        return gesture_type::swipe_left;
    }
    if (name == "swipe_right") {
        return gesture_type::swipe_right;
    }
    if (name == "swipe_up") {
        return gesture_type::swipe_up;
    }
    if (name == "swipe_down") {
        return gesture_type::swipe_down;
    }
    if (name == "swipe_up_left") {
        return gesture_type::swipe_up_left;
    }
    if (name == "swipe_up_right") {
        return gesture_type::swipe_up_right;
    }
    if (name == "swipe_down_left") {
        return gesture_type::swipe_down_left;
    }
    if (name == "swipe_down_right") {
        return gesture_type::swipe_down_right;
    }
    if (name == "tap") {
        return gesture_type::tap;
    }
    if (name == "double_tap") {
        return gesture_type::double_tap;
    }
    if (name == "long_press") {
        return gesture_type::long_press;
    }
    if (name == "circle_cw") {
        return gesture_type::circle_cw;
    }
    if (name == "circle_ccw") {
        return gesture_type::circle_ccw;
    }
    if (name == "pinch_in") {
        return gesture_type::pinch_in;
    }
    if (name == "pinch_out") {
        return gesture_type::pinch_out;
    }
    if (name == "rotate_cw") {
        return gesture_type::rotate_cw;
    }
    if (name == "rotate_ccw") {
        return gesture_type::rotate_ccw;
    }
    return std::nullopt;
}

input::gesture_selector default_gesture_selector(const gesture_type gesture) noexcept {
    input::gesture_selector selector{};
    selector.gesture = gesture;
    return gesture == gesture_type::pinch_in || gesture == gesture_type::pinch_out ||
                   gesture == gesture_type::rotate_cw || gesture == gesture_type::rotate_ccw
               ? input::gesture_selector{.gesture = gesture, .fingers = 2U}
               : selector;
}

namespace {

[[nodiscard]] std::optional<double> parse_coordinate(const toml::node& node,
    std::vector<diagnostic>& diagnostics) {
    double value{};
    if (const auto integer = node.value_exact<std::int64_t>()) {
        value = static_cast<double>(*integer);
    } else if (const auto floating = node.value_exact<double>()) {
        value = *floating;
    } else {
        diagnostics.push_back(
            located_diagnostic(node, "Gesture zone coordinates must be TOML numbers in [0, 1]"));
        return std::nullopt;
    }
    if (!std::isfinite(value) || value < 0.0 || value > 1.0) {
        diagnostics.push_back(
            located_diagnostic(node, "Gesture zone coordinates must be finite and in [0, 1]"));
        return std::nullopt;
    }
    return value;
}

[[nodiscard]] std::optional<gesture_zone> parse_named_zone(const std::string_view name) noexcept {
    constexpr double half = 0.5;
    constexpr double edge = 0.125;
    constexpr double center_start = 0.25;
    constexpr double center_end = 0.75;
    if (name == "left") {
        return gesture_zone{.left = 0.0, .top = 0.0, .right = half, .bottom = 1.0};
    }
    if (name == "right") {
        return gesture_zone{.left = half, .top = 0.0, .right = 1.0, .bottom = 1.0};
    }
    if (name == "top") {
        return gesture_zone{.left = 0.0, .top = 0.0, .right = 1.0, .bottom = half};
    }
    if (name == "bottom") {
        return gesture_zone{.left = 0.0, .top = half, .right = 1.0, .bottom = 1.0};
    }
    if (name == "top_left") {
        return gesture_zone{.left = 0.0, .top = 0.0, .right = half, .bottom = half};
    }
    if (name == "top_right") {
        return gesture_zone{.left = half, .top = 0.0, .right = 1.0, .bottom = half};
    }
    if (name == "bottom_left") {
        return gesture_zone{.left = 0.0, .top = half, .right = half, .bottom = 1.0};
    }
    if (name == "bottom_right") {
        return gesture_zone{.left = half, .top = half, .right = 1.0, .bottom = 1.0};
    }
    if (name == "center") {
        return gesture_zone{.left = center_start,
            .top = center_start,
            .right = center_end,
            .bottom = center_end};
    }
    if (name == "edge_left") {
        return gesture_zone{.left = 0.0, .top = 0.0, .right = edge, .bottom = 1.0};
    }
    if (name == "edge_right") {
        return gesture_zone{.left = 1.0 - edge, .top = 0.0, .right = 1.0, .bottom = 1.0};
    }
    if (name == "edge_top") {
        return gesture_zone{.left = 0.0, .top = 0.0, .right = 1.0, .bottom = edge};
    }
    if (name == "edge_bottom") {
        return gesture_zone{.left = 0.0, .top = 1.0 - edge, .right = 1.0, .bottom = 1.0};
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<gesture_zone> parse_zone(const toml::node& node,
    std::vector<diagnostic>& diagnostics) {
    if (const auto name = node.value_exact<std::string>(); name.has_value()) {
        if (const auto zone = parse_named_zone(*name); zone.has_value()) {
            return zone;
        }
        diagnostics.push_back(located_diagnostic(node, "Unknown gesture zone: '" + *name + "'"));
        return std::nullopt;
    }

    const auto* const array = node.as_array();
    if (array == nullptr || array->size() != 4U) {
        diagnostics.push_back(located_diagnostic(node,
            "Gesture zone must be a built-in name or [left, top, right, bottom]"));
        return std::nullopt;
    }

    std::array<double, 4U> coordinates{};
    bool valid = true;
    std::size_t index{};
    for (const auto& coordinate_node : *array) {
        const auto coordinate = parse_coordinate(coordinate_node, diagnostics);
        if (coordinate.has_value()) {
            coordinates[index] = *coordinate;
        } else {
            valid = false;
        }
        ++index;
    }
    if (!valid) {
        return std::nullopt;
    }
    if (coordinates[0] >= coordinates[2] || coordinates[1] >= coordinates[3]) {
        diagnostics.push_back(
            located_diagnostic(node, "Gesture zone must have left < right and top < bottom"));
        return std::nullopt;
    }
    return gesture_zone{.left = coordinates[0],
        .top = coordinates[1],
        .right = coordinates[2],
        .bottom = coordinates[3]};
}

[[nodiscard]] bool parse_modifiers(const toml::node& node,
    const control_layout& layout,
    std::uint32_t& modifiers,
    std::vector<diagnostic>& diagnostics) {
    const auto* const array = node.as_array();
    if (array == nullptr) {
        diagnostics.push_back(located_diagnostic(node, "Gesture modifiers must be an array"));
        return false;
    }

    bool valid = true;
    for (const auto& modifier_node : *array) {
        const auto name = modifier_node.value_exact<std::string>();
        if (!name.has_value()) {
            diagnostics.push_back(located_diagnostic(modifier_node,
                "Gesture modifiers must be ordinary physical control names"));
            valid = false;
            continue;
        }
        const auto control = resolve_control(*name, layout);
        if (!control.has_value() || *control >= input::source::left_trigger) {
            diagnostics.push_back(located_diagnostic(modifier_node,
                "Unknown or non-button gesture modifier: '" + *name + "'"));
            valid = false;
            continue;
        }
        const auto bit = std::uint32_t{1U} << static_cast<std::uint32_t>(*control);
        if ((modifiers & bit) != 0U) {
            diagnostics.push_back(located_diagnostic(modifier_node,
                "Duplicate gesture modifier after name resolution: '" + *name + "'"));
            valid = false;
            continue;
        }
        modifiers |= bit;
    }
    return valid;
}

struct selector_fields final {
    const toml::node* gesture{};
    const toml::node* zone{};
    const toml::node* fingers{};
    const toml::node* modifiers{};
    const toml::node* long_swipe{};
    const toml::node* then{};
};

[[nodiscard]] std::optional<selector_fields> read_selector_fields(const toml::table& table,
    std::vector<diagnostic>& diagnostics) {
    selector_fields fields{};
    bool valid = true;
    for (const auto& [key, value] : table) {
        const std::string_view name = key.str();
        if (name == "gesture") {
            fields.gesture = &value;
        } else if (name == "zone") {
            fields.zone = &value;
        } else if (name == "fingers") {
            fields.fingers = &value;
        } else if (name == "modifiers") {
            fields.modifiers = &value;
        } else if (name == "long") {
            fields.long_swipe = &value;
        } else if (name == "then") {
            fields.then = &value;
        } else {
            diagnostics.push_back(located_diagnostic(value,
                "Unknown gesture selector field: '" + std::string(name) + "'"));
            valid = false;
        }
    }
    return valid ? std::optional{fields} : std::nullopt;
}

[[nodiscard]] bool parse_fingers(const toml::node* node,
    input::gesture_selector& selector,
    std::vector<diagnostic>& diagnostics) {
    if (node == nullptr) {
        return true;
    }
    const auto fingers = node->value_exact<std::int64_t>();
    if (!fingers.has_value()) {
        diagnostics.push_back(located_diagnostic(*node, "Gesture fingers must be an integer"));
        return false;
    }
    if (*fingers < 1 || *fingers > 2) {
        diagnostics.push_back(located_diagnostic(*node, "Gesture fingers must be 1 or 2"));
        return false;
    }
    selector.fingers = static_cast<std::uint8_t>(*fingers);
    return true;
}

[[nodiscard]] bool parse_long(const toml::node* node,
    input::gesture_selector& selector,
    std::vector<diagnostic>& diagnostics) {
    if (node == nullptr) {
        return true;
    }
    const auto value = node->value_exact<bool>();
    if (!value.has_value()) {
        diagnostics.push_back(located_diagnostic(*node, "Gesture 'long' must be a boolean"));
        return false;
    }
    selector.long_swipe = *value;
    return true;
}

[[nodiscard]] bool parse_then(const toml::node* node,
    input::gesture_selector& selector,
    std::vector<diagnostic>& diagnostics) {
    if (node == nullptr) {
        return true;
    }
    const auto name = node->value_exact<std::string>();
    if (!name.has_value()) {
        diagnostics.push_back(located_diagnostic(*node, "Gesture 'then' must be a string"));
        return false;
    }
    const auto gesture = parse_gesture_name(*name);
    if (!gesture.has_value()) {
        diagnostics.push_back(
            located_diagnostic(*node, "Unknown follow-up touch gesture: '" + *name + "'"));
        return false;
    }
    selector.then = *gesture;
    return true;
}

[[nodiscard]] bool parse_selector_options(const selector_fields& fields,
    const control_layout& layout,
    input::gesture_selector& selector,
    std::vector<diagnostic>& diagnostics) {
    bool valid = parse_fingers(fields.fingers, selector, diagnostics);
    valid &= parse_long(fields.long_swipe, selector, diagnostics);
    valid &= parse_then(fields.then, selector, diagnostics);
    if (fields.zone != nullptr) {
        if (const auto zone = parse_zone(*fields.zone, diagnostics)) {
            selector.zone = *zone;
        } else {
            valid = false;
        }
    }
    if (fields.modifiers != nullptr) {
        valid &= parse_modifiers(*fields.modifiers, layout, selector.modifiers, diagnostics);
    }
    return valid;
}

} // namespace

std::optional<input::gesture_selector> parse_gesture_selector(const toml::node& node,
    const control_layout& layout,
    std::vector<diagnostic>& diagnostics) {
    const auto* const table = node.as_table();
    if (table == nullptr) {
        diagnostics.push_back(located_diagnostic(node, "Gesture selector must be a TOML table"));
        return std::nullopt;
    }
    const auto fields = read_selector_fields(*table, diagnostics);
    if (!fields.has_value()) {
        return std::nullopt;
    }
    if (fields->gesture == nullptr) {
        diagnostics.push_back(located_diagnostic(node, "Gesture selector requires 'gesture'"));
        return std::nullopt;
    }
    const auto gesture_name = fields->gesture->value_exact<std::string>();
    if (!gesture_name.has_value()) {
        diagnostics.push_back(
            located_diagnostic(*fields->gesture, "Gesture name must be a string"));
        return std::nullopt;
    }
    const auto gesture = parse_gesture_name(*gesture_name);
    if (!gesture.has_value()) {
        diagnostics.push_back(
            located_diagnostic(*fields->gesture, "Unknown touch gesture: '" + *gesture_name + "'"));
        return std::nullopt;
    }

    auto selector = default_gesture_selector(*gesture);
    if (!parse_selector_options(*fields, layout, selector, diagnostics)) {
        return std::nullopt;
    }
    if (!input::valid_gesture_selector(selector)) {
        diagnostics.push_back(located_diagnostic(node,
            "Invalid gesture selector combination: check gesture, fingers, long, and then"));
        return std::nullopt;
    }
    return selector;
}

} // namespace inputnext::profiles::detail
