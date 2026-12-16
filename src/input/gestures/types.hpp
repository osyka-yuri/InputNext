#pragma once

#include "input/sources.hpp"

#include <cstdint>
#include <optional>

namespace inputnext::input {

enum class gesture_type : std::uint8_t {
    swipe_left,
    swipe_right,
    swipe_up,
    swipe_down,
    swipe_up_left,
    swipe_up_right,
    swipe_down_left,
    swipe_down_right,
    tap,
    double_tap,
    long_press,
    circle_cw,
    circle_ccw,
    pinch_in,
    pinch_out,
    rotate_cw,
    rotate_ccw,
    none,
};

// Normalized coordinates. Adjacent zones share a boundary but never a point.
struct gesture_zone final {
    double left{};
    double top{};
    double right{1.0};
    double bottom{1.0};

    [[nodiscard]] constexpr bool contains(double position_x, double position_y) const noexcept {
        return position_x >= left && position_x < right && position_y >= top && position_y < bottom;
    }

    [[nodiscard]] constexpr bool encloses(const gesture_zone& other) const noexcept {
        return left <= other.left && top <= other.top && right >= other.right &&
               bottom >= other.bottom;
    }

    friend constexpr bool operator==(const gesture_zone&, const gesture_zone&) noexcept = default;
};

struct gesture_selector final {
    gesture_type gesture{gesture_type::none};
    gesture_zone zone{};
    std::uint32_t modifiers{};
    std::uint8_t fingers{1U};
    bool long_swipe{};
    gesture_type then{gesture_type::none};

    [[nodiscard]] constexpr bool requires_click() const noexcept {
        return fingers == 2U || gesture == gesture_type::tap ||
               gesture == gesture_type::double_tap || gesture == gesture_type::long_press;
    }

    friend constexpr bool operator==(const gesture_selector&,
        const gesture_selector&) noexcept = default;
};

struct gesture_motion_settings final {
    // Raw counts. Low-motion contacts in the original calibration ended within 61 counts.
    std::uint32_t minimum_distance{80U};
    std::uint32_t long_distance{400U};
    std::uint32_t maximum_duration_ms{};
    bool exclusive{};

    friend constexpr bool operator==(const gesture_motion_settings&,
        const gesture_motion_settings&) noexcept = default;
};

[[nodiscard]] constexpr bool is_swipe(gesture_type type) noexcept {
    return type <= gesture_type::swipe_down_right;
}

[[nodiscard]] bool valid_swipe_settings(const gesture_motion_settings& settings) noexcept;
[[nodiscard]] bool valid_gesture_selector(const gesture_selector& selector) noexcept;
[[nodiscard]] bool conflicting_gestures(const gesture_selector& left,
    const gesture_selector& right) noexcept;
[[nodiscard]] std::optional<source> legacy_gesture_source(
    const gesture_selector& selector) noexcept;

} // namespace inputnext::input
