#include "input/pointer_intent.hpp"
#include "input/pointer_tracker.hpp"
#include "input/touch_resolver.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

using namespace inputnext::input;

namespace {

[[nodiscard]] pointer_contacts_observation empty_frame(std::uint64_t timestamp) {
    return pointer_contacts_observation{
        .status = observation_status::observed,
        .complete = true,
        .surface_width = 1920.0,
        .surface_height = 1080.0,
        .source_timestamp = timestamp,
        .observation_stamp = timestamp * 10U,
        .click_pressed = std::nullopt,
    };
}

[[nodiscard]] pointer_contacts_observation contact_frame(std::uint64_t timestamp,
    touch_contact contact) {
    auto observation = empty_frame(timestamp);
    observation.contacts[0U] = contact;
    observation.contact_count = 1U;
    return observation;
}

[[nodiscard]] pointer_contacts_observation stroke_sample(std::uint64_t timestamp,
    double position_x,
    double position_y,
    std::uint64_t id = 1U) {
    return contact_frame(timestamp, {.id = id, .x = position_x, .y = position_y, .active = true});
}

[[nodiscard]] pointer_contacts_observation clicked_frame(pointer_contacts_observation observation,
    std::optional<bool> pressed = false) {
    observation.click_pressed = pressed;
    return observation;
}

[[nodiscard]] pointer_contacts_observation gesture_empty(std::uint64_t timestamp,
    std::optional<bool> pressed = false) {
    return clicked_frame(empty_frame(timestamp), pressed);
}

[[nodiscard]] pointer_contacts_observation gesture_contact(std::uint64_t timestamp,
    std::uint64_t id,
    double position_x,
    double position_y,
    std::optional<bool> pressed = false) {
    return clicked_frame(stroke_sample(timestamp, position_x, position_y, id), pressed);
}

[[nodiscard]] pointer_contacts_observation gesture_pair(std::uint64_t timestamp,
    touch_contact first,
    touch_contact second,
    std::optional<bool> pressed = false) {
    auto observation = contact_frame(timestamp, first);
    observation.contacts[1U] = second;
    observation.contact_count = 2U;
    observation.click_pressed = pressed;
    return observation;
}

[[nodiscard]] pointer_tracking_options all_swipes(bool cursor_enabled = false) {
    pointer_tracking_options options{.cursor_enabled = cursor_enabled,
        .swipe_directions = {},
        .gestures = {}};
    options.swipe_directions.set();
    return options;
}

} // namespace

