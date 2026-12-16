#include "tracker_test_support.hpp"

#include "input/gestures/types.hpp"
#include "input/pointer_intent.hpp"
#include "input/pointer_tracker.hpp"

#include <catch2/catch_get_random_seed.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <random>
#include <utility>

namespace {

using namespace inputnext::input;
using namespace inputnext::input::gesture_test;

enum class interruption : std::uint8_t {
    none,
    changed_id,
    duplicate_id,
    invalid_count,
    missing_click,
    pressed_click,
    reset,
};

void interrupt_contacts(pointer_tracker& tracker,
    pointer_contacts_observation& reading,
    const interruption fault) {
    switch (fault) {
    case interruption::changed_id:
        reading.contacts[0].id += 2U;
        break;
    case interruption::duplicate_id:
        reading.contact_count = 2U;
        reading.contacts[1] = reading.contacts[0];
        break;
    case interruption::invalid_count:
        reading.contact_count = reading.contacts.size() + 1U;
        break;
    case interruption::missing_click:
        reading.click_pressed.reset();
        break;
    case interruption::pressed_click:
        reading.click_pressed = true;
        break;
    case interruption::reset:
        tracker.reset(reading.source_timestamp);
        break;
    case interruption::none:
        break;
    }
}

[[nodiscard]] bool cancels_swipe(const interruption fault, const bool pair) {
    // Only two-finger swipes require an uninterrupted released click.
    // Single swipes retain the independent mechanical click assignment.
    if (fault == interruption::missing_click || fault == interruption::pressed_click) {
        return pair;
    }
    return fault != interruption::none;
}

TEST_CASE("input.gesture_randomized_contacts_respect_cancellation_and_emit_at_most_once",
    "[unit][input][pointer][gesture][property]") {
    constexpr auto swipe = gesture_type::swipe_right;
    const std::array rules{mapped({.gesture = swipe, .zone = left_half}, 1U),
        mapped({.gesture = swipe, .zone = right_half}, 2U),
        mapped({.gesture = swipe, .zone = left_half, .fingers = 2U}, 3U),
        mapped({.gesture = swipe, .zone = right_half, .fingers = 2U}, 4U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .gestures = rules}};
    start(tracker);
    std::minstd_rand random{Catch::getSeed()};
    constexpr std::array faults{interruption::changed_id,
        interruption::duplicate_id,
        interruption::invalid_count,
        interruption::missing_click,
        interruption::pressed_click,
        interruption::reset};
    std::uint64_t time{10U};
    // Interleave valid swipes with corrupted ones on the same tracker so
    // every cancellation must leave the next episode usable.
    for (unsigned trial{}; trial < 512U; ++trial) {
        const auto fault =
            trial % 2U == 0U ? interruption::none : faults.at(random() % faults.size());
        const auto binding = static_cast<std::uint8_t>(1U + (random() % rules.size()));
        const bool pair = binding > 2U;
        const bool right = binding % 2U == 0U;
        const auto origin = (right ? 1100.0 : 740.0) + (random() % 160U);
        const auto height = 200.0 + (random() % 600U);
        const std::uint64_t identifier = 1U + (random() % 20'000U);
        const auto steps = 3U + (random() % 15U);
        const auto interrupt_at = 1U + (random() % steps);
        CAPTURE(trial, pair, right, interrupt_at, fault);
        for (unsigned step{}; step <= steps; ++step) {
            const auto center = origin + (320.0 * step / steps);
            auto reading = frame(time++, {finger(identifier, {.x = center, .y = height})});
            if (pair) {
                reading.contacts[1] = finger(identifier + 1U, {.x = center, .y = height + 150.0});
                reading.contact_count = 2U;
                if (random() % 2U != 0U) {
                    std::swap(reading.contacts[0], reading.contacts[1]);
                }
            }
            if (step == interrupt_at) {
                interrupt_contacts(tracker, reading, fault);
            }
            const auto kind = tracker.observe(reading).kind;
            CHECK((kind == pointer_intent_kind::none || kind == pointer_intent_kind::lost));
        }
        const auto lift = tracker.observe(frame(time++));
        if (!cancels_swipe(fault, pair)) {
            expect_binding(lift, binding);
        } else {
            CHECK((
                lift.kind == pointer_intent_kind::ready || lift.kind == pointer_intent_kind::none));
        }
        CHECK(tracker.observe(frame(time++)).kind == pointer_intent_kind::none);
    }
}

TEST_CASE("input.gesture_pair_rotation_survives_reordered_contacts_and_staggered_lift",
    "[unit][input][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::rotate_cw, .fingers = 2U}, 1U),
        mapped({.gesture = gesture_type::rotate_ccw, .fingers = 2U}, 2U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .gestures = rules}};
    start(tracker);
    std::uint64_t time{10U};
    for (const auto sign : {1, -1}) {
        for (int step = 0; step <= 20; ++step) {
            const auto angle = static_cast<double>(step * sign) * std::numbers::pi / 18.0;
            const auto x = 100.0 * std::cos(angle);
            const auto y = 100.0 * std::sin(angle);
            const auto first = finger(7U, {.x = 600.0 - x, .y = 300.0 - y});
            const auto second = finger(9U, {.x = 600.0 + x, .y = 300.0 + y});
            const auto reading =
                step % 2 == 0 ? frame(time, {first, second}) : frame(time, {second, first});
            CHECK(tracker.observe(reading).kind == pointer_intent_kind::none);
            ++time;
        }
        static_cast<void>(tracker.observe(frame(time++, {finger(7U, {.x = 50.0, .y = 60.0})})));
        expect_binding(tracker.observe(frame(time++)), sign > 0 ? 1U : 2U);
        CHECK(tracker.observe(frame(time++)).kind == pointer_intent_kind::none);
    }
}

// Cross the center line while the top contact briefly leaves the pad.
// The original zone and logical finger order must outlive the native slots.
[[nodiscard]] auto edge_turn(const int direction) {
    std::array<pointer_contacts_observation, 17U> frames{};
    for (std::size_t index{}; index < frames.size(); ++index) {
        const double offset = static_cast<double>(index) - 8.0;
        const double angle = offset * static_cast<double>(direction) * std::numbers::pi / 36.0;
        const double dx = 500.0 * std::sin(angle);
        const double dy = 500.0 * std::cos(angle);
        const double center_x = 960.0 + (offset * 6.0);
        const auto anchor = finger(1U, {.x = center_x - dx, .y = 540.0 + dy});
        const auto other = finger(index < 10U ? 2U : 3U, {.x = center_x + dx, .y = 540.0 - dy});
        const auto stamp = 10U + (index * 50'000U);
        if (index > 6U && index < 10U) {
            frames.at(index) = frame(stamp, {anchor});
        } else {
            frames.at(index) =
                index % 2U == 0U ? frame(stamp, {other, anchor}) : frame(stamp, {anchor, other});
        }
    }
    return frames;
}

TEST_CASE("input.gesture_rotation_recovers_one_edge_contact_at_the_inclusive_deadline",
    "[unit][input][pointer][gesture]") {
    const std::array rules{
        mapped({.gesture = gesture_type::rotate_cw, .zone = left_half, .fingers = 2U}, 1U),
        mapped({.gesture = gesture_type::rotate_ccw, .zone = left_half, .fingers = 2U}, 2U),
        mapped({.gesture = gesture_type::rotate_cw, .zone = right_half, .fingers = 2U}, 3U),
        mapped({.gesture = gesture_type::rotate_ccw, .zone = right_half, .fingers = 2U}, 4U),
    };
    for (const int direction : {1, -1}) {
        pointer_tracker tracker{surface,
            {.cursor_enabled = false, .swipe_directions = {}, .gestures = rules}};
        start(tracker);
        auto readings = edge_turn(direction);
        for (auto& reading : readings) {
            if (direction < 0 && reading.contact_count == 2U) {
                std::swap(reading.contacts[0U], reading.contacts[1U]);
            }
            CHECK(tracker.observe(reading).kind == pointer_intent_kind::none);
        }
        expect_binding(tracker.observe(frame(850'010U)), direction > 0 ? 1U : 2U);
        CHECK(tracker.observe(frame(850'011U)).kind == pointer_intent_kind::none);
    }
}

TEST_CASE("input.gesture_rotation_rejects_ambiguous_edge_returns",
    "[unit][input][pointer][gesture]") {
    const std::array rules{
        mapped({.gesture = gesture_type::rotate_cw, .fingers = 2U}, 1U),
        mapped({.gesture = gesture_type::pinch_in, .fingers = 2U}, 2U),
        mapped({.gesture = gesture_type::swipe_right, .fingers = 2U}, 3U),
    };
    pointer_tracker tracker{surface,
        {.cursor_enabled = false,
            .swipe_directions = {},
            .two_finger_tap_enabled = true,
            .gestures = rules}};
    start(tracker);
    auto readings = edge_turn(1);
    auto& returning = readings[10U].contacts[0U];
    SECTION("late by one microsecond") {
        ++readings[10U].source_timestamp;
    }
    SECTION("missing click state") {
        readings[8U].click_pressed.reset();
    }
    SECTION("physical click") {
        readings[8U].click_pressed = true;
    }
    SECTION("anchor changes identity") {
        readings[8U].contacts[0U].id = 5U;
    }
    SECTION("both contacts change identity") {
        readings[10U].contacts[1U].id = 5U;
    }
    SECTION("contact count exceeds the surface limit") {
        readings[8U].contact_count = 3U;
    }
    SECTION("same lifted identity") {
        returning.id = 2U;
    }
    SECTION("different edge") {
        returning.y = 1040.0;
    }
    SECTION("interior return") {
        returning.y = 145.0;
    }
    SECTION("no observed gap") {
        for (const auto index : {7U, 8U, 9U}) {
            readings[index].source_timestamp = readings[6U].source_timestamp;
        }
    }
    SECTION("unassigned rotation direction") {
        readings = edge_turn(-1);
    }
    SECTION("second interruption") {
        readings[11U].contact_count = 1U;
        readings[12U].contacts[0U].id = 4U;
    }
    for (const auto& reading : readings) {
        const auto intent = tracker.observe(reading);
        CHECK(
            (intent.kind == pointer_intent_kind::none || intent.kind == pointer_intent_kind::lost));
    }
    const auto lift = tracker.observe(frame(850'010U));
    CHECK((lift.kind == pointer_intent_kind::ready || lift.kind == pointer_intent_kind::none));
}

TEST_CASE("input.gesture_pair_rotation_forgets_peak_separation_only_on_a_new_pair",
    "[unit][input][pointer][gesture]") {
    const std::array rules{mapped({.gesture = gesture_type::rotate_cw, .fingers = 2U}, 1U)};
    pointer_tracker tracker{surface,
        {.cursor_enabled = false, .swipe_directions = {}, .gestures = rules}};
    start(tracker);
    std::uint64_t time{10U};
    const auto turn = [&](double radius) {
        const auto sample = [&](double offset_x, double offset_y) {
            return tracker.observe(frame(time++,
                {finger(1U, {.x = 600.0 - offset_x, .y = 300.0 - offset_y}),
                    finger(2U, {.x = 600.0 + offset_x, .y = 300.0 + offset_y})}));
        };
        CHECK(sample(100.0, 0.0).kind == pointer_intent_kind::none);
        CHECK(sample(0.8 * radius, 0.6 * radius).kind == pointer_intent_kind::none);
        CHECK(sample(60.0, 80.0).kind == pointer_intent_kind::none);
        CHECK(sample(0.0, 100.0).kind == pointer_intent_kind::none);
        return tracker.observe(frame(time++));
    };
    CHECK(turn(150.0).kind == pointer_intent_kind::none);
    expect_binding(turn(105.0), 1U);
    CHECK(turn(50.0).kind == pointer_intent_kind::none);
    expect_binding(turn(100.0), 1U);
}

} // namespace
