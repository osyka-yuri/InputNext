#pragma once

#include "input/gestures/types.hpp"
#include "input_control_names.hpp"
#include "profiles/parser.hpp"

#include <toml++/toml.hpp>

#include <optional>
#include <string_view>
#include <vector>

namespace inputnext::profiles::detail {

[[nodiscard]] std::optional<input::gesture_type> parse_gesture_name(std::string_view name) noexcept;
[[nodiscard]] input::gesture_selector default_gesture_selector(
    input::gesture_type gesture) noexcept;
[[nodiscard]] std::optional<input::gesture_selector> parse_gesture_selector(const toml::node& node,
    const control_layout& layout,
    std::vector<diagnostic>& diagnostics);

} // namespace inputnext::profiles::detail
