#pragma once

#include "motion.hpp"
#include "types.hpp"

#include <algorithm>
#include <cmath>

namespace inputnext::input::gesture_detail {

struct direction_threshold final {
    double minimum_distance{};
    double dominance{};
};

[[nodiscard]] gesture_type cardinal_direction(gesture_point delta,
    direction_threshold threshold) noexcept;

[[nodiscard]] inline bool finite(const gesture_point point) noexcept {
    return std::isfinite(point.x) && std::isfinite(point.y);
}

[[nodiscard]] inline gesture_point subtract(const gesture_point left,
    const gesture_point right) noexcept {
    return {.x = left.x - right.x, .y = left.y - right.y};
}

[[nodiscard]] inline gesture_point add(const gesture_point left,
    const gesture_point right) noexcept {
    return {.x = left.x + right.x, .y = left.y + right.y};
}

[[nodiscard]] inline gesture_point scale(const gesture_point point, const double factor) noexcept {
    return {.x = point.x * factor, .y = point.y * factor};
}

[[nodiscard]] inline double length(const gesture_point vector) noexcept {
    return std::hypot(vector.x, vector.y);
}

[[nodiscard]] inline double dot(const gesture_point left, const gesture_point right) noexcept {
    return (left.x * right.x) + (left.y * right.y);
}

[[nodiscard]] inline double signed_angle(const gesture_point from,
    const gesture_point target) noexcept {
    return std::atan2((from.x * target.y) - (from.y * target.x), dot(from, target));
}

// Keep signed rotation exact. Count travel only when the cumulative angle
// leaves the noise band, so small steps in a slow turn still add up.
[[nodiscard]] inline double
angular_progress(const double angle, const double slack, double& filtered) noexcept {
    const double previous = filtered;
    filtered = std::clamp(previous, angle - slack, angle + slack);
    return std::abs(filtered - previous);
}

[[nodiscard]] inline bool valid_threshold(const double minimum_distance) noexcept {
    return std::isfinite(minimum_distance) && minimum_distance > 0.0;
}

} // namespace inputnext::input::gesture_detail
