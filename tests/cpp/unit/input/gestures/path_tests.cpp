#include "input/gestures/motion.hpp"
#include "input/gestures/types.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>

namespace {

using namespace inputnext::input;

struct direction_vector final {
    double x{};
    double y{};
    gesture_type type{gesture_type::none};
};

constexpr std::array cardinal_directions{
    direction_vector{.x = -1.0, .y = 0.0, .type = gesture_type::swipe_left},
    direction_vector{.x = 1.0, .y = 0.0, .type = gesture_type::swipe_right},
    direction_vector{.x = 0.0, .y = -1.0, .type = gesture_type::swipe_up},
    direction_vector{.x = 0.0, .y = 1.0, .type = gesture_type::swipe_down},
};

void append_corner_path(gesture_path& path,
    const gesture_point start,
    const direction_vector first,
    const direction_vector second) {
    constexpr double leg_length{120.0};
    for (int step = 1; step <= 4; ++step) {
        double offset = step % 2 == 0 ? -1.5 : 1.5;
        if (step == 4) {
            offset = 0.0;
        }
        const double progress = leg_length * static_cast<double>(step) / 4.0;
        path.update({.x = start.x + (first.x * progress) + (first.y == 0.0 ? 0.0 : offset),
            .y = start.y + (first.y * progress) + (first.x == 0.0 ? 0.0 : offset)});
    }
    const gesture_point corner{.x = start.x + (first.x * leg_length),
        .y = start.y + (first.y * leg_length)};
    for (int step = 1; step <= 4; ++step) {
        double offset = step % 2 == 0 ? 1.5 : -1.5;
        if (step == 4) {
            offset = 0.0;
        }
        const double progress = leg_length * static_cast<double>(step) / 4.0;
        path.update({.x = corner.x + (second.x * progress) + (second.y == 0.0 ? 0.0 : offset),
            .y = corner.y + (second.y * progress) + (second.x == 0.0 ? 0.0 : offset)});
    }
}

struct loop_shape final {
    double degrees{};
    double aspect{};
    double drift{};
    int steps{};
};

[[nodiscard]] gesture_motion_result draw_loop(const loop_shape shape) {
    const auto [degrees, aspect, drift, steps] = shape;
    gesture_path path;
    path.begin({.x = 500.0, .y = 0.0});
    for (int index = 1; index <= steps; ++index) {
        const double fraction = static_cast<double>(index) / steps;
        const double angle = degrees * fraction * std::numbers::pi / 180.0;
        const double radius = 500.0 + (14.0 * std::sin(3.0 * angle));
        path.update({.x = (radius * std::cos(angle)) + (drift * fraction),
            .y = aspect * radius * std::sin(angle)});
    }
    return path.finish(80.0);
}

TEST_CASE("input.gesture_path_recognizes_noisy_right_angle_cardinal_sequences",
    "[unit][input][gesture]") {
    for (const auto& first : cardinal_directions) {
        for (const auto& second : cardinal_directions) {
            const bool first_is_horizontal = first.y == 0.0;
            const bool second_is_horizontal = second.y == 0.0;
            if (first_is_horizontal == second_is_horizontal) {
                continue;
            }

            gesture_path path;
            const gesture_point start{.x = 300.0, .y = 250.0};
            path.begin(start);
            append_corner_path(path, start, first, second);
            const auto result = path.finish(80.0);
            CAPTURE(first.type, second.type);
            CHECK(result.gesture == first.type);
            CHECK(result.then == second.type);
            CHECK(result.distance == 240.0);
        }
    }
}

TEST_CASE("input.gesture_path_rejects_straight_short_and_nonfinite_paths",
    "[unit][input][gesture]") {
    gesture_path straight;
    straight.begin({.x = 0.0, .y = 0.0});
    straight.update({.x = 50.0, .y = 0.0});
    straight.update({.x = 100.0, .y = 0.0});
    CHECK(straight.finish(80.0).gesture == gesture_type::none);

    gesture_path short_leg;
    short_leg.begin({.x = 0.0, .y = 0.0});
    short_leg.update({.x = 30.0, .y = 0.0});
    short_leg.update({.x = 30.0, .y = 100.0});
    CHECK(short_leg.finish(80.0).gesture == gesture_type::none);

    gesture_path invalid;
    invalid.begin({.x = 0.0, .y = 0.0});
    invalid.update({.x = std::numeric_limits<double>::quiet_NaN(), .y = 10.0});
    CHECK(invalid.finish(80.0).gesture == gesture_type::none);
}

TEST_CASE("input.gesture_path_classifies_clockwise_and_counterclockwise_circles",
    "[unit][input][gesture]") {
    constexpr std::size_t step_count{32U};
    constexpr double radius{80.0};
    for (const double direction : {1.0, -1.0}) {
        gesture_path path;
        path.begin({.x = radius, .y = 0.0});
        for (std::size_t step = 1U; step <= step_count; ++step) {
            const double angle = direction * 2.0 * std::numbers::pi * static_cast<double>(step) /
                                 static_cast<double>(step_count);
            path.update({.x = radius * std::cos(angle), .y = radius * std::sin(angle)});
        }
        const auto result = path.finish(80.0);
        CHECK(result.gesture ==
              (direction > 0.0 ? gesture_type::circle_cw : gesture_type::circle_ccw));
        CHECK(result.distance > 480.0);
    }
}

TEST_CASE("input.gesture_path_classifies_sparse_regular_circles_in_both_directions",
    "[unit][input][gesture]") {
    constexpr double radius{160.0};
    for (const int steps : {15, 16, 17}) {
        for (const double start_degrees : {0.0, 11.0, 29.0}) {
            for (const double direction : {1.0, -1.0}) {
                CAPTURE(steps, start_degrees, direction);
                gesture_path path;
                const double start_angle = start_degrees * std::numbers::pi / 180.0;
                path.begin(
                    {.x = radius * std::cos(start_angle), .y = radius * std::sin(start_angle)});
                for (int step = 1; step <= steps; ++step) {
                    const double angle =
                        start_angle + (direction * 2.0 * std::numbers::pi * step / steps);
                    path.update({.x = radius * std::cos(angle), .y = radius * std::sin(angle)});
                }
                const auto result = path.finish(80.0);
                CHECK(result.gesture ==
                      (direction > 0.0 ? gesture_type::circle_cw : gesture_type::circle_ccw));
            }
        }
    }
}

TEST_CASE("input.gesture_path_rejects_squares_across_sampling_rates_and_start_offsets",
    "[unit][input][gesture]") {
    constexpr std::array corners{gesture_point{.x = 100.0, .y = 100.0},
        gesture_point{.x = 300.0, .y = 100.0},
        gesture_point{.x = 300.0, .y = 300.0},
        gesture_point{.x = 100.0, .y = 300.0}};
    for (const std::size_t steps : {1U, 4U, 16U, 64U, 128U, 512U}) {
        const auto point = [steps, &corners](const std::size_t index) {
            const auto edge = index / steps;
            const auto first = corners.at(edge % corners.size());
            const auto second = corners.at((edge + 1U) % corners.size());
            const auto fraction = static_cast<double>(index % steps) / static_cast<double>(steps);
            return gesture_point{.x = std::lerp(first.x, second.x, fraction),
                .y = std::lerp(first.y, second.y, fraction)};
        };
        for (const auto start : std::array<std::size_t, 2U>{0U, steps / 3U}) {
            CAPTURE(steps, start);
            gesture_path path;
            path.begin(point(start));
            for (std::size_t index = 1U; index <= steps * corners.size(); ++index) {
                path.update(point(start + index));
            }
            CHECK(path.finish(80.0).gesture == gesture_type::none);
        }
    }
}

TEST_CASE("input.gesture_path_rejects_polygons_even_after_passing_the_start",
    "[unit][input][gesture]") {
    for (const int sides : {4, 5, 6, 8}) {
        const auto vertex = [sides](const int index) {
            const double angle = 2.0 * std::numbers::pi * index / sides;
            return gesture_point{.x = 400.0 * std::cos(angle), .y = 400.0 * std::sin(angle)};
        };
        for (const int overshoot : {0, 1}) {
            CAPTURE(sides, overshoot);
            gesture_path path;
            path.begin(vertex(0));
            for (int side = 0; side < sides + overshoot; ++side) {
                const auto first = vertex(side);
                const auto second = vertex(side + 1);
                for (int step = 1; step <= 24; ++step) {
                    const double progress = static_cast<double>(step) / 24.0;
                    path.update({.x = std::lerp(first.x, second.x, progress),
                        .y = std::lerp(first.y, second.y, progress)});
                }
            }
            CHECK(path.finish(80.0).gesture == gesture_type::none);
        }
    }
}

TEST_CASE("input.gesture_path_preserves_a_corner_across_repeated_resampling",
    "[unit][input][gesture]") {
    for (const int horizontal : {81, 240, 800}) {
        gesture_path path;
        path.begin({});
        for (int step = 1; step <= 999; ++step) {
            path.update({.x = static_cast<double>(horizontal * step) / 999.0,
                .y = step % 2 == 0 ? 0.01 : 0.0});
        }
        for (int step = 1; step <= 3072; ++step) {
            path.update({.x = horizontal + (step % 2 == 0 ? 0.0 : 0.01),
                .y = static_cast<double>(step) / 8.0});
        }
        const auto result = path.finish(80.0);
        CHECK(result.gesture == gesture_type::swipe_right);
        CHECK(result.then == gesture_type::swipe_down);
    }
}

TEST_CASE("input.gesture_path_preserves_a_sparse_leg_after_a_dense_leg", "[unit][input][gesture]") {
    gesture_path path;
    path.begin({.x = 0.0, .y = 0.0});
    for (int step = 1; step <= 126; ++step) {
        path.update({.x = static_cast<double>(step), .y = step % 2 == 0 ? 0.0 : 0.1});
    }
    // The first vertical sample fills the buffer. The next forces compaction.
    path.update({.x = 126.0, .y = 126.0});
    path.update({.x = 126.1, .y = 127.0});
    const auto result = path.finish(80.0);
    CHECK(result.gesture == gesture_type::swipe_right);
    CHECK(result.then == gesture_type::swipe_down);
}

TEST_CASE("input.gesture_path_rejects_open_arcs_and_accepts_noisy_dense_circles",
    "[unit][input][gesture]") {
    gesture_path open_arc;
    open_arc.begin({.x = 80.0, .y = 0.0});
    for (int step = 1; step <= 24; ++step) {
        const double angle = 1.5 * std::numbers::pi * static_cast<double>(step) / 24.0;
        open_arc.update({.x = 80.0 * std::cos(angle), .y = 80.0 * std::sin(angle)});
    }
    CHECK(open_arc.finish(80.0).gesture == gesture_type::none);

    gesture_path decimated_circle;
    decimated_circle.begin({.x = 80.0, .y = 0.0});
    for (int step = 1; step <= 512; ++step) {
        const double angle = 2.0 * std::numbers::pi * static_cast<double>(step) / 512.0;
        const double radial_noise = step % 2 == 0 ? 1.0 : -1.0;
        const double radius = 80.0 + radial_noise;
        decimated_circle.update({.x = radius * std::cos(angle), .y = radius * std::sin(angle)});
    }
    CHECK(decimated_circle.finish(80.0).gesture == gesture_type::circle_cw);
}

TEST_CASE("input.gesture_path_accepts_a_hand_drawn_loop_with_drift_and_follow_through",
    "[unit][input][gesture]") {
    for (const double direction : {1.0, -1.0}) {
        const auto expected = direction > 0.0 ? gesture_type::circle_cw : gesture_type::circle_ccw;
        for (const int steps : {48, 210, 1024}) {
            CAPTURE(direction, steps);
            CHECK(
                draw_loop(
                    {.degrees = direction * 352.0, .aspect = 0.72, .drift = -180.0, .steps = steps})
                    .gesture == expected);
            CHECK(draw_loop(
                      {.degrees = direction * 406.0, .aspect = 0.8, .drift = -80.0, .steps = steps})
                      .gesture == expected);
            CHECK(draw_loop(
                      {.degrees = direction * 475.0, .aspect = 0.76, .drift = 0.0, .steps = steps})
                      .gesture == expected);
        }
    }
}

TEST_CASE("input.gesture_path_rejects_incomplete_flat_and_repeated_loops",
    "[unit][input][gesture]") {
    for (const double direction : {1.0, -1.0}) {
        CHECK(draw_loop({.degrees = direction * 305.0, .aspect = 0.85, .drift = 0.0, .steps = 180})
                  .gesture == gesture_type::none);
        CHECK(draw_loop({.degrees = direction * 360.0, .aspect = 0.45, .drift = 0.0, .steps = 180})
                  .gesture == gesture_type::none);
        CHECK(
            draw_loop({.degrees = direction * 360.0, .aspect = 0.8, .drift = -420.0, .steps = 180})
                .gesture == gesture_type::none);
        CHECK(draw_loop({.degrees = direction * 540.0, .aspect = 0.95, .drift = 0.0, .steps = 180})
                  .gesture == gesture_type::none);
        CHECK(draw_loop({.degrees = direction * 720.0, .aspect = 0.95, .drift = 0.0, .steps = 180})
                  .gesture == gesture_type::none);
    }
}

TEST_CASE("input.gesture_path_is_stable_when_a_midpoint_fills_the_buffer",
    "[unit][input][gesture]") {
    // The short backtrack at 230 degrees once disappeared when point 129
    // triggered resampling, even if that extra point was on a straight edge.
    gesture_path original;
    gesture_path subdivided;
    original.begin({.x = 1120.0, .y = 540.0});
    subdivided.begin({.x = 1120.0, .y = 540.0});
    subdivided.update({.x = 1120.0, .y = 544.0});
    for (int step = 1; step <= 127; ++step) {
        double degrees = 230.0 * step / 77.0;
        if (step >= 80) {
            degrees = 220.0 + (140.0 * (step - 80) / 47.0);
        } else if (step >= 77) {
            degrees = 230.0 - (10.0 * (step - 77) / 3.0);
        }
        const double angle = degrees * std::numbers::pi / 180.0;
        const gesture_point point{.x = std::round(960.0 + (160.0 * std::cos(angle))),
            .y = std::round(540.0 + (160.0 * std::sin(angle)))};
        original.update(point);
        subdivided.update(point);
    }
    CHECK(original.finish(80.0).gesture == subdivided.finish(80.0).gesture);
}

TEST_CASE("input.gesture_path_keeps_original_arc_length_after_repeated_compaction",
    "[unit][input][gesture]") {
    constexpr int count{2048};
    constexpr double radius{320.0};
    gesture_path path;
    path.begin({.x = radius});
    for (int step = 1; step <= count; ++step) {
        const double angle = 2.0 * std::numbers::pi * step / count;
        path.update({.x = radius * std::cos(angle), .y = radius * std::sin(angle)});
    }
    const auto result = path.finish(80.0);
    REQUIRE(result.gesture == gesture_type::circle_cw);
    const double perimeter = 2.0 * radius * count * std::sin(std::numbers::pi / count);
    CHECK(std::abs(result.distance - perimeter) < 1.0e-7);

    // Cumulative excess travel must still disqualify an otherwise clean L.
    path.begin({});
    for (int step = 1; step <= count; ++step) {
        path.update({.x = static_cast<double>(step) / 8.0, .y = step % 2 == 0 ? 0.0 : 1.0});
    }
    path.update({.x = 256.0, .y = 256.0});
    CHECK(path.finish(80.0).gesture == gesture_type::none);
}

} // namespace
