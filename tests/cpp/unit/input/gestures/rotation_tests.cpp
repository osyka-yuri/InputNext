#include "pair_test_support.hpp"

#include "input/gestures/motion.hpp"
#include "input/gestures/rotation_gap.hpp"
#include "input/gestures/types.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace {

using namespace inputnext::input;
using namespace inputnext::input::gesture_test;

[[nodiscard]] gesture_motion_result sampled_rotation(const double degrees,
    const gesture_point midpoint_drift = {},
    const int steps = 9,
    const bool one_count_jitter = false) {
    constexpr gesture_point initial_midpoint{.x = 600.0, .y = 500.0};
    constexpr double half_separation{100.0};
    gesture_pair_motion motion;
    motion.begin({.x = initial_midpoint.x - half_separation, .y = initial_midpoint.y},
        {.x = initial_midpoint.x + half_separation, .y = initial_midpoint.y});
    for (int step = 1; step <= steps; ++step) {
        const double progress = static_cast<double>(step) / static_cast<double>(steps);
        const double angle = degrees * std::numbers::pi / 180.0 * progress;
        const gesture_point midpoint{.x = initial_midpoint.x + (midpoint_drift.x * progress),
            .y = initial_midpoint.y + (midpoint_drift.y * progress)};
        const double radius_x = half_separation * std::cos(angle);
        const double radius_y = half_separation * std::sin(angle);
        const auto offset = step % 2 == 0 ? -1.0 : 1.0;
        const double jitter = one_count_jitter ? offset : 0.0;
        motion.update({.x = midpoint.x - radius_x + jitter, .y = midpoint.y - radius_y - jitter},
            {.x = midpoint.x + radius_x - jitter, .y = midpoint.y + radius_y + jitter});
    }
    return motion.finish(80.0, {.rotate_cw = true, .rotate_ccw = true});
}

struct turn_shape final {
    double degrees{};
    double span_change{};
    double drift{};
    int steps{};
    bool pinch_first{};
};

[[nodiscard]] gesture_motion_result draw_turn(const turn_shape shape) {
    const auto [degrees, span_change, drift, steps, pinch_first] = shape;
    gesture_pair_motion motion;
    motion.begin({.x = 260.0, .y = 540.0}, {.x = 1660.0, .y = 540.0});
    for (int index = 1; index <= steps; ++index) {
        const double fraction = static_cast<double>(index) / steps;
        const double progress = pinch_first ? std::max(0.0, (2.0 * fraction) - 1.0) : fraction;
        const double scale = pinch_first ? std::min(1.0, 2.0 * fraction) : fraction;
        const double angle = degrees * progress * std::numbers::pi / 180.0;
        const double radius = 700.0 * (1.0 + (span_change * scale));
        const double x = radius * std::cos(angle);
        const double y = radius * std::sin(angle);
        const double center = 960.0 + (drift * fraction);
        motion.update({.x = center - x, .y = 540.0 - y}, {.x = center + x, .y = 540.0 + y});
    }
    return motion.finish(80.0, all_pair_gestures);
}

struct separated_pinch_case final {
    bool pinch_first{};
    double direction{};
    int steps{};
    double jitter{};
};

[[nodiscard]] gesture_motion_result separated_pinch_and_rotation(const separated_pinch_case shape) {
    constexpr gesture_point midpoint{.x = 960.0, .y = 540.0};
    constexpr double initial_separation{600.0};
    constexpr double contracted_separation{360.0};
    std::uint32_t noise_state{173U};
    const auto next_noise = [&noise_state] {
        noise_state = (noise_state * 1'664'525U) + 1'013'904'223U;
        return static_cast<double>(static_cast<int>(noise_state % 3U) - 1);
    };
    gesture_pair_motion motion;
    const auto initial = pair_at(initial_separation, midpoint, 0.0);
    motion.begin(initial.a, initial.b);
    const auto append_rotation = [&motion, midpoint, &shape](const double separation) {
        for (int step = 1; step <= shape.steps; ++step) {
            const double progress = static_cast<double>(step) / shape.steps;
            const double angle = shape.direction * (std::numbers::pi * 0.5) * progress;
            const auto sample = pair_at(separation, midpoint, angle);
            motion.update(sample.a, sample.b);
        }
    };
    if (!shape.pinch_first) {
        append_rotation(initial_separation);
    }

    const double pinch_angle = shape.pinch_first ? 0.0 : shape.direction * std::numbers::pi * 0.5;
    for (int step = 1; step <= shape.steps; ++step) {
        const double progress = static_cast<double>(step) / shape.steps;
        const double separation =
            initial_separation - ((initial_separation - contracted_separation) * progress);
        const auto first_jitter = next_noise() * shape.jitter;
        const auto second_jitter = next_noise() * shape.jitter;
        const auto sample =
            pair_at(separation, midpoint, pinch_angle, {first_jitter, second_jitter});
        motion.update(sample.a, sample.b);
    }
    const auto pause = pair_at(contracted_separation, midpoint, pinch_angle);
    for (int step = 0; step < 20; ++step) {
        motion.update(pause.a, pause.b);
    }
    if (shape.pinch_first) {
        append_rotation(contracted_separation);
    }
    return motion.finish(80.0, all_pair_gestures);
}

