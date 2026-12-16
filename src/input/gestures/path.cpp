#include "motion.hpp"

#include "geometry.hpp"
#include "types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <span>

namespace inputnext::input {
namespace {

using gesture_detail::add;
using gesture_detail::cardinal_direction;
using gesture_detail::direction_threshold;
using gesture_detail::dot;
using gesture_detail::finite;
using gesture_detail::length;
using gesture_detail::scale;
using gesture_detail::subtract;
using gesture_detail::valid_threshold;

constexpr double l_leg_dominance{4.0};
// Look for the first return to the start within a tenth of a revolution.
// The finger may continue along the curve for up to another 135 degrees.
constexpr double circle_minimum_turn{1.8 * std::numbers::pi};
constexpr double circle_return_limit{2.2 * std::numbers::pi};
constexpr double circle_maximum_turn{2.75 * std::numbers::pi};

using path_samples = std::span<const gesture_vertex>;

[[nodiscard]] double point_segment_distance(const gesture_point point,
    const gesture_point start,
    const gesture_point end) noexcept {
    const auto segment = subtract(end, start);
    const double segment_length = length(segment);
    if (!(segment_length > 0.0) || !std::isfinite(segment_length)) {
        return length(subtract(point, start));
    }

    const auto unit = scale(segment, 1.0 / segment_length);
    const auto relative = subtract(point, start);
    const double projection = std::clamp(dot(relative, unit), 0.0, segment_length);
    return length(subtract(relative, scale(unit, projection)));
}

// Equal arc lengths give slow and fast portions of a stroke the same weight.
// Sample only the stroke itself. A synthetic closing segment would introduce
// two sharp corners when the user lifts just before or after the start.
using circle_outline = std::array<gesture_point, 33U>;

[[nodiscard]] circle_outline sample_outline(const path_samples path) noexcept {
    circle_outline outline{};
    outline.front() = path.front().point;
    outline.back() = path.back().point;
    std::size_t next{1U};
    for (std::size_t index = 1U; index < path.size(); ++index) {
        const auto& first = path[index - 1U];
        const auto& last = path[index];
        const double distance = last.distance - first.distance;
        if (distance <= 0.0) {
            continue;
        }
        while (next + 1U < outline.size()) {
            const auto fraction =
                static_cast<double>(next) / static_cast<double>(outline.size() - 1U);
            const auto target = path.back().distance * fraction;
            if (target > last.distance) {
                break;
            }
            const auto delta = subtract(last.point, first.point);
            outline[next] = add(first.point, scale(delta, (target - first.distance) / distance));
            ++next;
        }
    }
    return outline;
}

[[nodiscard]] bool distributed_turns(const circle_outline& outline) noexcept {
    // At 32 intervals per stroke a circle turns about 11 degrees per chord.
    // Short chords expose polygon sides even when the stroke overlaps itself.
    constexpr double corner_cosine{0.643}; // about 50 degrees
    constexpr double bend_cosine{0.866};   // about 30 degrees
    constexpr double flat_cosine{0.9976};  // about 4 degrees
    std::size_t corners{};
    std::size_t bends{};
    std::size_t straight{};
    std::size_t continued_flat{};
    bool was_flat{};
    for (std::size_t index{}; index + 2U < outline.size(); ++index) {
        const auto middle = outline[index + 1U];
        const auto incoming = subtract(middle, outline[index]);
        const auto outgoing = subtract(outline[index + 2U], middle);
        const auto norm = length(incoming) * length(outgoing);
        if (!(norm > 0.0) || !std::isfinite(norm)) {
            return false;
        }
        const auto cosine = dot(incoming, outgoing) / norm;
        if (cosine < bend_cosine) {
            ++bends;
            if (cosine < corner_cosine) {
                ++corners;
            }
        }
        const bool flat = cosine > flat_cosine;
        if (flat) {
            ++straight;
            if (was_flat) {
                ++continued_flat;
            }
        }
        was_flat = flat;
    }
    // A resampled circle with 16 segments has a flat midpoint on every
    // chord. Only consecutive flat turns establish a sustained straight side.
    // Shorter sides still count when separated by many pronounced bends.
    return corners < 2U && continued_flat <= outline.size() / 6U &&
           (straight <= outline.size() / 4U || bends < 4U);
}

[[nodiscard]] double circle_turn(const path_samples path, const gesture_point center) noexcept {
    double signed_turn{};
    double absolute_turn{};
    bool closed{};
    const auto first_radius = subtract(path.front().point, center);
    const double first_radius_length = length(first_radius);
    if (!(first_radius_length > 0.0) || !std::isfinite(first_radius_length)) {
        return 0.0;
    }
    auto previous_unit = scale(first_radius, 1.0 / first_radius_length);
    for (std::size_t index = 1U; index < path.size(); ++index) {
        const auto current_radius = subtract(path[index].point, center);
        const double current_radius_length = length(current_radius);
        if (!(current_radius_length > 0.0) || !std::isfinite(current_radius_length)) {
            return 0.0;
        }
        const auto current_unit = scale(current_radius, 1.0 / current_radius_length);
        const double cross =
            (previous_unit.x * current_unit.y) - (previous_unit.y * current_unit.x);
        const double turn = std::atan2(cross, dot(previous_unit, current_unit));
        signed_turn += turn;
        absolute_turn += std::abs(turn);
        previous_unit = current_unit;
        // Use only distance already drawn. Extra follow-through must not make
        // an open arc qualify by increasing the allowed closing gap.
        if (std::abs(signed_turn) >= circle_minimum_turn &&
            std::abs(signed_turn) <= circle_return_limit &&
            length(subtract(path[index].point, path.front().point)) <=
                path[index].distance * 0.11) {
            closed = true;
        }
    }

    if (!closed || std::abs(signed_turn) < circle_minimum_turn ||
        std::abs(signed_turn) > circle_maximum_turn ||
        std::abs(signed_turn) < absolute_turn * 0.82) {
        return 0.0;
    }
    return signed_turn;
}

[[nodiscard]] bool consistent_radius(const circle_outline& outline,
    const gesture_point center) noexcept {
    // Equally spaced radii keep a pause near lift from biasing the estimate.
    // Allow local flattening on a shallow pad, but reject large inward cuts.
    double radius_sum{};
    for (const auto point : outline) {
        radius_sum += length(subtract(point, center));
    }
    const double mean_radius = radius_sum / static_cast<double>(outline.size());
    if (!(mean_radius > 0.0) || !std::isfinite(mean_radius)) {
        return false;
    }
    double squared_error{};
    for (const auto point : outline) {
        const double error = (length(subtract(point, center)) / mean_radius) - 1.0;
        if (std::abs(error) > 0.45) {
            return false;
        }
        squared_error += error * error;
    }
    return squared_error <= 0.22 * 0.22 * static_cast<double>(outline.size());
}

[[nodiscard]] gesture_motion_result recognize_circle(const path_samples path,
    const gesture_point minimum,
    const gesture_point maximum,
    const double minimum_distance) noexcept {
    const double extent_x = maximum.x - minimum.x;
    const double extent_y = maximum.y - minimum.y;
    const double smaller_extent = std::min(extent_x, extent_y);
    if (path.back().distance < minimum_distance * 2.5 || smaller_extent < minimum_distance * 0.75 ||
        smaller_extent < std::max(extent_x, extent_y) * 0.65) {
        return {};
    }
    const auto center = add(scale(minimum, 0.5), scale(maximum, 0.5));
    const auto signed_turn = circle_turn(path, center);
    if (signed_turn == 0.0) {
        return {};
    }
    const auto outline = sample_outline(path);
    if (!consistent_radius(outline, center) || !distributed_turns(outline)) {
        return {};
    }
    return {.gesture = signed_turn > 0.0 ? gesture_type::circle_cw : gesture_type::circle_ccw,
        .then = gesture_type::none,
        .distance = path.back().distance};
}

[[nodiscard]] std::size_t furthest_from_chord(const path_samples path) noexcept {
    std::size_t corner{1U};
    double maximum{};
    for (std::size_t index = 1U; index + 1U < path.size(); ++index) {
        const double distance =
            point_segment_distance(path[index].point, path.front().point, path.back().point);
        if (distance > maximum) {
            maximum = distance;
            corner = index;
        }
    }
    return corner;
}

[[nodiscard]] gesture_motion_result recognize_two_leg_path(const path_samples path,
    const double minimum_distance) noexcept {
    const auto start = path.front().point;
    const auto end = path.back().point;
    const auto chord = subtract(end, start);
    const double chord_length = length(chord);
    if (!(chord_length > 0.0) || !std::isfinite(chord_length)) {
        return {};
    }

    const auto corner_index = furthest_from_chord(path);
    const auto corner = path[corner_index].point;
    const auto first_delta = subtract(corner, start);
    const auto second_delta = subtract(end, corner);
    const direction_threshold leg_threshold{.minimum_distance = minimum_distance,
        .dominance = l_leg_dominance};
    const auto first_direction = cardinal_direction(first_delta, leg_threshold);
    const auto second_direction = cardinal_direction(second_delta, leg_threshold);
    if (first_direction == gesture_type::none || second_direction == gesture_type::none ||
        ((first_direction == gesture_type::swipe_left ||
             first_direction == gesture_type::swipe_right) ==
            (second_direction == gesture_type::swipe_left ||
                second_direction == gesture_type::swipe_right))) {
        return {};
    }

    const double first_length = length(first_delta);
    const double second_length = length(second_delta);
    const double ideal_length = first_length + second_length;
    if (!(ideal_length > 0.0) || path.back().distance > ideal_length * 1.35) {
        return {};
    }

    const double shorter_leg = std::min(first_length, second_length);
    const double residual_tolerance =
        std::min(std::max(3.0, minimum_distance * 0.1), shorter_leg * 0.2);
    double maximum_residual{};
    for (std::size_t index = 0U; index < path.size(); ++index) {
        const double residual = index <= corner_index
                                    ? point_segment_distance(path[index].point, start, corner)
                                    : point_segment_distance(path[index].point, corner, end);
        maximum_residual = std::max(maximum_residual, residual);
        if (maximum_residual > residual_tolerance) {
            return {};
        }
    }

    return {.gesture = first_direction, .then = second_direction, .distance = ideal_length};
}

} // namespace

void gesture_path::begin(const gesture_point start) noexcept {
    begun_ = true;
    valid_ = finite(start);
    sample_count_ = valid_ ? 1U : 0U;
    if (valid_) {
        minimum_ = maximum_ = start;
        samples_.front() = {.point = start};
    }
}

void gesture_path::update(const gesture_point current) noexcept {
    if (!begun_ || !valid_) {
        return;
    }
    const auto previous = samples_[sample_count_ - 1U];
    const auto delta = subtract(current, previous.point);
    const double segment = length(delta);
    const double distance = previous.distance + segment;
    if (!finite(current) || !std::isfinite(distance)) {
        valid_ = false;
        return;
    }
    if (segment == 0.0) {
        return;
    }
    minimum_.x = std::min(minimum_.x, current.x);
    minimum_.y = std::min(minimum_.y, current.y);
    maximum_.x = std::max(maximum_.x, current.x);
    maximum_.y = std::max(maximum_.y, current.y);

    // Inserting a point on a straight segment must not trigger compaction.
    // A reversal is collinear too, but it must retain its turning point.
    if (sample_count_ >= 2U) {
        const auto incoming = subtract(previous.point, samples_[sample_count_ - 2U].point);
        if (incoming.x * delta.y == incoming.y * delta.x && dot(incoming, delta) > 0.0) {
            --sample_count_;
        }
    }
    if (sample_count_ == samples_.size()) {
        decimate();
    }
    if (sample_count_ >= samples_.size()) {
        valid_ = false;
        return;
    }
    samples_[sample_count_++] = {.point = current, .distance = distance};
}

gesture_motion_result gesture_path::finish(const double minimum_distance) const noexcept {
    if (!begun_ || !valid_ || sample_count_ < 3U || !valid_threshold(minimum_distance)) {
        return {};
    }
    const path_samples path{samples_.data(), sample_count_};
    const auto circle = recognize_circle(path, minimum_, maximum_, minimum_distance);
    if (circle.gesture != gesture_type::none) {
        return circle;
    }
    return recognize_two_leg_path(path, minimum_distance);
}

void gesture_path::decimate() noexcept {
    // Remove only non-adjacent vertices so each error estimate still uses
    // its original neighbours. Distance to a finite segment protects local
    // reversals as well as corners. Endpoints and arc positions stay intact.
    struct candidate final {
        double error{};
        std::size_t index{};
    };

    std::array<candidate, sample_capacity - 2U> candidates{};
    for (std::size_t index = 1U; index + 1U < sample_capacity; ++index) {
        const double error = point_segment_distance(samples_[index].point,
            samples_[index - 1U].point,
            samples_[index + 1U].point);
        candidates[index - 1U] = {
            .error = std::isfinite(error) ? error : std::numeric_limits<double>::max(),
            .index = index};
    }
    std::ranges::sort(candidates, [](const candidate& left, const candidate& right) {
        return left.error == right.error ? left.index < right.index : left.error < right.error;
    });

    // Even a maximal independent set on the interior contains at least
    // one vertex in three. Removing a quarter amortizes the bounded sort.
    std::array<bool, sample_capacity> removed{};
    std::size_t remaining = sample_capacity / 4U;
    for (const auto& item : candidates) {
        if (!removed[item.index - 1U] && !removed[item.index + 1U]) {
            removed[item.index] = true;
            if (--remaining == 0U) {
                break;
            }
        }
    }
    sample_count_ = 0U;
    for (std::size_t index{}; index < sample_capacity; ++index) {
        if (!removed[index]) {
            samples_[sample_count_++] = samples_[index];
        }
    }
}

} // namespace inputnext::input
