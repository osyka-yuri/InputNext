#pragma once

#include "program.hpp"

#include <algorithm>
#include <span>

namespace inputnext::input {

[[nodiscard]] inline bool allows_trigger_threshold(const source input_source,
    const std::span<const route> routes) noexcept {
    return is_trigger_source(input_source) && std::ranges::any_of(routes, [](const route& target) {
        return target.kind == target_kind::button || is_system_target(target.kind);
    });
}

[[nodiscard]] inline bool allows_gesture_targets(const std::span<const route> routes) noexcept {
    return std::ranges::all_of(routes, [](const route& target) {
        return target.kind == target_kind::disabled || is_system_target(target.kind);
    });
}

} // namespace inputnext::input