TEST_CASE("input.gesture_pair_accumulates_signed_rotation_past_a_half_turn",
    "[unit][input][gesture]") {
    CHECK(sampled_rotation(200.0, {}, 2).gesture == gesture_type::rotate_cw);
    CHECK(sampled_rotation(-270.0, {}, 3).gesture == gesture_type::rotate_ccw);
    for (const double degrees : {90.0, 160.0, 200.0, 270.0, 360.0}) {
        const int steps = static_cast<int>(degrees / 10.0);
        const auto clockwise = sampled_rotation(degrees, {}, steps);
        CHECK(clockwise.gesture == gesture_type::rotate_cw);
        CHECK(clockwise.distance > 0.0);

        const auto counterclockwise = sampled_rotation(-degrees, {}, steps);
        CHECK(counterclockwise.gesture == gesture_type::rotate_ccw);
        CHECK(counterclockwise.distance > 0.0);
    }
}

TEST_CASE("input.gesture_pair_rotation_filters_jitter_but_rejects_ambiguous_or_reversed_paths",
    "[unit][input][gesture]") {
    CHECK(sampled_rotation(360.0, {}, 512, true).gesture == gesture_type::rotate_cw);
    CHECK(sampled_rotation(90.0, {.x = 30.0}).gesture == gesture_type::rotate_cw);
    CHECK(sampled_rotation(90.0, {.x = 300.0}).gesture == gesture_type::none);
    CHECK(sampled_rotation(200.0, {}, 1).gesture == gesture_type::none);
    CHECK(sampled_rotation(-200.0, {}, 1).gesture == gesture_type::none);
    CHECK(sampled_rotation(540.0).gesture == gesture_type::none);

    constexpr auto rotation_options = pair_gesture_options{.rotate_cw = true, .rotate_ccw = true};
    gesture_pair_motion pivot;
    pivot.begin({.x = 100.0, .y = 100.0}, {.x = 150.0, .y = 100.0});
    pivot.update({.x = 100.0, .y = 100.0}, {.x = 100.0, .y = 150.0});
    CHECK(pivot.finish(80.0, rotation_options).gesture == gesture_type::none);

    gesture_pair_motion drifting;
    drifting.begin({.x = 500.0, .y = 300.0}, {.x = 700.0, .y = 300.0});
    drifting.update({.x = 800.0, .y = 300.0}, {.x = 1000.0, .y = 300.0});
    drifting.update({.x = 600.0, .y = 200.0}, {.x = 600.0, .y = 400.0});
    CHECK(drifting.finish(80.0, rotation_options).gesture == gesture_type::none);

    gesture_pair_motion antipodal;
    antipodal.begin({.x = 500.0, .y = 500.0}, {.x = 700.0, .y = 500.0});
    antipodal.update({.x = 700.0, .y = 500.0}, {.x = 500.0, .y = 500.0});
    CHECK(antipodal.finish(80.0, rotation_options).gesture == gesture_type::none);

    gesture_pair_motion reversed;
    reversed.begin({.x = 500.0, .y = 500.0}, {.x = 700.0, .y = 500.0});
    for (const double degrees : {50.0, 100.0, 70.0}) {
        const double angle = degrees * std::numbers::pi / 180.0;
        const double dx = 100.0 * std::cos(angle);
        const double dy = 100.0 * std::sin(angle);
        reversed.update({.x = 600.0 - dx, .y = 500.0 - dy}, {.x = 600.0 + dx, .y = 500.0 + dy});
    }
    CHECK(reversed.finish(80.0, rotation_options).gesture == gesture_type::none);
}

