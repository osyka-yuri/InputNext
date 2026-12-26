#include "tracker_test_support.hpp"

#include "input/gestures/types.hpp"
#include "input/pointer_intent.hpp"
#include "input/pointer_tracker.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>

namespace {

using namespace inputnext::input;
using namespace inputnext::input::gesture_test;

TEST_CASE("input.gesture_long_press_checks_maximum_excursion_contact_and_click",
    "[unit][input][pointer][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::long_press}, 1U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = true, .swipe_directions = {}, .gestures = rules}};
    start(tracker);
    const auto origin = finger(1U, {.x = 400.0, .y = 300.0});
    REQUIRE(tracker.observe(frame(10U, {origin})).kind == pointer_intent_kind::none);
    SECTION("no firing until lift, including at the threshold") {
        const auto drift = finger(1U, {.x = 432.0, .y = 300.0});
        CHECK(tracker.observe(frame(400'010U, {drift})).kind == pointer_intent_kind::none);
        expect_binding(tracker.observe(frame(500'010U)), 1U);
        CHECK(tracker.observe(frame(500'011U)).kind == pointer_intent_kind::none);
        return;
    }
    SECTION("a short hold does not fire") {
        CHECK(tracker.observe(frame(500'009U)).kind == pointer_intent_kind::none);
        return;
    }
    SECTION("return after a drag") {
        static_cast<void>(tracker.observe(frame(20U, {finger(1U, {.x = 433.0, .y = 300.0})})));
        static_cast<void>(tracker.observe(frame(30U, {origin})));
    }
    SECTION("click without a contact frame") {
        static_cast<void>(tracker.observe_click(20U, true));
    }
    SECTION("replaced contact") {
        CHECK(tracker.observe(frame(20U, {finger(2U, {.x = 400.0, .y = 300.0})})).kind ==
              pointer_intent_kind::lost);
        CHECK(tracker.observe(frame(21U)).kind == pointer_intent_kind::ready);
    }
    CHECK(tracker.observe(frame(600'010U)).kind == pointer_intent_kind::none);
}

TEST_CASE("input.gesture_double_tap_only_delays_matching_taps_and_cancels_on_loss",
    "[unit][input][pointer][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::double_tap, .zone = left_half}, 4U),
        mapped({.gesture = gesture_type::tap, .zone = left_half}, 3U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .tap_enabled = true, .gestures = rules}};
    start(tracker);
    const auto right = finger(1U, {.x = 1000.0, .y = 300.0});
    const auto left = finger(2U, {.x = 940.0, .y = 300.0});
    static_cast<void>(tracker.observe(frame(20U, {right})));
    REQUIRE(tracker.observe(frame(30U)).kind == pointer_intent_kind::tap);
    static_cast<void>(tracker.observe(frame(40U, {left})));
    REQUIRE(tracker.observe(frame(50U)).kind == pointer_intent_kind::none);
    REQUIRE(tracker.awaiting_second_tap());
    SECTION("exactly on the deadline") {
        CHECK(tracker.expire_tap(200'050U).kind == pointer_intent_kind::none);
        static_cast<void>(tracker.observe(frame(190'000U, {left})));
        expect_binding(tracker.observe(frame(200'050U)), 4U);
    }
    SECTION("delayed mapped single keeps its original stamp") {
        CHECK(tracker.expire_tap(200'051U).kind == pointer_intent_kind::none);
        const auto single = tracker.expire_tap(212'051U);
        CHECK(single.kind == pointer_intent_kind::mapped_gesture);
        CHECK(single.binding_id == 3U);
        CHECK(single.tap_token == 0U);
        CHECK(single.observation_stamp == 250U);
    }
    SECTION("crossing zones within the retouch radius releases the first tap") {
        const auto next = tracker.observe(frame(70U, {right}));
        CHECK(next.earlier_tap.kind == pointer_intent_kind::mapped_gesture);
        CHECK(next.earlier_tap.binding_id == 3U);
        CHECK(tracker.observe(frame(80U)).kind == pointer_intent_kind::tap);
    }
    SECTION("mechanical click") {
        static_cast<void>(tracker.observe_click(60U, true));
    }
    SECTION("pointer loss") {
        static_cast<void>(tracker.invalidate());
    }
    SECTION("gyro takeover") {
        static_cast<void>(tracker.suppress_until(60U));
    }
    SECTION("new generation") {
        tracker.reset(60U);
    }
    CHECK_FALSE(tracker.awaiting_second_tap());
    CHECK(tracker.expire_tap(300'000U).kind == pointer_intent_kind::none);
}

TEST_CASE("input.gesture_double_tap_uses_lift_times_when_maintenance_overtakes_a_callback",
    "[unit][input][pointer][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::double_tap}, 4U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .tap_enabled = true, .gestures = rules}};
    start(tracker);
    const auto first = finger(1U, {.x = 400.0, .y = 300.0});
    const auto next = finger(2U, {.x = 480.0, .y = 300.0});
    static_cast<void>(tracker.observe(frame(10'000U, {first})));
    REQUIRE(tracker.observe(frame(20'000U)).kind == pointer_intent_kind::none);
    SECTION("both second callbacks arrive late") {
        CHECK(tracker.expire_tap(224'000U).kind == pointer_intent_kind::none);
        static_cast<void>(tracker.observe(frame(190'000U, {next})));
        expect_binding(tracker.observe(frame(219'000U)), 4U);
    }
    SECTION("second lift exactly on the deadline") {
        static_cast<void>(tracker.observe(frame(190'000U, {next})));
        CHECK(tracker.expire_tap(220'001U).kind == pointer_intent_kind::none);
        CHECK(tracker.expire_tap(232'000U).kind == pointer_intent_kind::none);
        expect_binding(tracker.observe(frame(220'000U)), 4U);
    }
    SECTION("grace never extends the double tap window") {
        static_cast<void>(tracker.observe(frame(190'000U, {next})));
        const auto lift = tracker.observe(frame(220'001U));
        CHECK(lift.earlier_tap.kind == pointer_intent_kind::tap);
        CHECK(lift.earlier_tap.observation_stamp == 100'000U);
        CHECK(lift.kind == pointer_intent_kind::none);
        CHECK(tracker.expire_tap(440'000U).tap_token == 220'001U);
    }
    SECTION("a late callback cannot turn a committed single into two actions") {
        static_cast<void>(tracker.observe(frame(190'000U, {next})));
        const auto settled = tracker.expire_tap(232'001U);
        CHECK(settled.tap_token == 20'000U);
        CHECK(settled.observation_stamp == 100'000U);
        CHECK(tracker.observe(frame(219'000U)).kind == pointer_intent_kind::none);
    }
    CHECK(!tracker.awaiting_second_tap());
    CHECK(tracker.expire_tap(500'000U).kind == pointer_intent_kind::none);
}

} // namespace
