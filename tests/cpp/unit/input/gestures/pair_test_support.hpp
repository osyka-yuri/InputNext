#pragma once

#include "input/gestures/motion.hpp"

#include <array>
#include <cmath>

namespace inputnext::input::gesture_test {

struct pair_sample final {
    gesture_point a{};
    gesture_point b{};
};

inline constexpr pair_gesture_options all_pair_gestures{
    .pinch_in = true,
    .pinch_out = true,
    .rotate_cw = true,
    .rotate_ccw = true,
    .swipe = true,
};

[[nodiscard]] inline pair_sample pair_at(const double separation,
    const gesture_point midpoint,
    const double angle,
    const std::array<double, 2U> jitter = {}) {
    const double half_span = separation * 0.5;
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    return {.a = {.x = midpoint.x - (half_span * cosine) - (jitter[0U] * sine),
                .y = midpoint.y - (half_span * sine) + (jitter[0U] * cosine)},
        .b = {.x = midpoint.x + (half_span * cosine) - (jitter[1U] * sine),
            .y = midpoint.y + (half_span * sine) + (jitter[1U] * cosine)}};
}

} // namespace inputnext::input::gesture_test
