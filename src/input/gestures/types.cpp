#include "types.hpp"

#include "input/program_internal.hpp"
#include "input/sources.hpp"

#include <bit>
#include <optional>

namespace inputnext::input {

bool valid_swipe_settings(const gesture_motion_settings& settings) noexcept {
    return settings.minimum_distance >= 40U && settings.minimum_distance <= 4096U &&
           settings.long_distance > settings.minimum_distance && settings.long_distance <= 8192U &&
           settings.maximum_duration_ms <= 10'000U;
}

bool valid_gesture_selector(const gesture_selector& selector) noexcept {
    const auto& zone = selector.zone;
    const bool valid_zone = 0.0 <= zone.left && zone.left < zone.right && zone.right <= 1.0 &&
                            0.0 <= zone.top && zone.top < zone.bottom && zone.bottom <= 1.0;
    if (!valid_zone || (selector.modifiers & ~program_detail::ordinary_source_mask) != 0U ||
        (selector.fingers != 1U && selector.fingers != 2U) ||
        selector.gesture >= gesture_type::none) {
        return false;
    }
    const auto type = selector.gesture;
    if (selector.then != gesture_type::none) {
        return selector.fingers == 1U && !selector.long_swipe && type <= gesture_type::swipe_down &&
               selector.then <= gesture_type::swipe_down &&
               ((type <= gesture_type::swipe_right) !=
                   (selector.then <= gesture_type::swipe_right));
    }
    if (is_swipe(type)) {
        return true;
    }
    if (selector.long_swipe) {
        return false;
    }
    return type == gesture_type::tap ||
           selector.fingers == (type >= gesture_type::pinch_in ? 2U : 1U);
}

bool conflicting_gestures(const gesture_selector& left, const gesture_selector& right) noexcept {
    if (left.gesture != right.gesture || left.then != right.then || left.fingers != right.fingers ||
        left.long_swipe != right.long_swipe ||
        std::popcount(left.modifiers) != std::popcount(right.modifiers)) {
        return false;
    }
    const auto& first = left.zone;
    const auto& second = right.zone;
    if (first.right <= second.left || second.right <= first.left || first.bottom <= second.top ||
        second.bottom <= first.top) {
        return false;
    }
    // A strictly nested zone wins. Equal-sized modifier sets break ties in profile order.
    if (first == second) {
        return left.modifiers == right.modifiers;
    }
    return !first.encloses(second) && !second.encloses(first);
}

std::optional<source> legacy_gesture_source(const gesture_selector& selector) noexcept {
    if (selector.zone != gesture_zone{} || selector.modifiers != 0U || selector.long_swipe ||
        selector.then != gesture_type::none) {
        return std::nullopt;
    }
    if (selector.gesture == gesture_type::tap) {
        return selector.fingers == 2U ? source::two_finger_tap : source::tap;
    }
    if (selector.fingers != 1U) {
        return std::nullopt;
    }
    switch (selector.gesture) {
    case gesture_type::swipe_left:
        return source::swipe_left;
    case gesture_type::swipe_right:
        return source::swipe_right;
    case gesture_type::swipe_up:
        return source::swipe_up;
    case gesture_type::swipe_down:
        return source::swipe_down;
    default:
        return std::nullopt;
    }
}

} // namespace inputnext::input
