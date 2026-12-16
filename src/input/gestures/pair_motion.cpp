#include "motion.hpp"

#include "geometry.hpp"
#include "rotation_gap.hpp"
#include "types.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace inputnext::input {
namespace {

using gesture_detail::add;
using gesture_detail::dot;
using gesture_detail::finite;
using gesture_detail::length;
using gesture_detail::scale;
using gesture_detail::signed_angle;
using gesture_detail::subtract;
using gesture_detail::valid_threshold;

constexpr double rotation_minimum_angle{0.5};
// A near half-turn in one update has no reliable direction. Still allow sparse
// quarter-turns, and measure total rotation independently of the sample limit.
constexpr double rotation_maximum_sample_angle{0.75 * std::numbers::pi};
// Allow one revolution with overshoot and about 10% of travel in reverse.
constexpr double rotation_maximum_turn{2.5 * std::numbers::pi};
constexpr double rotation_consistency{0.82};
// The midpoint must travel less than half the arc of one finger. The floor
// allows hand jitter on short strokes, subject to both fingers participating.
constexpr double rotation_translation_fraction{0.45};
constexpr double pinch_translation_fraction{0.35};
constexpr double translation_noise_floor{0.5};

[[nodiscard]] gesture_motion_result make_result(const gesture_type type,
    const double distance) noexcept {
    return {.gesture = type, .then = gesture_type::none, .distance = distance};
}

} // namespace

void gesture_pair_motion::begin(const gesture_point first, const gesture_point second) noexcept {
    *this = {};
    start_a_ = last_a_ = first;
    start_b_ = last_b_ = second;
    previous_pair_ = subtract(second, first);
    initial_separation_ = length(previous_pair_);
    filtered_separation_ = initial_separation_;
    start_midpoint_ = scale(add(first, second), 0.5);
    valid_ =
        finite(start_midpoint_) && std::isfinite(initial_separation_) && initial_separation_ > 0.0;
    rotation_valid_ = valid_;
}

void gesture_pair_motion::update(const gesture_point first,
    const gesture_point second,
    const sample kind) noexcept {
    if (!valid_) {
        return;
    }
    if (kind == sample::rejoined) {
        // Even a failed recovery must never fall through to pinch or swipe.
        if (rejoined_ || !observed_step_ || !rotation_valid_) {
            valid_ = false;
            return;
        }
        rejoined_ = true;
        observed_step_ = false;
    }
    const auto midpoint = scale(add(first, second), 0.5);
    const auto translation = length(subtract(midpoint, start_midpoint_));
    const auto current = subtract(second, first);
    const double separation = length(current);
    if (!std::isfinite(translation) || !std::isfinite(separation)) {
        valid_ = false;
        return;
    }
    last_a_ = first;
    last_b_ = second;
    // Returning to the original midpoint or span must not hide an earlier excursion.
    maximum_translation_ = std::max(maximum_translation_, translation);
    maximum_separation_change_ =
        std::max(maximum_separation_change_, std::abs(separation - initial_separation_));
    const auto movement_a = subtract(first, start_a_);
    const auto movement_b = subtract(second, start_b_);

    // A full turn can restore the original vector exactly at lift. Even on a
    // long swipe, the fingers must stay on their original sides of the pair.
    const auto relative = subtract(movement_a, movement_b);
    maximum_relative_excursion_squared_ =
        std::max(maximum_relative_excursion_squared_, dot(relative, relative));
    const double order = dot(subtract(start_b_, start_a_), current);
    reversed_order_ = reversed_order_ || order <= 0.0;
    // A pinch may end at zero separation. Reject a crossing even if the
    // fingers later return to their original sides. Allow a few counts of
    // jitter at contact, capped relative to the starting span for close pairs.
    const double tolerance = std::min(3.0, initial_separation_ * 0.02);
    pinch_ambiguous_ = pinch_ambiguous_ || order < -tolerance * initial_separation_;
    shared_excursion_squared_ = std::max(shared_excursion_squared_,
        std::min(dot(movement_a, movement_a), dot(movement_b, movement_b)));
    update_rotation(current, separation, kind);
}

