#include "motion.hpp"

#include "geometry.hpp"
#include "types.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace inputnext::input {
namespace {

constexpr double cardinal_dominance{2.0};
// cot(22.5 degrees). Use equally sized sectors when a diagonal is mapped.
constexpr double octant_dominance{1.0 + std::numbers::sqrt2};

} // namespace

namespace gesture_detail {

[[nodiscard]] gesture_type cardinal_direction(const gesture_point delta,
    const direction_threshold threshold) noexcept {
    const double magnitude_x = std::abs(delta.x);
    const double magnitude_y = std::abs(delta.y);
    if (magnitude_x >= magnitude_y && magnitude_y <= magnitude_x / threshold.dominance) {
        if (magnitude_x >= threshold.minimum_distance && magnitude_x > 0.0) {
            return delta.x < 0.0 ? gesture_type::swipe_left : gesture_type::swipe_right;
        }
        return gesture_type::none;
    }
    if (magnitude_y >= magnitude_x && magnitude_x <= magnitude_y / threshold.dominance) {
        if (magnitude_y >= threshold.minimum_distance && magnitude_y > 0.0) {
            return delta.y < 0.0 ? gesture_type::swipe_up : gesture_type::swipe_down;
        }
        return gesture_type::none;
    }
    return gesture_type::none;
}

} // namespace gesture_detail

gesture_type swipe_diagonal(const gesture_point delta) noexcept {
    if (delta.y < 0.0) {
        return delta.x < 0.0 ? gesture_type::swipe_up_left : gesture_type::swipe_up_right;
    }
    return delta.x < 0.0 ? gesture_type::swipe_down_left : gesture_type::swipe_down_right;
}

gesture_motion_result classify_swipe(const gesture_point delta,
    const double minimum_distance,
    const swipe_sectors sectors) noexcept {
    if (!gesture_detail::finite(delta) || !gesture_detail::valid_threshold(minimum_distance)) {
        return {};
    }

    const double major = std::max(std::abs(delta.x), std::abs(delta.y));
    const double dominance =
        sectors == swipe_sectors::equal ? octant_dominance : cardinal_dominance;
    const auto axis = gesture_detail::cardinal_direction(delta,
        {.minimum_distance = 0.0, .dominance = dominance});
    if (axis != gesture_type::none) {
        if (major < minimum_distance) {
            return {};
        }
        return {.gesture = axis, .distance = major};
    }

    const double distance = gesture_detail::length(delta);
    if (!std::isfinite(distance) || distance < minimum_distance) {
        return {};
    }
    return {.gesture = swipe_diagonal(delta), .distance = distance};
}

} // namespace inputnext::input
