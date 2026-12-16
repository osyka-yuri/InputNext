#pragma once

#include "input/program.hpp"
#include "input_control_names.hpp"
#include "profiles/parser.hpp"

#include <toml++/toml.hpp>

#include <vector>

namespace inputnext::profiles::detail {

[[nodiscard]] bool parse_remap(const toml::node& node,
    const control_layout& layout,
    input::program_builder& builder,
    std::vector<diagnostic>& diagnostics);

} // namespace inputnext::profiles::detail