TEST_CASE("input.gesture_pair_follows_a_dominant_turn_as_both_fingers_draw_closer",
    "[unit][input][gesture]") {
    for (const double direction : {1.0, -1.0}) {
        const auto expected = direction > 0.0 ? gesture_type::rotate_cw : gesture_type::rotate_ccw;
        for (const int steps : {8, 60, 250}) {
            CAPTURE(direction, steps);
            CHECK(draw_turn({.degrees = direction * 90.0,
                                .span_change = -0.38,
                                .drift = 200.0,
                                .steps = steps})
                      .gesture == expected);
            CHECK(draw_turn({.degrees = direction * 72.0,
                                .span_change = -0.42,
                                .drift = 350.0,
                                .steps = steps})
                      .gesture == expected);
            CHECK(draw_turn({.degrees = direction * 85.0,
                                .span_change = -0.51,
                                .drift = 100.0,
                                .steps = steps})
                      .gesture == expected);
            CHECK(draw_turn({.degrees = direction * 65.0,
                                .span_change = 0.32,
                                .drift = 50.0,
                                .steps = steps})
                      .gesture == expected);
        }
    }
}

TEST_CASE("input.gesture_pair_keeps_detached_pinches_and_translation_out_of_turns",
    "[unit][input][gesture]") {
    for (const double direction : {1.0, -1.0}) {
        CHECK(draw_turn({.degrees = direction * 90.0,
                            .span_change = -0.38,
                            .drift = 0.0,
                            .steps = 120,
                            .pinch_first = true})
                  .gesture == gesture_type::none);
        CHECK(draw_turn({.degrees = direction * 90.0,
                            .span_change = 0.35,
                            .drift = 0.0,
                            .steps = 120,
                            .pinch_first = true})
                  .gesture == gesture_type::none);
        CHECK(
            draw_turn({.degrees = direction * 90.0, .span_change = -0.38, .drift = 0.0, .steps = 1})
                .gesture == gesture_type::none);
        CHECK(draw_turn(
                  {.degrees = direction * 90.0, .span_change = -0.7, .drift = 0.0, .steps = 120})
                  .gesture == gesture_type::none);
        CHECK(draw_turn(
                  {.degrees = direction * 70.0, .span_change = -0.4, .drift = 600.0, .steps = 120})
                  .gesture == gesture_type::none);
        CHECK(draw_turn(
                  {.degrees = direction * 35.0, .span_change = -0.75, .drift = 0.0, .steps = 80})
                  .gesture == gesture_type::pinch_in);
    }
}

TEST_CASE("input.gesture_pair_does_not_join_a_noisy_pinch_to_a_separate_turn",
    "[unit][input][gesture]") {
    for (const bool pinch_first : {true, false}) {
        for (const double direction : {1.0, -1.0}) {
            CAPTURE(pinch_first, direction);
            CHECK(separated_pinch_and_rotation({.pinch_first = pinch_first,
                                                   .direction = direction,
                                                   .steps = 120,
                                                   .jitter = 1.0})
                      .gesture == gesture_type::none);
        }
    }
}

TEST_CASE("input.gesture_pair_accepts_a_smooth_noisy_turn_with_a_changing_grip",
    "[unit][input][gesture]") {
    constexpr gesture_point midpoint{.x = 960.0, .y = 540.0};
    constexpr double initial_separation{600.0};
    constexpr int steps{120};
    for (const double direction : {1.0, -1.0}) {
        CAPTURE(direction);
        gesture_pair_motion motion;
        const auto initial = pair_at(initial_separation, midpoint, 0.0);
        motion.begin(initial.a, initial.b);
        for (int step = 1; step <= steps; ++step) {
            const double progress = static_cast<double>(step) / steps;
            const double angle = direction * (std::numbers::pi * 0.5) * progress;
            const double separation = initial_separation * (1.0 - (0.4 * progress));
            const auto first_jitter = static_cast<double>(step % 3) - 1.0;
            const auto second_jitter = static_cast<double>((step + 1) % 3) - 1.0;
            const auto sample = pair_at(separation, midpoint, angle, {first_jitter, second_jitter});
            motion.update(sample.a, sample.b);
        }
        const auto result = motion.finish(80.0, all_pair_gestures);
        CHECK(result.gesture ==
              (direction > 0.0 ? gesture_type::rotate_cw : gesture_type::rotate_ccw));
    }
}

