#include "tracker_test_support.hpp"

#include "input/gestures/motion.hpp"
#include "input/gestures/types.hpp"
#include "input/pointer_intent.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace {

using namespace inputnext::input;
using namespace inputnext::input::gesture_test;

TEST_CASE("input.gesture_selects_the_start_zone_and_most_specific_held_modifiers",
    "[unit][input][pointer][gesture]") {
    constexpr auto direction = gesture_type::swipe_up_right;
    const std::array rules{
        mapped({.gesture = direction}, 0U),
        mapped({.gesture = direction, .zone = left_half}, 1U),
        mapped({.gesture = direction, .zone = {.right = 0.125}}, 2U),
        mapped({.gesture = direction, .modifiers = 1U}, 3U),
        mapped({.gesture = direction, .modifiers = 3U}, 4U),
    };
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .gestures = rules}};
    start(tracker);
    std::uint64_t time{10U};
    const auto swipe = [&](double start_x, std::uint32_t buttons) {
        auto down = frame(time++, {finger(1U, {.x = start_x, .y = 600.0})});
        down.buttons = buttons;
        CHECK(tracker.observe(down).kind == pointer_intent_kind::none);
        const auto moved = frame(time++, {finger(1U, {.x = start_x + 200.0, .y = 400.0})});
        CHECK(tracker.observe(moved).kind == pointer_intent_kind::none);
        const auto lift = tracker.observe(frame(time++));
        CHECK(tracker.observe(frame(time++)).kind == pointer_intent_kind::none);
        return lift;
    };
    expect_binding(swipe(239.0, 0U), 2U);
    expect_binding(swipe(240.0, 0U), 1U);
    expect_binding(swipe(959.0, 0U), 1U);
    expect_binding(swipe(960.0, 0U), 0U);
    expect_binding(swipe(100.0, 1U), 3U);
    expect_binding(swipe(100.0, 3U), 4U);
}