void gesture_pair_motion::update_rotation(const gesture_point current,
    const double separation,
    const sample kind) noexcept {
    if (!rotation_valid_ || separation < initial_separation_ * 0.25 || separation == 0.0) {
        // Once the fingers nearly coincide, angle and direction are no longer reliable.
        rotation_valid_ = false;
        return;
    }
    const double previous_span = length(previous_pair_);
    const auto previous = scale(previous_pair_, 1.0 / previous_span);
    const auto next = scale(current, 1.0 / separation);
    const double turn = signed_angle(previous, next);
    previous_pair_ = current;
    if (!std::isfinite(turn) || std::abs(turn) >= rotation_maximum_sample_angle) {
        rotation_valid_ = false;
        // The signed angle no longer accounts for the observed movement.
        pinch_ambiguous_ = true;
        return;
    }
    signed_turn_ += turn;
    if (kind == sample::rejoined) {
        gap_turn_ = turn;
    } else {
        observed_step_ = true;
        largest_step_ = std::max(largest_step_, std::abs(turn));
    }

    // Integrate every signed step for direction, including very slow turns.
    // Only angular progress outside the jitter band may offset radial motion.
    // Alternating sensor noise during a separate pinch contributes no arc.
    constexpr double angular_slack = 0.035; // roughly two degrees
    const double progress =
        gesture_detail::angular_progress(signed_turn_, angular_slack, filtered_turn_);
    angular_travel_ += progress;
    const double arc = initial_separation_ * progress;
    unmatched_span_ += separation - previous_span;
    unmatched_span_ -= std::clamp(unmatched_span_, -arc, arc);
    maximum_unmatched_span_ = std::max(maximum_unmatched_span_, std::abs(unmatched_span_));
    // A steady change in grip is different from repeatedly pinching in and out.
    // Filter sensor jitter for total travel only, never for the peak excursion.
    const double span_slack = initial_separation_ * 0.02;
    const double filtered_span =
        std::clamp(filtered_separation_, separation - span_slack, separation + span_slack);
    separation_travel_ += std::abs(filtered_span - filtered_separation_);
    filtered_separation_ = filtered_span;
}

bool gesture_pair_motion::recovered_rotation_allowed() const noexcept {
    // The gap may cover a sizable arc, but the observed pairs on their own
    // must already turn enough. Each end must also rotate about the original
    // midpoint. This rules out a single-finger pivot and a translating grip.
    const double angle = std::abs(signed_turn_);
    const double observed = signed_turn_ - gap_turn_;
    constexpr double maximum_gap_angle = std::numbers::pi / 4.0;
    constexpr double minimum_total_angle = std::numbers::pi / 4.0;
    if (!observed_step_ || largest_step_ > rotation_gap::maximum_step ||
        std::abs(gap_turn_) > maximum_gap_angle || observed * gap_turn_ <= 0.0 ||
        std::abs(observed) < rotation_minimum_angle || angle < minimum_total_angle ||
        angle > 2.0 * std::numbers::pi / 3.0 || angle < angular_travel_ * 0.85) {
        return false;
    }

    // A wide grip can narrow as the fingers move away from the edges. Limit
    // both the peak and the total radial travel. A pronounced squeeze that
    // subsequently unwinds is still ambiguous even if the final span looks right.
    const double tolerance = initial_separation_ * 0.18;
    const double net_change = std::abs(length(previous_pair_) - initial_separation_);
    if (maximum_unmatched_span_ > tolerance ||
        maximum_separation_change_ > initial_separation_ * 0.30 ||
        separation_travel_ > initial_separation_ * angle * 0.6 ||
        (maximum_separation_change_ > tolerance &&
            net_change < maximum_separation_change_ * 2.0 / 3.0)) {
        return false;
    }

    const auto participates = [&](const gesture_point start, const gesture_point end) {
        const double arc =
            signed_angle(subtract(start, start_midpoint_), subtract(end, start_midpoint_));
        return arc * signed_turn_ > 0.0 && std::abs(arc) >= angle * 0.5;
    };
    return participates(start_a_, last_a_) && participates(start_b_, last_b_);
}

bool gesture_pair_motion::rotation_spacing_allowed(const double tolerance) const noexcept {
    if (maximum_separation_change_ <= tolerance) {
        return true;
    }
    // A wide grip naturally narrows during a turn on a shallow pad. Require
    // multiple observations of the turn and more than twice as much angular
    // travel as radial travel. A distinct pinch or a large excursion that
    // returns to the starting span still disqualifies the gesture.
    const double angle = std::abs(signed_turn_);
    const double net_change = std::abs(length(previous_pair_) - initial_separation_);
    return largest_step_ <= angle * 0.5 && maximum_unmatched_span_ <= tolerance &&
           maximum_separation_change_ <= initial_separation_ * std::min(0.55, angle * 0.45) &&
           net_change >= std::max(maximum_separation_change_, separation_travel_) * 0.8;
}

gesture_point gesture_pair_motion::midpoint_delta() const noexcept {
    return scale(add(subtract(last_a_, start_a_), subtract(last_b_, start_b_)), 0.5);
}

