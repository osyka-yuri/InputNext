#pragma once

#include "input/gestures/motion.hpp"
#include "input/gestures/types.hpp"
#include "input/pointer_intent.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <initializer_list>

namespace inputnext::input::gesture_test {

inline constexpr pointer_surface_size surface{.width = 1920U, .height = 1080U};
inline constexpr gesture_zone left_half{.right = 0.5};
inline constexpr gesture_zone right_half{.left = 0.5};

[[nodiscard]] inline gesture_rule mapped(gesture_selector selector, std::uint8_t binding) {
    return {.selector = selector, .effect = {.action_count = 1U, .system_binding_id = binding}};
}

[[nodiscard]] inline touch_contact finger(std::uint64_t id, gesture_point point) {
    return {.id = id, .x = point.x, .y = point.y, .active = true};
}

[[nodiscard]] inline pointer_contacts_observation frame(std::uint64_t timestamp,
    std::initializer_list<touch_contact> contacts = {}) {
    pointer_contacts_observation result{.status = observation_status::observed,
        .complete = true,
        .surface_width = surface.width,
        .surface_height = surface.height,
        .source_timestamp = timestamp,
        .observation_stamp = timestamp * 5U,
        .click_pressed = false};
    for (const auto contact : contacts) {
        result.contacts.at(result.contact_count++) = contact;
    }
    return result;
}

inline void expect_binding(const pointer_intent& intent, std::uint8_t binding) {
    REQUIRE(intent.kind == pointer_intent_kind::mapped_gesture);
    CHECK(intent.binding_id == binding);
    CHECK(intent.tap_token == 0U);
}

inline void start(pointer_tracker& tracker) {
    tracker.reset(1U);
    REQUIRE(tracker.observe(frame(2U)).kind == pointer_intent_kind::ready);
}

} // namespace inputnext::input::gesture_test