TEST_CASE("input.gesture_long_swipe_and_duration_use_inclusive_profile_limits",
    "[unit][input][pointer][gesture]") {
    const std::array rules{
        mapped({.gesture = gesture_type::swipe_right, .long_swipe = true}, 5U),
        gesture_rule{.selector = {.gesture = gesture_type::swipe_right, .zone = left_half}},
    };
    pointer_tracking_options options{.cursor_enabled = false,
        .swipe_directions = {},
        .swipes = {.minimum_distance = 100U, .long_distance = 300U, .maximum_duration_ms = 500U},
        .gestures = rules};
    options.swipe_directions.set(static_cast<std::size_t>(swipe_direction::right));

    struct stroke final {
        double start_x;
        double end_x;
    };

    const auto swipe = [&](stroke horizontal, std::uint64_t duration) {
        pointer_tracker tracker{surface, options};
        start(tracker);
        static_cast<void>(
            tracker.observe(frame(10U, {finger(1U, {.x = horizontal.start_x, .y = 50.0})})));
        static_cast<void>(
            tracker.observe(frame(20U, {finger(1U, {.x = horizontal.end_x, .y = 50.0})})));
        return tracker.observe(frame(10U + duration));
    };
    CHECK(swipe({.start_x = 1000.0, .end_x = 1099.0}, 200U).kind == pointer_intent_kind::none);
    CHECK(swipe({.start_x = 1000.0, .end_x = 1100.0}, 200U).kind == pointer_intent_kind::swipe);
    CHECK(swipe({.start_x = 100.0, .end_x = 350.0}, 200U).kind == pointer_intent_kind::none);
    expect_binding(swipe({.start_x = 1000.0, .end_x = 1300.0}, 500'000U), 5U);
    CHECK(swipe({.start_x = 1000.0, .end_x = 1300.0}, 500'001U).kind == pointer_intent_kind::none);
}

TEST_CASE("input.gesture_disabled_zone_restores_cursor_and_scroll",
    "[unit][input][pointer][gesture]") {
    const std::array rules{
        gesture_rule{.selector = {.gesture = gesture_type::swipe_right, .zone = left_half}},
        mapped({.gesture = gesture_type::swipe_down, .fingers = 2U}, 1U),
        gesture_rule{
            .selector = {.gesture = gesture_type::swipe_down, .zone = left_half, .fingers = 2U}},
    };
    pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .scroll_enabled = true,
        .swipes = {.exclusive = true},
        .gestures = rules};
    options.swipe_directions.set(static_cast<std::size_t>(swipe_direction::right));
    pointer_tracker tracker{surface, options};
    start(tracker);
    const auto first = finger(1U, {.x = 100.0, .y = 100.0});
    static_cast<void>(tracker.observe(frame(10U, {first})));
    CHECK(tracker.observe(frame(11U, {finger(1U, {.x = 300.0, .y = 100.0})})).kind ==
          pointer_intent_kind::move);
    CHECK(tracker.observe(frame(12U)).kind == pointer_intent_kind::none);
    static_cast<void>(tracker.observe(frame(20U, {first, finger(2U, {.x = 500.0, .y = 100.0})})));
    CHECK(tracker
              .observe(frame(21U,
                  {finger(1U, {.x = 100.0, .y = 500.0}), finger(2U, {.x = 500.0, .y = 500.0})}))
              .kind == pointer_intent_kind::scroll);
    CHECK(tracker.observe(frame(22U)).kind == pointer_intent_kind::none);
}

TEST_CASE("input.gesture_zones_cover_the_last_valid_sensor_counts", "[unit][input][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::tap, .zone = left_half}, 1U),
        mapped({.gesture = gesture_type::tap, .zone = {.left = 0.5}}, 2U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .gestures = rules}};
    start(tracker);
    std::uint64_t time{10U};
    for (const double x : {0.0, 959.0, 960.0, 1919.0}) {
        for (const double y : {0.0, 1079.0}) {
            static_cast<void>(tracker.observe(frame(time++, {finger(1U, {.x = x, .y = y})})));
            expect_binding(tracker.observe(frame(time++)), x < 960.0 ? 1U : 2U);
        }
    }
    CHECK(tracker.observe(frame(time++, {finger(1U, {.x = 1920.0, .y = 0.0})})).kind ==
          pointer_intent_kind::lost);
    CHECK(tracker.observe(frame(time++)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(frame(time, {finger(1U, {.x = 0.0, .y = 1080.0})})).kind ==
          pointer_intent_kind::lost);
}

TEST_CASE("input.gesture_pair_unbound_pinch_does_not_mask_a_parallel_swipe",
    "[unit][input][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::swipe_down, .fingers = 2U}, 9U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .gestures = rules}};
    start(tracker);
    static_cast<void>(tracker.observe(
        frame(10U, {finger(1U, {.x = 500.0, .y = 300.0}), finger(2U, {.x = 700.0, .y = 300.0})})));
    static_cast<void>(tracker.observe(
        frame(20U, {finger(1U, {.x = 450.0, .y = 600.0}), finger(2U, {.x = 750.0, .y = 600.0})})));
    expect_binding(tracker.observe(frame(30U)), 9U);
}

TEST_CASE("input.gesture_pair_reserves_scroll_only_inside_its_start_zone",
    "[unit][input][pointer][gesture]") {
    const std::array rules{
        mapped({.gesture = gesture_type::swipe_down, .zone = left_half, .fingers = 2U}, 9U),
        mapped({.gesture = gesture_type::pinch_out, .zone = left_half, .fingers = 2U}, 10U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false,
            .swipe_directions = {},
            .scroll_enabled = true,
            .gestures = rules}};
    start(tracker);
    const auto first = finger(1U, {.x = 100.0, .y = 100.0});
    const auto second = finger(2U, {.x = 500.0, .y = 100.0});
    SECTION("staggered join, swapped identifiers, staggered lift") {
        static_cast<void>(tracker.observe(frame(10U, {first})));
        static_cast<void>(tracker.observe(frame(12U, {first, second})));
        const auto moved = frame(14U,
            {finger(2U, {.x = 500.0, .y = 500.0}), finger(1U, {.x = 100.0, .y = 500.0})});
        CHECK(tracker.observe(moved).kind == pointer_intent_kind::none);
        CHECK(tracker.observe(frame(16U, {first})).kind == pointer_intent_kind::none);
        expect_binding(tracker.observe(frame(18U)), 9U);
    }
    SECTION("pinch takes priority over scrolling") {
        static_cast<void>(tracker.observe(frame(10U, {first, second})));
        const auto moved =
            frame(12U, {finger(1U, {.x = 40.0, .y = 100.0}), finger(2U, {.x = 560.0, .y = 100.0})});
        CHECK(tracker.observe(moved).kind == pointer_intent_kind::none);
        expect_binding(tracker.observe(frame(14U)), 10U);
    }
    SECTION("unmapped half retains scrolling") {
        static_cast<void>(tracker.observe(frame(10U,
            {finger(1U, {.x = 900.0, .y = 100.0}), finger(2U, {.x = 1300.0, .y = 100.0})})));
        const auto motion = tracker.observe(frame(12U,
            {finger(1U, {.x = 900.0, .y = 500.0}), finger(2U, {.x = 1300.0, .y = 500.0})}));
        CHECK(motion.kind == pointer_intent_kind::scroll);
        CHECK(tracker.observe(frame(14U)).kind == pointer_intent_kind::none);
    }
}

TEST_CASE("input.gesture_mapped_diagonals_use_equal_angle_sectors_on_the_touchpad",
    "[unit][input][pointer][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::swipe_up_right}, 1U),
        mapped({.gesture = gesture_type::swipe_down_left}, 2U),
        mapped({.gesture = gesture_type::swipe_up_left}, 3U),
        mapped({.gesture = gesture_type::swipe_down_right}, 4U)};
    pointer_tracking_options options{.cursor_enabled = false,
        .swipe_directions = {},
        .swipes = {.minimum_distance = 80U},
        .gestures = rules};
    options.swipe_directions.set();
    pointer_tracker tracker{surface, options};
    start(tracker);
    std::uint64_t time{10U};
    const auto swipe = [&](gesture_point from, gesture_point end) {
        static_cast<void>(tracker.observe(frame(time++, {finger(1U, from)})));
        static_cast<void>(tracker.observe(frame(time++, {finger(1U, end)})));
        return tracker.observe(frame(time++));
    };
    expect_binding(swipe({.x = 40, .y = 960}, {.x = 1851, .y = 64}), 1U);
    expect_binding(swipe({.x = 1851, .y = 64}, {.x = 40, .y = 960}), 2U);
    expect_binding(swipe({.x = 1000, .y = 800}, {.x = 751, .y = 200}), 3U);
    expect_binding(swipe({.x = 751, .y = 200}, {.x = 1000, .y = 800}), 4U);
    const auto almost_vertical = swipe({.x = 1000, .y = 800}, {.x = 752, .y = 200});
    CHECK(almost_vertical.kind == pointer_intent_kind::swipe);
    CHECK(almost_vertical.swipe == swipe_direction::up);
    CHECK(swipe({.x = 200, .y = 200}, {.x = 270, .y = 234}).kind == pointer_intent_kind::none);
}

TEST_CASE("input.gesture_diagonal_extension_respects_zone_length_and_finger_count",
    "[unit][input][pointer][gesture]") {
    const std::array rules{
        mapped({.gesture = gesture_type::swipe_up_right, .zone = left_half, .long_swipe = true},
            1U),
        mapped({.gesture = gesture_type::swipe_up_right, .fingers = 2U}, 2U),
        mapped({.gesture = gesture_type::swipe_right, .fingers = 2U}, 3U)};
    pointer_tracking_options options{.cursor_enabled = false,
        .swipe_directions = {},
        .swipes = {.minimum_distance = 80U, .long_distance = 400U},
        .gestures = rules};
    options.swipe_directions.set();
    pointer_tracker tracker{surface, options};
    start(tracker);
    std::uint64_t time{10U};
    const auto swipe = [&](double start_x, double delta_x, double delta_y, bool paired) {
        const auto observe = [&](double position_x, double position_y) {
            const auto first = finger(1U, {.x = position_x, .y = position_y});
            const auto second = finger(2U, {.x = position_x + 100.0, .y = position_y});
            static_cast<void>(
                tracker.observe(paired ? frame(time++, {first, second}) : frame(time++, {first})));
        };
        observe(start_x, 600.0);
        observe(start_x + delta_x, 600.0 - delta_y);
        return tracker.observe(frame(time++));
    };
    expect_binding(swipe(200, 370, 170, false), 1U);
    CHECK(swipe(200, 350, 160, false).kind == pointer_intent_kind::swipe);
    CHECK(swipe(1100, 370, 170, false).kind == pointer_intent_kind::swipe);
    CHECK(swipe(1100, 370, 250, false).kind == pointer_intent_kind::none);
    expect_binding(swipe(1100, 370, 170, true), 2U);
    expect_binding(swipe(1100, 370, 140, true), 3U);
}

TEST_CASE("input.gesture_corner_takes_priority_over_the_endpoint_diagonal",
    "[unit][input][pointer][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::swipe_up_right}, 1U),
        mapped({.gesture = gesture_type::swipe_up, .then = gesture_type::swipe_right}, 2U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .gestures = rules}};
    start(tracker);
    static_cast<void>(tracker.observe(frame(10U, {finger(1U, {.x = 200.0, .y = 400.0})})));
    static_cast<void>(tracker.observe(frame(11U, {finger(1U, {.x = 200.0, .y = 200.0})})));
    static_cast<void>(tracker.observe(frame(12U, {finger(1U, {.x = 400.0, .y = 200.0})})));
    expect_binding(tracker.observe(frame(13U)), 2U);
}

TEST_CASE("input.gesture_disabled_corner_preserves_an_independent_diagonal",
    "[unit][input][pointer][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::swipe_up_right}, 1U),
        mapped({.gesture = gesture_type::swipe_up, .then = gesture_type::swipe_right}, 2U),
        gesture_rule{.selector = {.gesture = gesture_type::swipe_up,
                         .zone = left_half,
                         .then = gesture_type::swipe_right}}};
    const std::array rules_with_circle{rules[0U],
        rules[1U],
        rules[2U],
        mapped({.gesture = gesture_type::circle_cw}, 3U)};
    const auto run_corner = [](const std::span<const gesture_rule> gesture_rules,
                                const double start_x) {
        pointer_tracker tracker{surface,
            {.cursor_enabled = false, .swipe_directions = {}, .gestures = gesture_rules}};
        start(tracker);
        static_cast<void>(tracker.observe(frame(10U, {finger(1U, {.x = start_x, .y = 600.0})})));
        static_cast<void>(tracker.observe(frame(11U, {finger(1U, {.x = start_x, .y = 500.0})})));
        static_cast<void>(tracker.observe(frame(12U, {finger(1U, {.x = start_x, .y = 400.0})})));
        static_cast<void>(
            tracker.observe(frame(13U, {finger(1U, {.x = start_x + 100.0, .y = 400.0})})));
        static_cast<void>(
            tracker.observe(frame(14U, {finger(1U, {.x = start_x + 200.0, .y = 400.0})})));
        return tracker.observe(frame(15U));
    };

    for (const bool circle_rule : {false, true}) {
        CAPTURE(circle_rule);
        const std::span<const gesture_rule> gesture_rules =
            circle_rule ? std::span<const gesture_rule>{rules_with_circle}
                        : std::span<const gesture_rule>{rules};
        expect_binding(run_corner(gesture_rules, 300.0), 1U);
        expect_binding(run_corner(gesture_rules, 1300.0), 2U);
    }
}

} // namespace
