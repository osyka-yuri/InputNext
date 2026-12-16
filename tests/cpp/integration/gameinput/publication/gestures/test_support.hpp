#pragma once

#include "../pointer_test_support.hpp"
#include "../source_test_support.hpp"

#include "gameinput/core/publication_source.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "support/gameinput/system_input_test_support.hpp"
#include "support/values/required_value.hpp"

#include <inputnext/gamepad_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>

namespace inputnext::gameinput_test_support {

[[nodiscard]] inline gameinput_detail::publication_outcome publish_gesture_read(
    publication_fixture& fixture,
    const input::pointer_contacts_observation& contacts,
    const std::optional<gamepad_state>& pad = make_pad(0U),
    const std::optional<bool> click_pressed = false) {
    auto parts = pointer_read(contacts.source_timestamp * 10U, contacts, pad);
    if (click_pressed.has_value()) {
        parts.touch =
            observed_click(click_pressed.value_or(false), contacts.source_timestamp, true);
    }
    return fixture.source->on_callback(parts);
}

[[nodiscard]] inline std::uint8_t gesture_index(const input::program& mappings) {
    REQUIRE(mappings.gestures().size() == 1U);
    return test::required_value(mappings.gestures().front().effect.system_binding_id);
}

inline void start_gestures(publication_fixture& fixture) {
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 17U, .cut = 100U}));
    REQUIRE(fixture.source->service_pointer_clock({.generation = 17U, .timestamp_us = 100U}));
    REQUIRE(publish_gesture_read(fixture, empty_contacts(101U)) ==
            gameinput_detail::publication_outcome::published);
}

[[nodiscard]] inline std::size_t count_gesture(const recording_system_input_sink& sink,
    const input::system_binding_kind gesture,
    const std::size_t first_frame = 0U) {
    std::size_t count{};
    for (std::size_t index = first_frame; index < sink.frame_count; ++index) {
        count += sink.frames[index].gesture == gesture ? 1U : 0U;
    }
    return count;
}

[[nodiscard]] inline bool has_gesture(const recording_system_input_sink& sink,
    const input::system_binding_kind gesture,
    const std::size_t first_frame = 0U) {
    return count_gesture(sink, gesture, first_frame) != 0U;
}

} // namespace inputnext::gameinput_test_support
