#pragma once

#include "input/gyro_settings.hpp"
#include "input_control_names.hpp"

#include "profiles/parser.hpp"

#include <toml++/toml.hpp>

#include <optional>
#include <vector>

namespace inputnext::profiles::detail {

[[nodiscard]] std::optional<input::gyro_settings> parse_gyro_settings(const toml::node& node,
    const control_layout& layout,
    std::vector<diagnostic>& diagnostics);

} // namespace inputnext::profiles::detail
