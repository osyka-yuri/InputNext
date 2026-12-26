#include "input_parser.hpp"

#include "gyro_parser.hpp"
#include "input/gestures/types.hpp"
#include "input/program.hpp"
#include "input_control_names.hpp"
#include "located_diagnostic.hpp"
#include "profiles/parser.hpp"
#include "remap_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace inputnext::profiles::detail {
namespace {

using input::program;
using input::program_builder;

struct touchpad_options final {
    bool enabled{};
    bool tap_drag{};
};

[[nodiscard]] std::optional<std::uint32_t> parse_swipe_integer(const toml::node& node,
    const std::string_view name,
    const std::int64_t minimum,
    const std::int64_t maximum,
    std::vector<diagnostic>& diagnostics) {
    const auto value = node.value_exact<std::int64_t>();
    if (!value.has_value()) {
        diagnostics.push_back(located_diagnostic(node,
            "input.touchpad_swipes." + std::string(name) + " must be a TOML integer"));
        return std::nullopt;
    }
    if (*value < minimum || *value > maximum) {
        diagnostics.push_back(located_diagnostic(node,
            "input.touchpad_swipes." + std::string(name) + " must be in [" +
                std::to_string(minimum) + ", " + std::to_string(maximum) + "]"));
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(*value);
}

[[nodiscard]] bool parse_swipe_setting(const toml::node& node,
    const std::string_view name,
    input::gesture_motion_settings& settings,
    std::vector<diagnostic>& diagnostics) {
    if (name == "minimum_distance") {
        if (const auto value = parse_swipe_integer(node, name, 40, 4096, diagnostics)) {
            settings.minimum_distance = *value;
            return true;
        }
        return false;
    }
    if (name == "long_distance") {
        if (const auto value = parse_swipe_integer(node, name, 41, 8192, diagnostics)) {
            settings.long_distance = *value;
            return true;
        }
        return false;
    }
    if (name == "maximum_duration_ms") {
        if (const auto value = parse_swipe_integer(node, name, 1, 10'000, diagnostics)) {
            settings.maximum_duration_ms = *value;
            return true;
        }
        return false;
    }
    if (name == "exclusive") {
        const auto exclusive = node.value_exact<bool>();
        if (!exclusive.has_value()) {
            diagnostics.push_back(
                located_diagnostic(node, "input.touchpad_swipes.exclusive must be a TOML boolean"));
            return false;
        }
        settings.exclusive = *exclusive;
        return true;
    }

    diagnostics.push_back(located_diagnostic(node,
        "Unknown input.touchpad_swipes field: '" + std::string(name) + "'"));
    return false;
}

[[nodiscard]] std::optional<input::gesture_motion_settings>
parse_swipe_settings(const toml::node& node, std::vector<diagnostic>& diagnostics) {
    constexpr std::string_view section = "input.touchpad_swipes";
    const auto* const table = node.as_table();
    if (table == nullptr) {
        diagnostics.push_back(
            located_diagnostic(node, std::string(section) + " must be a TOML table"));
        return std::nullopt;
    }

    input::gesture_motion_settings settings{};
    bool valid = true;
    for (const auto& [key, value] : *table) {
        if (!parse_swipe_setting(value, key.str(), settings, diagnostics)) {
            valid = false;
        }
    }
    if (valid && !input::valid_swipe_settings(settings)) {
        diagnostics.push_back(located_diagnostic(node,
            "input.touchpad_swipes.long_distance must exceed minimum_distance; increase both "
            "when raising minimum_distance"));
        valid = false;
    }
    return valid ? std::optional{settings} : std::nullopt;
}

[[nodiscard]] std::optional<touchpad_options> parse_touchpad_options(const toml::node& node,
    const std::string_view name,
    std::vector<diagnostic>& diagnostics) {
    const std::string section = "input." + std::string(name);
    const auto* const table = node.as_table();
    if (table == nullptr) {
        diagnostics.push_back(located_diagnostic(node, section + " must be a TOML table"));
        return std::nullopt;
    }
    touchpad_options options{};
    bool has_enabled = false;
    bool valid = true;
    for (const auto& [key, node_value] : *table) {
        const auto field = key.str();
        if (field != "enabled" && (field != "tap_drag" || name != "touchpad_cursor")) {
            diagnostics.push_back(located_diagnostic(node_value,
                "Unknown " + section + " field: '" + std::string(field) + "'"));
            valid = false;
            continue;
        }
        has_enabled |= field == "enabled";
        const auto value = node_value.value_exact<bool>();
        if (!value.has_value()) {
            diagnostics.push_back(located_diagnostic(node_value,
                section + "." + std::string(field) + " must be a TOML boolean"));
            valid = false;
            continue;
        }
        if (field == "enabled") {
            options.enabled = *value;
        } else {
            options.tap_drag = *value;
        }
    }
    if (!has_enabled) {
        diagnostics.push_back(located_diagnostic(node, section + " requires the 'enabled' field"));
        return std::nullopt;
    }
    return valid ? std::optional{options} : std::nullopt;
}

void apply_swipe_settings(const toml::node* node,
    program_builder& builder,
    std::vector<diagnostic>& diagnostics) {
    if (node == nullptr) {
        return;
    }
    if (const auto settings = parse_swipe_settings(*node, diagnostics)) {
        builder.set_swipe_settings(*settings);
    }
}

[[nodiscard]] const control_layout* parse_layout(const toml::node& node,
    std::vector<diagnostic>& diagnostics) {
    const auto name = node.value_exact<std::string>();
    if (!name.has_value()) {
        diagnostics.push_back(located_diagnostic(node, "input.layout must be a TOML string"));
        return nullptr;
    }
    const auto* const layout = find_layout(*name);
    if (layout == nullptr) {
        diagnostics.push_back(located_diagnostic(node, "Unknown input layout: '" + *name + "'"));
    }
    return layout;
}

struct input_fields final {
    const control_layout* layout{&universal_layout};
    const toml::node* remap{};
    const toml::node* touchpad_cursor{};
    const toml::node* touchpad_scroll{};
    const toml::node* touchpad_swipes{};
    const toml::node* gyro{};
};

[[nodiscard]] input_fields read_input_fields(const toml::table& table,
    std::vector<diagnostic>& diagnostics) {
    input_fields fields{};
    for (const auto& [key, value] : table) {
        const std::string_view name = key.str();
        if (name == "layout") {
            fields.layout = parse_layout(value, diagnostics);
        } else if (name == "remap") {
            fields.remap = &value;
        } else if (name == "touchpad_cursor") {
            fields.touchpad_cursor = &value;
        } else if (name == "touchpad_scroll") {
            fields.touchpad_scroll = &value;
        } else if (name == "touchpad_swipes") {
            fields.touchpad_swipes = &value;
        } else if (name == "gyro") {
            fields.gyro = &value;
        } else {
            diagnostics.push_back(
                located_diagnostic(value, "Unknown input field: '" + std::string(name) + "'"));
        }
    }
    return fields;
}

} // namespace

program parse_input(const toml::node& source_node, std::vector<diagnostic>& diagnostics) {
    const std::size_t initial_diagnostics = diagnostics.size();
    const auto* table = source_node.as_table();
    if (table == nullptr) {
        diagnostics.push_back(located_diagnostic(source_node, "input must be a TOML table"));
        return program::defaults();
    }

    const auto fields = read_input_fields(*table, diagnostics);

    program_builder builder{program::defaults()};
    bool tap_drag{};
    bool has_double_tap{};
    if (fields.touchpad_cursor != nullptr) {
        const auto options =
            parse_touchpad_options(*fields.touchpad_cursor, "touchpad_cursor", diagnostics);
        if (options.has_value()) {
            builder.set_touchpad_cursor_enabled(options->enabled);
            builder.set_tap_drag_enabled(options->tap_drag);
            tap_drag = options->tap_drag;
        }
    }
    if (fields.touchpad_scroll != nullptr) {
        const auto options =
            parse_touchpad_options(*fields.touchpad_scroll, "touchpad_scroll", diagnostics);
        if (options.has_value()) {
            builder.set_touchpad_scroll_enabled(options->enabled);
        }
    }
    apply_swipe_settings(fields.touchpad_swipes, builder, diagnostics);
    if (fields.gyro != nullptr && fields.layout != nullptr) {
        if (const auto settings = parse_gyro_settings(*fields.gyro, *fields.layout, diagnostics)) {
            builder.set_gyro(*settings);
        }
    }
    if (fields.remap != nullptr && fields.layout != nullptr) {
        has_double_tap = parse_remap(*fields.remap, *fields.layout, builder, diagnostics);
    }

    const auto compiled = builder.build();
    if (!compiled.has_value() && diagnostics.size() == initial_diagnostics) {
        if (tap_drag && has_double_tap) {
            diagnostics.push_back(located_diagnostic(*fields.touchpad_cursor,
                "tap_drag cannot be combined with a double_tap gesture remap"));
        } else if (tap_drag && fields.touchpad_cursor != nullptr) {
            diagnostics.push_back(located_diagnostic(*fields.touchpad_cursor,
                "tap_drag requires an enabled cursor and a tap mapped to the left mouse button"));
        } else {
            diagnostics.push_back(located_diagnostic(source_node, "Invalid input remap program"));
        }
    }
    if (diagnostics.size() != initial_diagnostics || !compiled.has_value()) {
        return program::defaults();
    }
    return *compiled;
}

} // namespace inputnext::profiles::detail