TEST_CASE("input.gesture_pair_rejects_repeated_squeezes_during_a_continuous_turn",
    "[unit][input][gesture]") {
    gesture_pair_motion motion;
    motion.begin({.x = 460.0, .y = 540.0}, {.x = 1460.0, .y = 540.0});
    // The final contraction equals the peak. Only total travel exposes the reversal.
    constexpr std::array radii{500.0, 330.0, 470.0, 320.0};
    for (std::size_t leg = 1U; leg < radii.size(); ++leg) {
        for (int step = 1; step <= 30; ++step) {
            const double progress = static_cast<double>(step) / 30.0;
            const auto radius = std::lerp(radii.at(leg - 1U), radii.at(leg), progress);
            const double angle =
                (static_cast<double>(leg - 1U) + progress) * std::numbers::pi / 4.0;
            const double x = radius * std::cos(angle);
            const double y = radius * std::sin(angle);
            motion.update({.x = 960.0 - x, .y = 540.0 - y}, {.x = 960.0 + x, .y = 540.0 + y});
        }
    }
    CHECK(motion.finish(80.0, all_pair_gestures).gesture == gesture_type::none);
}

TEST_CASE("input.gesture_pair_rotation_limits_peak_separation_even_after_recovery",
    "[unit][input][gesture]") {
    constexpr pair_gesture_options rotation_only{.rotate_cw = true, .rotate_ccw = true};
    constexpr std::array
        changes{-100, -41, -40, -37, -36, -35, 15, 30, 35, 36, 37, 40, 41, 100, 200};
    for (const double direction : {1.0, -1.0}) {
        const auto rotation = direction > 0.0 ? gesture_type::rotate_cw : gesture_type::rotate_ccw;
        const double offset = direction * 100.0;
        for (const int change : changes) {
            CAPTURE(direction, change);
            gesture_pair_motion motion;
            motion.begin({.x = 500.0, .y = 300.0}, {.x = 700.0, .y = 300.0});
            const double radius = (200.0 + change) * 0.5;
            motion.update({.x = 600.0 - radius, .y = 300.0}, {.x = 600.0 + radius, .y = 300.0});
            motion.update({.x = 600.0, .y = 300.0 - offset}, {.x = 600.0, .y = 300.0 + offset});

            // At a starting separation of 200 the 18% allowance is 36 counts.
            const auto expected = std::abs(change) <= 36 ? rotation : gesture_type::none;
            CHECK(motion.finish(80.0, rotation_only).gesture == expected);
            CHECK(motion.finish(80.0, all_pair_gestures).gesture == expected);
            // Increasing the minimum distance to 160 raises the floor to 40 counts.
            const auto raised = std::abs(change) <= 40 ? rotation : gesture_type::none;
            CHECK(motion.finish(160.0, rotation_only).gesture == raised);
        }
    }
}

TEST_CASE("input.gesture_pair_distinguishes_rotation_from_a_change_in_scale",
    "[unit][input][gesture]") {
    gesture_pair_motion turn;
    turn.begin({.x = 300.0, .y = 300.0}, {.x = 900.0, .y = 300.0});
    // An 80-count contraction meets the pinch threshold, but each finger has
    // travelled much farther around the midpoint than toward it.
    turn.update({.x = 600.0, .y = 40.0}, {.x = 600.0, .y = 560.0});
    CHECK(turn.finish(80.0, all_pair_gestures).gesture == gesture_type::rotate_cw);
    CHECK(turn.finish(80.0, {.rotate_cw = true}).gesture == gesture_type::rotate_cw);
    CHECK(turn.finish(80.0, {.pinch_in = true}).gesture == gesture_type::none);

    gesture_pair_motion pinch;
    pinch.begin({.x = 300.0, .y = 300.0}, {.x = 900.0, .y = 300.0});
    pinch.update({.x = 500.0, .y = 240.0}, {.x = 700.0, .y = 360.0});
    CHECK(pinch.finish(80.0, all_pair_gestures).gesture == gesture_type::pinch_in);
}

