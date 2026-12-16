#include "rotation_gap.hpp"

#include "geometry.hpp"
#include "motion.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace inputnext::input {
namespace {

using gesture_detail::add;
using gesture_detail::length;
using gesture_detail::scale;
using gesture_detail::signed_angle;
using gesture_detail::subtract;

// A finger can leave the active area between reports. Require the same outer
// tenth of one axis at both ends, including either edge of a corner.
[[nodiscard]] bool
same_edge(const double before, const double after, const double extent) noexcept {
    return std::max(before, after) < extent * 0.1 || std::min(before, after) >= extent * 0.9;
}

} // namespace

void rotation_gap::begin(const gesture_point anchor, const gesture_point departing) noexcept {
    *this = {};
    center_ = scale(add(anchor, departing), 0.5);
    departing_ = departing;
    previous_ = subtract(anchor, center_);
    radius_ = length(previous_);
    valid_ = radius_ > 0.0;
}

void rotation_gap::observe(const gesture_point anchor) noexcept {
    if (!valid_) {
        return;
    }
    // Freeze the last reliable midpoint. A radial move or a discontinuity
    // in the surviving track cannot corroborate a turn.
    const auto current = subtract(anchor, center_);
    const double step = signed_angle(previous_, current);
    if (std::abs(length(current) - radius_) > radius_ * 0.20 || std::abs(step) > maximum_step) {
        valid_ = false;
        return;
    }
    previous_ = current;
    turn_ += step;
    // The surviving arc can be as short as five degrees. Limit its noise
    // band to about half a degree to keep real reversals visible.
    travel_ += gesture_detail::angular_progress(turn_, 0.01, filtered_turn_);
}

bool rotation_gap::matches(const gesture_point anchor,
    const gesture_point returning,
    const gesture_point surface) noexcept {
    observe(anchor);
    if (!valid_ || (!same_edge(departing_.x, returning.x, surface.x) &&
                       !same_edge(departing_.y, returning.y, surface.y))) {
        return false;
    }

    // Require a measurable, mostly one-way arc and a similar turn at the
    // opposite end of the pair. Allow modest grip changes across the gap.
    constexpr double minimum_arc = std::numbers::pi / 36.0;
    constexpr double maximum_disagreement = std::numbers::pi / 9.0;
    const double span = 2.0 * radius_;
    const double other_turn =
        signed_angle(subtract(departing_, center_), subtract(returning, center_));
    return std::abs(length(subtract(returning, anchor)) - span) <= span * 0.15 &&
           std::abs(turn_) >= minimum_arc && std::abs(turn_) >= travel_ * 0.85 &&
           turn_ * other_turn > 0.0 && std::abs(turn_ - other_turn) <= maximum_disagreement;
}

} // namespace inputnext::input