TEST_CASE("input.pointer_tracker_waits_for_a_fresh_neutral_then_tracks_relative_motion",
    "[unit][input][pointer]") {
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}};
    tracker.reset(100U);

    CHECK(tracker.observe(empty_frame(100U)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(contact_frame(101U, {.id = 7U, .x = 500.0, .y = 400.0, .active = true}))
              .kind == pointer_intent_kind::none);
    CHECK(tracker.observe(empty_frame(102U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(contact_frame(103U, {.id = 7U, .x = 500.0, .y = 400.0, .active = true}))
              .kind == pointer_intent_kind::none);

    const auto movement =
        tracker.observe(contact_frame(104U, {.id = 7U, .x = 507.0, .y = 395.0, .active = true}));
    CHECK(movement.kind == pointer_intent_kind::move);
    CHECK(movement.dx == 7);
    CHECK(movement.dy == -5);
    CHECK(movement.previous_observation_stamp == 1'030U);

    // Repeated timestamps carry no additional trajectory information and do not move.
    const auto duplicate =
        tracker.observe(contact_frame(104U, {.id = 7U, .x = 520.0, .y = 395.0, .active = true}));
    CHECK(duplicate.kind == pointer_intent_kind::none);
    const auto next =
        tracker.observe(contact_frame(105U, {.id = 7U, .x = 508.0, .y = 395.0, .active = true}));
    CHECK(next.kind == pointer_intent_kind::move);
    CHECK(next.dx == 1);
    CHECK(next.dy == 0);
    CHECK(next.previous_observation_stamp == 1'040U);
}

TEST_CASE("input.pointer_tracker_multitouch_requires_all_fingers_up_before_rearming",
    "[unit][input][pointer]") {
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}};
    tracker.reset(10U);
    REQUIRE(tracker.observe(empty_frame(11U)).kind == pointer_intent_kind::ready);
    REQUIRE(tracker.observe(contact_frame(12U, {.id = 4U, .x = 40.0, .y = 40.0, .active = true}))
                .kind == pointer_intent_kind::none);

    auto two_fingers = contact_frame(13U, {.id = 4U, .x = 41.0, .y = 40.0, .active = true});
    two_fingers.contacts[1U] = touch_contact{.id = 9U, .x = 80.0, .y = 40.0, .active = true};
    two_fingers.contact_count = 2U;
    CHECK(tracker.observe(two_fingers).kind == pointer_intent_kind::lost);

    // A remaining finger cannot reacquire the pointer grant after multitouch invalidated it.
    CHECK(tracker.observe(contact_frame(14U, {.id = 4U, .x = 42.0, .y = 40.0, .active = true}))
              .kind == pointer_intent_kind::none);
    CHECK(tracker.observe(empty_frame(15U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(contact_frame(16U, {.id = 9U, .x = 80.0, .y = 40.0, .active = true}))
              .kind == pointer_intent_kind::none);
}

TEST_CASE("input.pointer_tracker_malformed_frames_and_time_regression_revoke_tracking",
    "[unit][input][pointer]") {
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}};
    tracker.reset(20U);
    REQUIRE(tracker.observe(empty_frame(21U)).kind == pointer_intent_kind::ready);
    REQUIRE(tracker.observe(contact_frame(22U, {.id = 1U, .x = 20.0, .y = 20.0, .active = true}))
                .kind == pointer_intent_kind::none);

    auto malformed = contact_frame(23U, {.id = 1U, .x = 21.0, .y = 20.0, .active = true});
    malformed.complete = false;
    CHECK(tracker.observe(malformed).kind == pointer_intent_kind::lost);
    CHECK(tracker.observe(empty_frame(24U)).kind == pointer_intent_kind::ready);
    REQUIRE(tracker.observe(contact_frame(25U, {.id = 1U, .x = 30.0, .y = 20.0, .active = true}))
                .kind == pointer_intent_kind::none);
    CHECK(tracker.observe(contact_frame(24U, {.id = 1U, .x = 31.0, .y = 20.0, .active = true}))
              .kind == pointer_intent_kind::lost);
    CHECK(tracker.observe(empty_frame(26U)).kind == pointer_intent_kind::ready);
}

TEST_CASE("input.pointer_tracker_reset_discards_old_cut_samples_and_stationary_contact_is_stable",
    "[unit][input][pointer]") {
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}};
    tracker.reset(30U);
    REQUIRE(tracker.observe(empty_frame(31U)).kind == pointer_intent_kind::ready);
    REQUIRE(tracker.observe(contact_frame(32U, {.id = 3U, .x = 100.0, .y = 200.0, .active = true}))
                .kind == pointer_intent_kind::none);
    for (std::uint64_t timestamp = 33U; timestamp < 100U; ++timestamp) {
        const auto stationary = tracker.observe(
            contact_frame(timestamp, {.id = 3U, .x = 100.0, .y = 200.0, .active = true}));
        CHECK(stationary.kind == pointer_intent_kind::none);
        CHECK(stationary.observation_accepted);
    }
    const auto movement =
        tracker.observe(contact_frame(100U, {.id = 3U, .x = 102.0, .y = 200.0, .active = true}));
    CHECK(movement.kind == pointer_intent_kind::move);
    CHECK(movement.previous_observation_stamp == 990U);

    tracker.reset(200U);
    CHECK(tracker.observe(empty_frame(199U)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(empty_frame(200U)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(empty_frame(201U)).kind == pointer_intent_kind::ready);
}

TEST_CASE("input.swipes_classify_four_directions_at_lift_with_or_without_cursor",
    "[unit][input][pointer][swipe]") {
    struct stroke final {
        swipe_direction direction;
        double dx;
        double dy;
    };

    constexpr std::array strokes{
        stroke{.direction = swipe_direction::left, .dx = -80.0, .dy = 40.0},
        stroke{.direction = swipe_direction::right, .dx = 80.0, .dy = -40.0},
        stroke{.direction = swipe_direction::up, .dx = -40.0, .dy = -80.0},
        stroke{.direction = swipe_direction::down, .dx = 40.0, .dy = 80.0},
    };
    for (const bool cursor_enabled : {false, true}) {
        pointer_tracker tracker{{.width = 1920U, .height = 1080U}, all_swipes(cursor_enabled)};
        std::uint64_t timestamp{100U};
        tracker.reset(timestamp);
        REQUIRE(tracker.observe(empty_frame(++timestamp)).kind == pointer_intent_kind::ready);
        for (const auto& [direction, dx, dy] : strokes) {
            CAPTURE(cursor_enabled, dx, dy);
            CHECK(tracker.observe(stroke_sample(++timestamp, 400.0, 400.0)).kind ==
                  pointer_intent_kind::none);
            timestamp += 3'000'000U;
            const auto motion = tracker.observe(stroke_sample(timestamp, 400.0 + dx, 400.0 + dy));
            if (cursor_enabled) {
                CHECK(motion.kind == pointer_intent_kind::move);
                CHECK(motion.dx == static_cast<std::int32_t>(dx));
                CHECK(motion.dy == static_cast<std::int32_t>(dy));
            } else {
                CHECK(motion.kind == pointer_intent_kind::none);
            }
            const auto lift = tracker.observe(empty_frame(++timestamp));
            CHECK(lift.kind == pointer_intent_kind::swipe);
            CHECK(lift.swipe == direction);
            CHECK(lift.observation_accepted);
            CHECK(tracker.observe(empty_frame(timestamp)).kind == pointer_intent_kind::none);
            CHECK(tracker.observe(empty_frame(++timestamp)).kind == pointer_intent_kind::none);
        }
    }
}

TEST_CASE("input.swipes_ignore_short_diagonal_reversed_and_unbound_strokes",
    "[unit][input][pointer][swipe]") {
    pointer_tracking_options options{.cursor_enabled = false,
        .swipe_directions = {},
        .gestures = {}};
    options.swipe_directions.set(static_cast<std::size_t>(swipe_direction::right));
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(10U);
    REQUIRE(tracker.observe(empty_frame(11U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(stroke_sample(12U, 400.0, 400.0)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(stroke_sample(13U, 650.0, 400.0)).kind == pointer_intent_kind::none);
    SECTION("return inside the distance threshold before lifting") {
        CHECK(tracker.observe(stroke_sample(14U, 479.0, 400.0)).kind == pointer_intent_kind::none);
    }
    SECTION("finish just outside axis dominance") {
        CHECK(tracker.observe(stroke_sample(14U, 480.0, 441.0)).kind == pointer_intent_kind::none);
    }
    SECTION("finish in an unbound direction") {
        CHECK(tracker.observe(stroke_sample(14U, 200.0, 400.0)).kind == pointer_intent_kind::none);
    }
    CHECK(tracker.observe(empty_frame(15U)).kind == pointer_intent_kind::none);
}

TEST_CASE("input.swipes_require_an_uninterrupted_contact_after_fresh_neutral",
    "[unit][input][pointer][swipe]") {
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, all_swipes()};
    tracker.reset(10U);
    CHECK(tracker.observe(stroke_sample(11U, 100.0, 400.0)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(stroke_sample(12U, 300.0, 400.0)).kind == pointer_intent_kind::none);
    REQUIRE(tracker.observe(empty_frame(13U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(stroke_sample(14U, 100.0, 400.0)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(stroke_sample(15U, 300.0, 400.0)).kind == pointer_intent_kind::none);

    SECTION("a second finger invalidates the original stroke") {
        auto pair = stroke_sample(16U, 300.0, 400.0);
        pair.contacts[1U] = {.id = 2U, .x = 200.0, .y = 350.0, .active = true};
        pair.contact_count = 2U;
        CHECK(tracker.observe(pair).kind == pointer_intent_kind::lost);
    }
    SECTION("an incomplete reading cannot finish a stroke") {
        auto lift = empty_frame(16U);
        lift.complete = false;
        CHECK(tracker.observe(lift).kind == pointer_intent_kind::lost);
    }
    SECTION("a replaced contact does not inherit the origin") {
        CHECK(tracker.observe(stroke_sample(16U, 400.0, 400.0, 2U)).kind ==
              pointer_intent_kind::lost);
    }
    SECTION("a new generation forgets the stroke") {
        tracker.reset(16U);
        CHECK(tracker.observe(empty_frame(16U)).kind == pointer_intent_kind::none);
    }
    CHECK(tracker.observe(stroke_sample(17U, 500.0, 400.0)).kind == pointer_intent_kind::none);
    REQUIRE(tracker.observe(empty_frame(18U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(stroke_sample(19U, 100.0, 400.0)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(stroke_sample(20U, 300.0, 400.0)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(empty_frame(21U)).kind == pointer_intent_kind::swipe);
}

TEST_CASE("input.pointer_tap_suppresses_jitter_and_never_restores_eligibility",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .tap_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);

    CHECK(tracker.observe(gesture_contact(1'000U, 7U, 500.0, 400.0)).kind ==
          pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_contact(20'000U, 7U, 516.0, 400.0)).kind ==
          pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_contact(40'000U, 7U, 501.0, 400.0)).kind ==
          pointer_intent_kind::none);
    const auto tap = tracker.observe(gesture_empty(101'000U));
    CHECK(tap.kind == pointer_intent_kind::tap);
    CHECK(tap.tap_token == 101'000U);
    CHECK(tap.dx == 0);
    CHECK(tap.dy == 0);

    CHECK(tracker.observe(gesture_contact(120'000U, 9U, 500.0, 400.0)).kind ==
          pointer_intent_kind::none);
    const auto threshold_crossing = tracker.observe(gesture_contact(130'000U, 9U, 533.0, 400.0));
    CHECK(threshold_crossing.kind == pointer_intent_kind::move);
    CHECK(threshold_crossing.dx == 1);
    const auto return_motion = tracker.observe(gesture_contact(140'000U, 9U, 500.0, 400.0));
    CHECK(return_motion.kind == pointer_intent_kind::move);
    CHECK(return_motion.dx == -33);
    CHECK(tracker.observe(gesture_empty(150'000U)).kind == pointer_intent_kind::none);

    CHECK(tracker.observe(gesture_contact(160'000U, 10U, 500.0, 400.0)).kind ==
          pointer_intent_kind::none);
    CHECK(tracker.observe_click(161'000U, true).drag == pointer_drag_phase::none);
    CHECK(tracker.observe_click(162'000U, false).drag == pointer_drag_phase::none);
    CHECK(tracker.observe(gesture_contact(163'000U, 10U, 501.0, 400.0)).kind ==
          pointer_intent_kind::move);
    CHECK(tracker.observe(gesture_empty(170'000U)).kind == pointer_intent_kind::none);

    CHECK(tracker.observe(gesture_empty(171'000U)).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_contact(180'000U, 11U, 500.0, 400.0)).kind ==
          pointer_intent_kind::none);
    const auto rearmed_tap = tracker.observe(gesture_empty(230'000U));
    CHECK(rearmed_tap.kind == pointer_intent_kind::tap);
}

TEST_CASE("input.pointer_taps_expire_after_the_measured_contact_window",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .tap_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(gesture_contact(1'000U, 3U, 300.0, 300.0)).kind ==
          pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_contact(181'001U, 3U, 301.0, 300.0)).kind ==
          pointer_intent_kind::move);
    CHECK(tracker.observe(gesture_empty(181'002U)).kind == pointer_intent_kind::none);
}

TEST_CASE("input.pointer_two_finger_tap_tracks_ids_and_staggered_lifts",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .two_finger_tap_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(gesture_contact(1'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);

    const auto joined = gesture_pair(21'000U,
        {.id = 9U, .x = 500.0, .y = 400.0, .active = true},
        {.id = 4U, .x = 401.0, .y = 400.0, .active = true});
    CHECK(tracker.observe(joined).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_contact(60'000U, 9U, 500.0, 401.0)).kind ==
          pointer_intent_kind::none);
    const auto tap = tracker.observe(gesture_empty(100'000U));
    CHECK(tap.kind == pointer_intent_kind::two_finger_tap);
    CHECK(tap.tap_token == 0U);
}

TEST_CASE("input.pointer_second_finger_does_not_restore_an_ineligible_tap",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .two_finger_tap_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(gesture_contact(1'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);
    const auto excursion = tracker.observe(gesture_contact(10'000U, 4U, 434.0, 400.0));
    REQUIRE(excursion.kind == pointer_intent_kind::move);

    // The first finger has already lost tap eligibility when it returns to its start.
    const auto joined = gesture_pair(21'000U,
        {.id = 4U, .x = 400.0, .y = 400.0, .active = true},
        {.id = 9U, .x = 500.0, .y = 400.0, .active = true});
    CHECK(tracker.observe(joined).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_contact(30'000U, 9U, 500.0, 400.0)).kind ==
          pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_empty(40'000U)).kind == pointer_intent_kind::none);
}

TEST_CASE("input.pointer_two_finger_scroll_locks_axis_and_quantizes_centroid_motion",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .scroll_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker
              .observe(gesture_pair(1'000U,
                  {.id = 4U, .x = 400.0, .y = 400.0, .active = true},
                  {.id = 9U, .x = 500.0, .y = 400.0, .active = true}))
              .kind == pointer_intent_kind::none);
    CHECK(tracker
              .observe(gesture_pair(2'000U,
                  {.id = 9U, .x = 500.0, .y = 450.0, .active = true},
                  {.id = 4U, .x = 400.0, .y = 450.0, .active = true}))
              .kind == pointer_intent_kind::none);
    const auto vertical = tracker.observe(gesture_pair(3'000U,
        {.id = 4U, .x = 400.0, .y = 680.0, .active = true},
        {.id = 9U, .x = 500.0, .y = 680.0, .active = true}));
    CHECK(vertical.kind == pointer_intent_kind::scroll);
    CHECK(vertical.axis == pointer_scroll_axis::vertical);
    CHECK(vertical.scroll_steps == 1);
    CHECK(vertical.previous_observation_stamp == 20'000U);

    const auto vertical_reverse = tracker.observe(gesture_pair(3'500U,
        {.id = 4U, .x = 400.0, .y = 440.0, .active = true},
        {.id = 9U, .x = 500.0, .y = 440.0, .active = true}));
    CHECK(vertical_reverse.kind == pointer_intent_kind::scroll);
    CHECK(vertical_reverse.axis == pointer_scroll_axis::vertical);
    CHECK(vertical_reverse.scroll_steps == -1);

    CHECK(tracker.observe(gesture_empty(4'000U)).kind == pointer_intent_kind::none);
    REQUIRE(tracker.observe(gesture_empty(4'001U)).kind == pointer_intent_kind::none);
    CHECK(tracker
              .observe(gesture_pair(5'000U,
                  {.id = 4U, .x = 400.0, .y = 500.0, .active = true},
                  {.id = 9U, .x = 500.0, .y = 500.0, .active = true}))
              .kind == pointer_intent_kind::none);
    CHECK(tracker
              .observe(gesture_pair(6'000U,
                  {.id = 4U, .x = 450.0, .y = 500.0, .active = true},
                  {.id = 9U, .x = 550.0, .y = 500.0, .active = true}))
              .kind == pointer_intent_kind::none);
    const auto horizontal = tracker.observe(gesture_pair(7'000U,
        {.id = 4U, .x = 680.0, .y = 500.0, .active = true},
        {.id = 9U, .x = 780.0, .y = 500.0, .active = true}));
    CHECK(horizontal.kind == pointer_intent_kind::scroll);
    CHECK(horizontal.axis == pointer_scroll_axis::horizontal);
    CHECK(horizontal.scroll_steps == -1);
}

TEST_CASE("input.pointer_late_second_contact_can_scroll_without_reopening_tap",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .two_finger_tap_enabled = true,
        .scroll_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(gesture_contact(1'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);
    CHECK(tracker
              .observe(gesture_pair(51'000U,
                  {.id = 4U, .x = 400.0, .y = 450.0, .active = true},
                  {.id = 9U, .x = 500.0, .y = 450.0, .active = true}))
              .kind == pointer_intent_kind::none);
    CHECK(tracker
              .observe(gesture_pair(52'000U,
                  {.id = 4U, .x = 400.0, .y = 500.0, .active = true},
                  {.id = 9U, .x = 500.0, .y = 500.0, .active = true}))
              .kind == pointer_intent_kind::none);
    const auto scroll = tracker.observe(gesture_pair(53'000U,
        {.id = 4U, .x = 400.0, .y = 730.0, .active = true},
        {.id = 9U, .x = 500.0, .y = 730.0, .active = true}));
    CHECK(scroll.kind == pointer_intent_kind::scroll);
    CHECK(scroll.scroll_steps == 1);
    CHECK(tracker.observe(gesture_empty(60'000U)).kind == pointer_intent_kind::none);
}

TEST_CASE("input.pointer_scroll_uses_pair_positions_after_the_second_contact_joins",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .scroll_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(gesture_contact(1'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_contact(10'000U, 4U, 460.0, 400.0)).kind ==
          pointer_intent_kind::move);
    CHECK(tracker
              .observe(gesture_pair(20'000U,
                  {.id = 4U, .x = 460.0, .y = 400.0, .active = true},
                  {.id = 9U, .x = 600.0, .y = 400.0, .active = true}))
              .kind == pointer_intent_kind::none);
    CHECK(tracker
              .observe(gesture_pair(30'000U,
                  {.id = 4U, .x = 410.0, .y = 400.0, .active = true},
                  {.id = 9U, .x = 550.0, .y = 400.0, .active = true}))
              .kind == pointer_intent_kind::none);
    const auto scroll = tracker.observe(gesture_pair(40'000U,
        {.id = 4U, .x = 180.0, .y = 400.0, .active = true},
        {.id = 9U, .x = 320.0, .y = 400.0, .active = true}));
    CHECK(scroll.kind == pointer_intent_kind::scroll);
    CHECK(scroll.axis == pointer_scroll_axis::horizontal);
    CHECK(scroll.scroll_steps == 1);
}

TEST_CASE("input.pointer_opposing_finger_motion_cancels_scroll_candidate",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .scroll_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker
              .observe(gesture_pair(1'000U,
                  {.id = 4U, .x = 400.0, .y = 400.0, .active = true},
                  {.id = 9U, .x = 500.0, .y = 400.0, .active = true}))
              .kind == pointer_intent_kind::none);
    CHECK(tracker
              .observe(gesture_pair(2'000U,
                  {.id = 4U, .x = 400.0, .y = 500.0, .active = true},
                  {.id = 9U, .x = 500.0, .y = 300.0, .active = true}))
              .kind == pointer_intent_kind::none);
    CHECK(tracker
              .observe(gesture_pair(3'000U,
                  {.id = 4U, .x = 400.0, .y = 800.0, .active = true},
                  {.id = 9U, .x = 500.0, .y = 600.0, .active = true}))
              .kind == pointer_intent_kind::none);
}

TEST_CASE("input.pointer_opposing_motion_after_scroll_lock_cancels_accumulated_drift",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = false,
        .swipe_directions = {},
        .scroll_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);

    double displacement{50.0};
    double shared_step{};
    double reversal{330.0};
    std::uint32_t steps{23U};
    SECTION("continuous small opposing steps") {
    }
    SECTION("small opposing steps with brief shared motion") {
        shared_step = 1.0;
    }
    SECTION("opposition with almost a full detent accumulated") {
        displacement = 278.0;
        reversal = 520.0;
        steps = 10U;
    }

    double first_y{250.0};
    double second_y{480.0};
    std::uint64_t timestamp{101U};
    const auto observe_pair = [&](const double first_step, const double second_step) {
        first_y += first_step;
        second_y += second_step;
        timestamp += 4'000U;
        const auto intent = tracker.observe(gesture_pair(timestamp,
            {.id = 1U, .x = 400.0, .y = first_y, .active = true},
            {.id = 2U, .x = 500.0, .y = second_y, .active = true}));
        CHECK(intent.kind == pointer_intent_kind::none);
    };
    observe_pair(0.0, 0.0);
    observe_pair(displacement, displacement);
    for (std::uint32_t index{}; index < steps; ++index) {
        observe_pair(28.0, -8.0);
        observe_pair(shared_step, shared_step);
    }
    observe_pair(-reversal, -reversal);
}

TEST_CASE("input.pointer_scroll_credits_net_pair_motion_with_a_fresh_anchor",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = false,
        .swipe_directions = {},
        .scroll_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);

    std::uint64_t timestamp{101U};
    const auto observe_pair = [&](const double first_y, const double second_y) {
        timestamp += 4'000U;
        return tracker.observe(gesture_pair(timestamp,
            {.id = 1U, .x = 400.0, .y = first_y, .active = true},
            {.id = 2U, .x = 500.0, .y = second_y, .active = true}));
    };
    CHECK(observe_pair(250.0, 480.0).kind == pointer_intent_kind::none);
    CHECK(observe_pair(300.0, 530.0).kind == pointer_intent_kind::none);
    for (std::uint32_t cycle{}; cycle < 60U; ++cycle) {
        CHECK(observe_pair(328.0, 530.0).kind == pointer_intent_kind::none);
        CHECK(observe_pair(328.0, 522.0).kind == pointer_intent_kind::none);
        CHECK(observe_pair(300.0, 530.0).kind == pointer_intent_kind::none);
    }
    const auto anchor_stamp = timestamp * 10U;
    CHECK(observe_pair(550.0, 530.0).kind == pointer_intent_kind::none);
    const auto scroll = observe_pair(550.0, 740.0);
    CHECK(scroll.kind == pointer_intent_kind::scroll);
    CHECK(scroll.scroll_steps == 1);
    CHECK(scroll.axis == pointer_scroll_axis::vertical);
    CHECK(scroll.previous_observation_stamp == anchor_stamp);
}

TEST_CASE("input.pointer_tap_to_drag_orders_begin_tagged_motion_and_end",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .tap_enabled = true,
        .drag_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(gesture_contact(1'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);
    const auto first_tap = tracker.observe(gesture_empty(101'000U));
    REQUIRE(first_tap.kind == pointer_intent_kind::tap);
    REQUIRE(first_tap.tap_token == 101'000U);

    CHECK(tracker.observe(gesture_contact(201'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);
    CHECK(tracker.observe(gesture_contact(211'000U, 4U, 410.0, 400.0)).kind ==
          pointer_intent_kind::none);
    const auto begin = tracker.observe(gesture_contact(221'000U, 4U, 440.0, 400.0));
    CHECK(begin.kind == pointer_intent_kind::move);
    CHECK(begin.drag == pointer_drag_phase::begin);
    CHECK(begin.tap_token == 101'000U);
    CHECK(begin.dx == 8);
    CHECK(begin.previous_observation_stamp == 2'110'000U);

    const auto movement = tracker.observe(gesture_contact(231'000U, 4U, 450.0, 400.0));
    CHECK(movement.kind == pointer_intent_kind::move);
    CHECK(movement.tap_token == 101'000U);
    CHECK(movement.dx == 10);
    const auto end = tracker.observe(gesture_empty(241'000U));
    CHECK(end.kind == pointer_intent_kind::none);
    CHECK(end.drag == pointer_drag_phase::end);
    CHECK(end.tap_token == 101'000U);
}

TEST_CASE("input.pointer_click_cancels_drag_and_pointer_loss_uses_loss_only",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .tap_enabled = true,
        .drag_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(gesture_contact(1'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);
    REQUIRE(tracker.observe(gesture_empty(101'000U)).kind == pointer_intent_kind::tap);
    CHECK(tracker.observe(gesture_contact(201'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);
    const auto begin = tracker.observe(gesture_contact(241'000U, 4U, 440.0, 400.0));
    REQUIRE(begin.drag == pointer_drag_phase::begin);

    const auto cancel = tracker.observe_click(242'000U, true);
    CHECK(cancel.drag == pointer_drag_phase::cancel);
    CHECK(cancel.tap_token == 101'000U);
    const auto untagged_motion = tracker.observe(gesture_contact(243'000U, 4U, 450.0, 400.0));
    CHECK(untagged_motion.kind == pointer_intent_kind::move);
    CHECK(untagged_motion.tap_token == 0U);

    auto malformed = gesture_contact(244'000U, 4U, 451.0, 400.0);
    malformed.complete = false;
    const auto lost = tracker.observe(malformed);
    CHECK(lost.kind == pointer_intent_kind::lost);
    CHECK(lost.drag == pointer_drag_phase::none);
}

TEST_CASE("input.pointer_distant_retouch_does_not_cancel_the_completed_tap",
    "[unit][input][pointer][gesture]") {
    const pointer_tracking_options options{.cursor_enabled = true,
        .swipe_directions = {},
        .tap_enabled = true,
        .drag_enabled = true,
        .gestures = {}};
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}, options};
    tracker.reset(100U);
    REQUIRE(tracker.observe(gesture_empty(101U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe(gesture_contact(1'000U, 4U, 400.0, 400.0)).kind ==
          pointer_intent_kind::none);
    REQUIRE(tracker.observe(gesture_empty(101'000U)).kind == pointer_intent_kind::tap);
    const auto distant_contact = tracker.observe(gesture_contact(110'000U, 4U, 700.0, 400.0));
    CHECK(distant_contact.drag == pointer_drag_phase::none);
    CHECK(distant_contact.kind == pointer_intent_kind::none);
    const auto second_tap = tracker.observe(gesture_empty(150'000U));
    CHECK(second_tap.kind == pointer_intent_kind::tap);
    CHECK(second_tap.tap_token == 150'000U);
}

TEST_CASE("input.pointer_click_only_observations_do_not_change_legacy_cursor_ordering",
    "[unit][input][pointer]") {
    pointer_tracker tracker{{.width = 1920U, .height = 1080U}};
    tracker.reset(10U);
    REQUIRE(tracker.observe(empty_frame(20U)).kind == pointer_intent_kind::ready);
    CHECK(tracker.observe_click(25U, true).kind == pointer_intent_kind::none);
    CHECK(tracker.observe(contact_frame(24U, {.id = 1U, .x = 100.0, .y = 100.0, .active = true}))
              .kind == pointer_intent_kind::none);
}