TEST_CASE("input.gesture_rotation_gap_requires_a_continuous_one_way_arc",
    "[unit][input][gesture]") {
    constexpr gesture_point surface{.x = 1920.0, .y = 1080.0};
    const auto arc = [](const double degrees, const double radius) {
        const double angle = degrees * std::numbers::pi / 180.0;
        return gesture_point{.x = 960.0 + (radius * std::cos(angle)),
            .y = 540.0 + (radius * std::sin(angle))};
    };
    const auto test_gap = [&](const gesture_point intermediate, const double return_angle) {
        rotation_gap gap;
        gap.begin(arc(0.0, 880.0), arc(0.0, -880.0));
        gap.observe(arc(7.5, 880.0));
        gap.observe(intermediate);
        gap.observe(arc(13.0, 880.0));
        return gap.matches(arc(18.0, 880.0), arc(return_angle, -880.0), surface);
    };
    CHECK(test_gap(arc(9.0, 880.0), 18.0));
    CHECK_FALSE(test_gap(arc(9.0, 880.0), -12.0));
    CHECK_FALSE(test_gap(arc(9.0, 580.0), 18.0));
    CHECK_FALSE(test_gap(arc(19.0, 880.0), 18.0));
    CHECK_FALSE(test_gap(arc(3.25, 880.0), 18.0));

    rotation_gap noisy;
    noisy.begin(arc(0.0, 880.0), arc(0.0, -880.0));
    for (int index = 1; index < 40; ++index) {
        const double jitter = index % 2 == 0 ? 0.25 : -0.25;
        noisy.observe(arc((static_cast<double>(index) * 0.25) + jitter, 880.0));
    }
    CHECK(noisy.matches(arc(10.0, 880.0), arc(10.0, -880.0), surface));
}

TEST_CASE("input.gesture_rejoined_pair_requires_observed_rotation_and_cannot_fall_back",
    "[unit][input][gesture]") {
    using sample = gesture_pair_motion::sample;

    struct turn_case final {
        int gap_degrees{};
        double squeeze{};
        bool noisy{};
    };

    const auto turn = [](const turn_case stroke) {
        gesture_pair_motion motion;
        motion.begin({.x = -400.0}, {.x = 400.0});
        if (stroke.noisy) {
            for (int index = 0; index < 40; ++index) {
                const double jitter = index % 2 == 0 ? 2.0 : -2.0;
                motion.update({.x = -400.0, .y = jitter}, {.x = 400.0, .y = -jitter});
            }
        }
        for (int step = 1; step <= 9; ++step) {
            const int measured = (step < 5 ? step : step - 1) * 5;
            const int degrees = measured + (step < 5 ? 0 : stroke.gap_degrees);
            const double angle = static_cast<double>(degrees) * std::numbers::pi / 180.0;
            const double radius =
                400.0 - (stroke.squeeze * static_cast<double>(std::min(step, 9 - step)));
            const double dx = radius * std::cos(angle);
            const double dy = radius * std::sin(angle);
            motion.update({.x = -dx, .y = -dy},
                {.x = dx, .y = dy},
                step == 5 ? sample::rejoined : sample::continuous);
        }
        return motion.finish(80.0, all_pair_gestures).gesture;
    };
    CHECK(turn({.gap_degrees = 20}) == gesture_type::rotate_cw);
    CHECK(turn({.gap_degrees = 20, .noisy = true}) == gesture_type::rotate_cw);
    CHECK(turn({.gap_degrees = 20, .squeeze = 25.0}) == gesture_type::none);
    CHECK(turn({.gap_degrees = 50}) == gesture_type::none);
    CHECK(turn({.gap_degrees = -15}) == gesture_type::none);

    gesture_pair_motion motion;
    motion.begin({.x = 100.0}, {.x = 500.0});
    motion.update({.x = 120.0}, {.x = 520.0});
    motion.update({.x = 160.0}, {.x = 560.0}, sample::rejoined);
    motion.update({.x = 280.0}, {.x = 680.0});
    CHECK(motion.finish(80.0, all_pair_gestures).gesture == gesture_type::none);
    motion.begin({.x = 100.0}, {.x = 500.0});
    motion.update({.x = 120.0}, {.x = 480.0});
    motion.update({.x = 150.0}, {.x = 450.0}, sample::rejoined);
    motion.update({.x = 180.0}, {.x = 420.0});
    CHECK(motion.finish(80.0, all_pair_gestures).gesture == gesture_type::none);
}

} // namespace