gesture_motion_result gesture_pair_motion::pinch(const double minimum_distance,
    const pair_gesture_options options) const noexcept {
    const double final_separation = length(subtract(last_b_, last_a_));
    const double change = final_separation - initial_separation_;
    const double amount = std::abs(change);
    const bool closing = change < 0.0;
    if (pinch_ambiguous_ || amount < minimum_distance ||
        (closing ? !options.pinch_in : !options.pinch_out)) {
        return {};
    }
    // A collapse followed by a spread in the same contact is ambiguous.
    // Only a closing pinch can legitimately finish with coincident fingers.
    if (!closing && !rotation_valid_) {
        return {};
    }

    // A turn can also project both endpoints toward each other. Require
    // radial motion to dominate the combined arcs unless the twist is small.
    const double translation_limit =
        std::max(minimum_distance * translation_noise_floor, amount * pinch_translation_fraction);
    const double angle = std::abs(signed_turn_);
    if (maximum_translation_ > translation_limit ||
        (angle >= rotation_minimum_angle && amount < initial_separation_ * angle)) {
        return {};
    }
    const auto direction =
        scale(subtract(start_b_, start_a_), (closing ? 1.0 : -1.0) / initial_separation_);
    const double first = dot(subtract(last_a_, start_a_), direction);
    const double second = dot(subtract(start_b_, last_b_), direction);
    const double per_finger_minimum = minimum_distance * 0.12;
    if (first >= per_finger_minimum && second >= per_finger_minimum &&
        first + second >= amount * 0.65) {
        return make_result(closing ? gesture_type::pinch_in : gesture_type::pinch_out, amount);
    }
    return {};
}

gesture_motion_result gesture_pair_motion::rotation(const double minimum_distance,
    const pair_gesture_options options) const noexcept {
    const double rotation_path = initial_separation_ * 0.5 * std::abs(signed_turn_);
    const double rotation_scale_tolerance =
        std::max(minimum_distance * 0.25, initial_separation_ * 0.18);
    // Compare translation with true rotational arc, not total finger travel (which
    // includes the translation itself). A small noise floor permits natural drift.
    const double rotation_translation_limit = std::max(minimum_distance * translation_noise_floor,
        std::min(rotation_path, initial_separation_) * rotation_translation_fraction);
    // Require both fingers to move, even for a small pivot inside the drift floor.
    // Use peak excursion because a complete turn can end exactly where it started.
    const double participation = std::min(rotation_path, initial_separation_) * 0.25;
    if (rotation_valid_ && std::abs(signed_turn_) >= rotation_minimum_angle &&
        shared_excursion_squared_ >= participation * participation &&
        std::abs(signed_turn_) <= rotation_maximum_turn &&
        std::abs(signed_turn_) >= angular_travel_ * rotation_consistency &&
        (rejoined_ ? recovered_rotation_allowed()
                   : rotation_spacing_allowed(rotation_scale_tolerance)) &&
        rotation_path >= minimum_distance * 0.3 && std::isfinite(rotation_path) &&
        maximum_translation_ <= rotation_translation_limit) {
        if (signed_turn_ > 0.0 && options.rotate_cw) {
            return make_result(gesture_type::rotate_cw, rotation_path);
        }
        if (signed_turn_ < 0.0 && options.rotate_ccw) {
            return make_result(gesture_type::rotate_ccw, rotation_path);
        }
    }
    return {};
}

gesture_motion_result gesture_pair_motion::parallel_swipe(const double minimum_distance,
    const swipe_sectors sectors) const noexcept {
    const auto average = midpoint_delta();
    const double distance = length(average);
    const double relative_limit = distance * 0.45;
    if (reversed_order_ || !std::isfinite(distance) ||
        maximum_relative_excursion_squared_ > relative_limit * relative_limit) {
        return {};
    }
    const auto first = subtract(last_a_, start_a_);
    const auto second = subtract(last_b_, start_b_);
    const double first_distance = length(first);
    const double second_distance = length(second);
    const double shorter = std::min(first_distance, second_distance);
    const double longer = std::max(first_distance, second_distance);
    if (shorter >= minimum_distance * 0.65 && shorter >= longer * 0.55 &&
        dot(first, second) >= first_distance * second_distance * 0.82) {
        return classify_swipe(average, minimum_distance, sectors);
    }
    return {};
}

gesture_motion_result gesture_pair_motion::finish(const double minimum_distance,
    const pair_gesture_options options,
    const swipe_sectors sectors) const noexcept {
    if (!valid_ || !valid_threshold(minimum_distance) ||
        initial_separation_ < minimum_distance * 0.15) {
        return {};
    }

    if (rejoined_) {
        return rotation(minimum_distance, options);
    }
    if (options.pinch_in || options.pinch_out) {
        const auto result = pinch(minimum_distance, options);
        if (result.gesture != gesture_type::none) {
            return result;
        }
    }
    if (options.rotate_cw || options.rotate_ccw) {
        const auto result = rotation(minimum_distance, options);
        if (result.gesture != gesture_type::none) {
            return result;
        }
    }
    return options.swipe ? parallel_swipe(minimum_distance, sectors) : gesture_motion_result{};
}

} // namespace inputnext::input
