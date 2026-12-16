#include "pair_test_support.hpp"

#include "input/gestures/motion.hpp"
#include "input/gestures/types.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>

namespace {

using namespace inputnext::input;
using namespace inputnext::input::gesture_test;

struct swipe_case final {
    double dx{};
    double dy{};
    gesture_type expected{gesture_type::none};
};

constexpr std::array swipe_directions{
    swipe_case{.dx = -100.0, .dy = 0.0, .expected = gesture_type::swipe_left},
    swipe_case{.dx = 100.0, .dy = 0.0, .expected = gesture_type::swipe_right},
    swipe_case{.dx = 0.0, .dy = -100.0, .expected = gesture_type::swipe_up},
    swipe_case{.dx = 0.0, .dy = 100.0, .expected = gesture_type::swipe_down},
    swipe_case{.dx = -80.0, .dy = -80.0, .expected = gesture_type::swipe_up_left},
    swipe_case{.dx = 80.0, .dy = -80.0, .expected = gesture_type::swipe_up_right},
    swipe_case{.dx = -80.0, .dy = 80.0, .expected = gesture_type::swipe_down_left},
    swipe_case{.dx = 80.0, .dy = 80.0, .expected = gesture_type::swipe_down_right},
};

[[nodiscard]] gesture_motion_result classify_pair_path(const gesture_point start_a,
    const gesture_point start_b,
    const std::span<const pair_sample> samples,
    const pair_gesture_options options = all_pair_gestures) {
    gesture_pair_motion motion;
    motion.begin(start_a, start_b);
    for (const auto& sample : samples) {
        motion.update(sample.a, sample.b);
    }
    return motion.finish(80.0, options);
}

struct drifting_turn_case final {
    double drift{};
    double separation{600.0};
    int steps{};
    pair_gesture_options options{};
};

[[nodiscard]] gesture_motion_result drifting_full_rotation(const drifting_turn_case shape) {
    constexpr gesture_point initial_midpoint{.x = 400.0, .y = 540.0};
    gesture_pair_motion motion;
    const auto initial = pair_at(shape.separation, initial_midpoint, 0.0);
    motion.begin(initial.a, initial.b);
    for (int step = 1; step <= shape.steps; ++step) {
        const double progress = static_cast<double>(step) / shape.steps;
        const double angle = 2.0 * std::numbers::pi * progress;
        const gesture_point midpoint{.x = initial_midpoint.x + (shape.drift * progress),
            .y = initial_midpoint.y};
        const auto sample = pair_at(shape.separation, midpoint, angle);
        motion.update(sample.a, sample.b);
    }
    return motion.finish(80.0, shape.options);
}

TEST_CASE("input.gesture_motion_classifies_all_eight_swipe_directions", "[unit][input][gesture]") {
    for (const auto& test : swipe_directions) {
        const auto result = classify_swipe({.x = test.dx, .y = test.dy}, 80.0);
        CHECK(result.gesture == test.expected);
        CHECK(result.then == gesture_type::none);
        CHECK(result.distance == std::hypot(test.dx, test.dy));
    }
}

TEST_CASE("input.gesture_motion_preserves_cardinal_boundaries_and_distance_metrics",
    "[unit][input][gesture]") {
    const auto horizontal_boundary = classify_swipe({.x = 80.0, .y = 40.0}, 80.0);
    CHECK(horizontal_boundary.gesture == gesture_type::swipe_right);
    CHECK(horizontal_boundary.distance == 80.0);

    const auto vertical_boundary = classify_swipe({.x = -40.0, .y = -80.0}, 80.0);
    CHECK(vertical_boundary.gesture == gesture_type::swipe_up);
    CHECK(vertical_boundary.distance == 80.0);

    const auto just_diagonal = classify_swipe({.x = 80.0, .y = 40.1}, 80.0);
    CHECK(just_diagonal.gesture == gesture_type::swipe_down_right);
    CHECK(just_diagonal.distance == std::hypot(80.0, 40.1));

    CHECK(classify_swipe({.x = 79.99, .y = 0.0}, 80.0).gesture == gesture_type::none);
    CHECK(classify_swipe({.x = 79.0, .y = 39.5}, 80.0).gesture == gesture_type::none);
    CHECK(classify_swipe({.x = 79.0, .y = 79.0}, 112.0).gesture == gesture_type::none);
    CHECK(classify_swipe({.x = 79.0, .y = 79.0}, 111.0).gesture == gesture_type::swipe_down_right);
}

TEST_CASE("input.gesture_motion_rejects_invalid_and_noisy_swipe_angles", "[unit][input][gesture]") {
    const auto inside_cardinal_sector = classify_swipe({.x = 200.0, .y = 100.0}, 80.0);
    CHECK(inside_cardinal_sector.gesture == gesture_type::swipe_right);
    CHECK(inside_cardinal_sector.distance == 200.0);

    const auto outside_cardinal_sector = classify_swipe({.x = 200.0, .y = 101.0}, 80.0);
    CHECK(outside_cardinal_sector.gesture == gesture_type::swipe_down_right);

    CHECK(classify_swipe({.x = 0.0, .y = 0.0}, 0.0).gesture == gesture_type::none);
    CHECK(classify_swipe({.x = 80.0, .y = 0.0}, -1.0).gesture == gesture_type::none);
    CHECK(
        classify_swipe({.x = std::numeric_limits<double>::quiet_NaN(), .y = 100.0}, 80.0).gesture ==
        gesture_type::none);
    CHECK(classify_swipe({.x = std::numeric_limits<double>::infinity(), .y = 0.0}, 80.0).gesture ==
          gesture_type::none);
}

TEST_CASE("input.gesture_pair_rejects_crossings_without_losing_complete_pinches",
    "[unit][input][gesture]") {
    constexpr gesture_point start_a{.x = 500.0, .y = 500.0};
    constexpr gesture_point start_b{.x = 900.0, .y = 500.0};
    const auto position = [](const double half_span) {
        return pair_sample{.a = {.x = 700.0 - half_span, .y = 500.0},
            .b = {.x = 700.0 + half_span, .y = 500.0}};
    };
    for (const double half_span : {50.0, 0.0, -1.0}) {
        CAPTURE(half_span);
        const std::array closing{position(half_span)};
        CHECK(classify_pair_path(start_a, start_b, closing).gesture == gesture_type::pinch_in);
    }
    for (const int steps : {1, 50, 51}) {
        CAPTURE(steps);
        gesture_pair_motion pair;
        pair.begin(start_a, start_b);
        for (int step = 1; step <= steps; ++step) {
            const auto sample = position(200.0 - (250.0 * step / steps));
            pair.update(sample.a, sample.b);
        }
        CHECK(pair.finish(80.0, all_pair_gestures).gesture == gesture_type::none);
        for (const double half_span : {50.0, 300.0}) {
            const auto returned = position(half_span);
            pair.update(returned.a, returned.b);
            CHECK(pair.finish(80.0, all_pair_gestures).gesture == gesture_type::none);
        }
    }
    const std::array reopened{position(0.0), position(300.0)};
    CHECK(classify_pair_path(start_a, start_b, reopened).gesture == gesture_type::none);
    const std::array opening{position(300.0)};
    CHECK(classify_pair_path(start_a, start_b, opening).gesture == gesture_type::pinch_out);
}

TEST_CASE("input.gesture_pair_classifies_pinches_rotations_and_parallel_swipes",
    "[unit][input][gesture]") {
    constexpr auto pinch_options = pair_gesture_options{.pinch_in = true};
    const std::array closing{
        pair_sample{.a = {.x = 150.0, .y = 100.0}, .b = {.x = 150.0, .y = 100.0}}};
    const auto pinch_in = classify_pair_path({.x = 100.0, .y = 100.0},
        {.x = 200.0, .y = 100.0},
        closing,
        pinch_options);
    CHECK(pinch_in.gesture == gesture_type::pinch_in);
    CHECK(pinch_in.distance == 100.0);

    constexpr auto expand_options = pair_gesture_options{.pinch_out = true};
    const std::array opening{
        pair_sample{.a = {.x = 50.0, .y = 100.0}, .b = {.x = 250.0, .y = 100.0}}};
    const auto pinch_out = classify_pair_path({.x = 100.0, .y = 100.0},
        {.x = 200.0, .y = 100.0},
        opening,
        expand_options);
    CHECK(pinch_out.gesture == gesture_type::pinch_out);

    constexpr auto clockwise_options = pair_gesture_options{.rotate_cw = true};
    const std::array cw_quarter_turn{
        pair_sample{.a = {.x = 50.0, .y = 50.0}, .b = {.x = 50.0, .y = 150.0}}};
    const auto rotate_cw = classify_pair_path({.x = 0.0, .y = 100.0},
        {.x = 100.0, .y = 100.0},
        cw_quarter_turn,
        clockwise_options);
    CHECK(rotate_cw.gesture == gesture_type::rotate_cw);

    constexpr auto counterclockwise_options = pair_gesture_options{.rotate_ccw = true};
    const std::array ccw_quarter_turn{
        pair_sample{.a = {.x = 50.0, .y = 150.0}, .b = {.x = 50.0, .y = 50.0}}};
    const auto rotate_ccw = classify_pair_path({.x = 0.0, .y = 100.0},
        {.x = 100.0, .y = 100.0},
        ccw_quarter_turn,
        counterclockwise_options);
    CHECK(rotate_ccw.gesture == gesture_type::rotate_ccw);

    constexpr auto swipe_options = pair_gesture_options{.swipe = true};
    const std::array parallel_sample{
        pair_sample{.a = {.x = 200.0, .y = 100.0}, .b = {.x = 300.0, .y = 100.0}}};
    const auto parallel = classify_pair_path({.x = 100.0, .y = 100.0},
        {.x = 200.0, .y = 100.0},
        parallel_sample,
        swipe_options);
    CHECK(parallel.gesture == gesture_type::swipe_right);
    CHECK(parallel.distance == 100.0);

    for (const auto& test : swipe_directions) {
        const std::array translated_sample{
            pair_sample{.a = {.x = 100.0 + test.dx, .y = 100.0 + test.dy},
                .b = {.x = 200.0 + test.dx, .y = 100.0 + test.dy}}};
        const auto translated_pair = classify_pair_path({.x = 100.0, .y = 100.0},
            {.x = 200.0, .y = 100.0},
            translated_sample,
            swipe_options);
        CHECK(translated_pair.gesture == test.expected);
    }
}

TEST_CASE("input.gesture_pair_rejects_weak_and_pivot_only_swipes", "[unit][input][gesture]") {
    constexpr auto swipe_options = pair_gesture_options{.swipe = true};
    const std::array pivot_sample{
        pair_sample{.a = {.x = 100.0, .y = 100.0}, .b = {.x = 320.0, .y = 100.0}}};
    const auto pivot = classify_pair_path({.x = 100.0, .y = 100.0},
        {.x = 200.0, .y = 100.0},
        pivot_sample,
        swipe_options);
    CHECK(pivot.gesture == gesture_type::none);

    const std::array weak_sample{
        pair_sample{.a = {.x = 150.0, .y = 100.0}, .b = {.x = 250.0, .y = 100.0}}};
    const auto weak_parallel = classify_pair_path({.x = 100.0, .y = 100.0},
        {.x = 200.0, .y = 100.0},
        weak_sample,
        swipe_options);
    CHECK(weak_parallel.gesture == gesture_type::none);

    const std::array invalid_sample{
        pair_sample{.a = {.x = std::numeric_limits<double>::infinity(), .y = 0.0},
            .b = {.x = 200.0, .y = 0.0}}};
    const auto invalid =
        classify_pair_path({.x = 0.0, .y = 0.0}, {.x = 100.0, .y = 0.0}, invalid_sample);
    CHECK(invalid.gesture == gesture_type::none);
}

TEST_CASE("input.gesture_pair_motion_candidates_respect_assignments_and_translation",
    "[unit][input][gesture]") {
    constexpr gesture_point start_a{.x = 500.0, .y = 300.0};
    constexpr gesture_point start_b{.x = 700.0, .y = 300.0};
    gesture_pair_motion swipe;
    swipe.begin(start_a, start_b);
    swipe.update({.x = 450.0, .y = 600.0}, {.x = 750.0, .y = 600.0});
    CHECK(swipe.finish(80.0, {.swipe = true}).gesture == gesture_type::swipe_down);
    CHECK(swipe.finish(80.0, {.pinch_out = true}).gesture == gesture_type::none);
    CHECK(
        swipe.finish(80.0, {.pinch_out = true, .swipe = true}).gesture == gesture_type::swipe_down);
}

TEST_CASE("input.gesture_pair_does_not_turn_a_drifting_full_rotation_into_a_swipe",
    "[unit][input][gesture]") {
    constexpr int steps{160};
    constexpr pair_gesture_options rotate_and_swipe{.rotate_cw = true,
        .rotate_ccw = true,
        .swipe = true};
    constexpr pair_gesture_options swipe_only{.swipe = true};
    CHECK(drifting_full_rotation({.drift = 270.0, .steps = steps, .options = rotate_and_swipe})
              .gesture == gesture_type::rotate_cw);
    for (const double drift : {271.0, 300.0}) {
        CAPTURE(drift);
        CHECK(drifting_full_rotation({.drift = drift, .steps = steps, .options = rotate_and_swipe})
                  .gesture == gesture_type::none);
    }
    for (const double drift : {270.0, 271.0, 300.0}) {
        CAPTURE(drift);
        CHECK(drifting_full_rotation({.drift = drift, .steps = steps, .options = swipe_only})
                  .gesture == gesture_type::none);
    }
    // A close pair can swap sides while its midpoint travels much farther.
    CHECK(drifting_full_rotation(
              {.drift = 1200.0, .separation = 180.0, .steps = steps, .options = rotate_and_swipe})
              .gesture == gesture_type::none);
}

TEST_CASE("input.gesture_pair_accepts_a_parallel_swipe_with_gentle_span_variation",
    "[unit][input][gesture]") {
    constexpr gesture_point initial_midpoint{.x = 600.0, .y = 400.0};
    constexpr int steps{80};
    gesture_pair_motion motion;
    const auto initial = pair_at(600.0, initial_midpoint, 0.0);
    motion.begin(initial.a, initial.b);
    for (int step = 1; step <= steps; ++step) {
        const double progress = static_cast<double>(step) / steps;
        const double separation = 600.0 + (30.0 * std::sin(2.0 * std::numbers::pi * progress));
        const gesture_point midpoint{.x = initial_midpoint.x + (200.0 * progress),
            .y = initial_midpoint.y};
        const auto sample = pair_at(separation, midpoint, 0.0);
        motion.update(sample.a, sample.b);
    }
    CHECK(motion.finish(80.0, {.swipe = true}).gesture == gesture_type::swipe_right);
}

TEST_CASE("input.gesture_pair_rejects_scale_collapsed_rotation", "[unit][input][gesture]") {
    gesture_pair_motion motion;
    motion.begin({.x = 500.0, .y = 500.0}, {.x = 700.0, .y = 500.0});
    motion.update({.x = 550.0, .y = 450.0}, {.x = 650.0, .y = 550.0});
    const auto result = motion.finish(80.0, {.rotate_cw = true});
    CHECK(result.gesture == gesture_type::none);

    const std::array collapse{
        pair_sample{.a = {.x = 600.0, .y = 500.0}, .b = {.x = 600.0, .y = 500.0}}};
    const auto pinch = classify_pair_path({.x = 500.0, .y = 500.0},
        {.x = 700.0, .y = 500.0},
        collapse,
        {.pinch_in = true, .rotate_cw = true});
    CHECK(pinch.gesture == gesture_type::pinch_in);
}

} // namespace
