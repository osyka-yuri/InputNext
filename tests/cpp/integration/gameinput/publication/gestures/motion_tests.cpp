#include "../pointer_test_support.hpp"
#include "../source_test_support.hpp"
#include "test_support.hpp"

#include "gameinput/core/publication_source.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/gestures/types.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"
#include "support/gameinput/system_input_test_support.hpp"
#include "support/values/required_value.hpp"

#include <inputnext/gamepad_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
using namespace inputnext::gameinput_test_support;
using inputnext::test::required_value;

[[nodiscard]] std::optional<input::program> modified_swipe_program() {
    input::program_builder builder{input::program::identity()};
    const std::array base_route{input::route{.kind = input::target_kind::keyboard, .key = 0x10U}};
    const std::array modifier_route{
        input::route{.kind = input::target_kind::keyboard, .key = 0x22U}};
    const input::gesture_selector modified_swipe{
        .gesture = input::gesture_type::swipe_right,
        .modifiers = static_cast<std::uint32_t>(gamepad_button::south),
    };
    if (!builder.set(input::source::swipe_right, base_route) ||
        !builder.add_gesture(modified_swipe, std::span<const input::route>{modifier_route})) {
        return std::nullopt;
    }
    return builder.build();
}

TEST_CASE("gameinput.publication.profile_gesture_latches_origin_zone_and_modifiers",
    "[integration][gameinput][publication][pointer][gesture]") {
    input::program_builder builder{input::program::identity()};
    const input::route physical_route{.kind = input::target_kind::keyboard, .key = 0x3bU};
    const input::route legacy_swipe_route{.kind = input::target_kind::keyboard, .key = 0x10U};
    REQUIRE(builder.set(input::source::face_bottom, physical_route));
    REQUIRE(builder.set(input::source::swipe_right, legacy_swipe_route));

    const input::gesture_selector modified_left_swipe{
        .gesture = input::gesture_type::swipe_right,
        .zone = {.left = 0.0, .top = 0.0, .right = 0.5, .bottom = 1.0},
        .modifiers = static_cast<std::uint32_t>(gamepad_button::south),
    };
    const std::array modified_swipe_route{
        input::route{.kind = input::target_kind::keyboard, .key = 0x22U}};
    REQUIRE(builder.add_gesture(modified_left_swipe,
        std::span<const input::route>{modified_swipe_route}));
    const auto mappings = required_value(builder.build());

    const auto custom_index = gesture_index(mappings);
    CHECK(custom_index > required_value(mappings.system_binding_id(input::source::face_bottom)));
    CHECK(custom_index > required_value(mappings.system_binding_id(input::source::swipe_right)));
    const auto custom_kind = input::indexed_gesture_kind(custom_index);

    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);
    const auto before_swipe = sink.frame_count;
    REQUIRE(publish_gesture_read(fixture,
                one_contact(102U, {.id = 1U, .x = 400.0, .y = 200.0}),
                make_pad(static_cast<button_mask>(gamepad_button::south))) ==
            publication_outcome::published);
    REQUIRE(
        publish_gesture_read(fixture, one_contact(103U, {.id = 1U, .x = 1'100.0, .y = 200.0})) ==
        publication_outcome::published);
    REQUIRE(
        publish_gesture_read(fixture, one_contact(104U, {.id = 1U, .x = 1'300.0, .y = 200.0})) ==
        publication_outcome::published);
    constexpr std::uint64_t modified_lift{105U};
    REQUIRE(publish_gesture_read(fixture, empty_contacts(modified_lift)) ==
            publication_outcome::published);

    REQUIRE(sink.frame_count == before_swipe + 3U);
    const auto physical_press = sink.frames[before_swipe];
    CHECK(physical_press.kind == system_input::frame_kind::observation);
    CHECK(physical_press.active == system_binding_bit(mappings, input::source::face_bottom));
    const auto physical_release = sink.frames[before_swipe + 1U];
    CHECK(physical_release.kind == system_input::frame_kind::observation);
    CHECK(physical_release.active == 0U);
    const auto& modified_pulse = sink.frames[before_swipe + 2U];
    CHECK(modified_pulse.kind == system_input::frame_kind::observation);
    CHECK(modified_pulse.gesture == custom_kind);
    CHECK(modified_pulse.observation_qpc == modified_lift * 10U);
    CHECK(modified_pulse.tap_token == 0U);
    CHECK(modified_pulse.held == system_input::held_update::unchanged);

    // A bare swipe from the same origin has no modifier match and uses its legacy route.
    REQUIRE(publish_gesture_read(fixture, one_contact(106U, {.id = 2U, .x = 400.0, .y = 200.0})) ==
            publication_outcome::published);
    REQUIRE(
        publish_gesture_read(fixture, one_contact(107U, {.id = 2U, .x = 1'100.0, .y = 200.0})) ==
        publication_outcome::published);
    REQUIRE(
        publish_gesture_read(fixture, one_contact(108U, {.id = 2U, .x = 1'300.0, .y = 200.0})) ==
        publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture, empty_contacts(109U)) == publication_outcome::published);
    REQUIRE(sink.frame_count == before_swipe + 4U);
    CHECK(sink.frames[before_swipe + 3U].gesture == input::system_binding_kind::swipe_right);
    CHECK(sink.frames[before_swipe + 3U].tap_token == 0U);
}

TEST_CASE("gameinput.publication.held_modifier_survives_touch_only_callback_reads",
    "[integration][gameinput][publication][pointer][gesture]") {
    const auto mappings = required_value(modified_swipe_program());
    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);
    const auto before_swipe = sink.frame_count;

    // The button is reported once, then later GameInput callbacks carry only touch.
    REQUIRE(publish_gesture_read(fixture,
                empty_contacts(102U),
                make_pad(static_cast<button_mask>(gamepad_button::south))) ==
            publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture,
                one_contact(103U, {.id = 1U, .x = 400.0, .y = 200.0}),
                std::nullopt) == publication_outcome::partial_only);
    REQUIRE(publish_gesture_read(fixture,
                one_contact(104U, {.id = 1U, .x = 1'100.0, .y = 200.0}),
                std::nullopt) == publication_outcome::partial_only);
    REQUIRE(publish_gesture_read(fixture,
                one_contact(105U, {.id = 1U, .x = 1'300.0, .y = 200.0}),
                std::nullopt) == publication_outcome::partial_only);
    REQUIRE(publish_gesture_read(fixture, empty_contacts(106U), std::nullopt) ==
            publication_outcome::partial_only);

    const auto custom_kind = input::indexed_gesture_kind(gesture_index(mappings));
    CHECK(count_gesture(sink, custom_kind, before_swipe) == 1U);
    CHECK(count_gesture(sink, input::system_binding_kind::swipe_right, before_swipe) == 0U);
}

TEST_CASE("gameinput.publication.touch_only_callback_uses_the_latest_pad_modifier_state",
    "[integration][gameinput][publication][pointer][gesture]") {
    const auto mappings = required_value(modified_swipe_program());
    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);
    const auto before_swipe = sink.frame_count;

    REQUIRE(publish_gesture_read(fixture,
                empty_contacts(102U),
                make_pad(static_cast<button_mask>(gamepad_button::south))) ==
            publication_outcome::published);
    SECTION("a separate callback releases the modifier") {
        REQUIRE(
            publish_gesture_read(fixture, empty_contacts(103U)) == publication_outcome::published);
    }
    SECTION("a rejected pad invalidates its earlier level") {
        const reading_parts invalid{
            .pad = make_pad(~supported_button_mask),
            .source_timestamp_us = 103U,
            .observation_qpc = 1'030U,
        };
        REQUIRE(fixture.source->on_callback(invalid) == publication_outcome::invalid);
    }
    SECTION("a newer pad cannot select a modifier for an older contact") {
        const reading_parts newer{
            .pad = make_pad(static_cast<button_mask>(gamepad_button::south)),
            .source_timestamp_us = 105U,
            .observation_qpc = 1'050U,
        };
        REQUIRE(fixture.source->on_callback(newer) == publication_outcome::published);
    }
    SECTION("coverage loss discards the previous modifier") {
        fixture.source->set_callback_coverage(false);
        fixture.source->set_callback_coverage(true);
        REQUIRE(publish_gesture_read(fixture, empty_contacts(103U), std::nullopt) ==
                publication_outcome::partial_only);
    }
    SECTION("a private generation seed supersedes the old published pad") {
        fixture.source->revoke_system_input_generation();
        sink.generation = 18U;
        REQUIRE(fixture.source->begin_system_input_generation(
            {.generation = sink.generation, .cut = 102U}));
        fixture.source->seed_system_input(fixture.source->before_system_input_seed(),
            pointer_read(1'020U, empty_contacts(102U), make_pad(0U)));
        REQUIRE(fixture.source->system_input_baseline_established());
        REQUIRE(fixture.source->service_pointer_clock(
            {.generation = sink.generation, .timestamp_us = 102U}));
        REQUIRE(publish_gesture_read(fixture, empty_contacts(103U), std::nullopt) ==
                publication_outcome::partial_only);
    }
    REQUIRE(publish_gesture_read(fixture,
                one_contact(104U, {.id = 1U, .x = 400.0, .y = 200.0}),
                std::nullopt) == publication_outcome::partial_only);
    REQUIRE(publish_gesture_read(fixture,
                one_contact(105U, {.id = 1U, .x = 1'100.0, .y = 200.0}),
                std::nullopt) == publication_outcome::partial_only);
    REQUIRE(publish_gesture_read(fixture,
                one_contact(106U, {.id = 1U, .x = 1'300.0, .y = 200.0}),
                std::nullopt) == publication_outcome::partial_only);
    REQUIRE(publish_gesture_read(fixture, empty_contacts(107U), std::nullopt) ==
            publication_outcome::partial_only);

    CHECK(count_gesture(sink, input::indexed_gesture_kind(gesture_index(mappings)), before_swipe) ==
          0U);
    CHECK(count_gesture(sink, input::system_binding_kind::swipe_right, before_swipe) == 1U);
}

TEST_CASE("gameinput.publication.recovered_rotation_pulses_only_on_lift_in_its_generation",
    "[integration][gameinput][publication][pointer][gesture]") {
    input::program_builder builder{input::program::identity()};
    const std::array routes{input::route{.kind = input::target_kind::keyboard, .key = 0x32U}};
    REQUIRE(builder.add_gesture({.gesture = input::gesture_type::rotate_cw, .fingers = 2U},
        std::span<const input::route>{routes}));
    const auto mappings = required_value(builder.build());
    const auto kind = input::indexed_gesture_kind(gesture_index(mappings));

    for (const bool restart : {false, true}) {
        recording_system_input_sink sink{17U};
        publication_fixture fixture{mappings, pointer_profile(), &sink};
        start_gestures(fixture);
        std::uint64_t stamp{101U};
        for (int degrees = -30; degrees <= 30; degrees += 5) {
            stamp += 10'000U;
            const double angle = static_cast<double>(degrees) * std::numbers::pi / 180.0;
            const double dx = 880.0 * std::cos(angle);
            const double dy = 880.0 * std::sin(angle);
            auto contacts = one_contact(stamp, {.id = 1U, .x = 960.0 + dx, .y = 540.0 + dy});
            if (std::abs(degrees) >= 10) {
                contacts.contacts[1U] = {.id = degrees < 0 ? 2U : 3U,
                    .x = 960.0 - dx,
                    .y = 540.0 - dy,
                    .active = true};
                contacts.contact_count = 2U;
            }
            REQUIRE(publish_gesture_read(fixture, contacts) == publication_outcome::published);
            if (restart && degrees == 0) {
                fixture.source->revoke_system_input_generation();
                ++sink.generation;
                REQUIRE(fixture.source->begin_system_input_generation(
                    {.generation = sink.generation, .cut = stamp}));
                REQUIRE(fixture.source->service_pointer_clock(
                    {.generation = sink.generation, .timestamp_us = stamp}));
            }
        }
        REQUIRE_FALSE(has_gesture(sink, kind));
        stamp += 10'000U;
        REQUIRE(
            publish_gesture_read(fixture, empty_contacts(stamp)) == publication_outcome::published);
        if (restart) {
            CHECK_FALSE(has_gesture(sink, kind));
        } else {
            REQUIRE(count_gesture(sink, kind) == 1U);
            const auto& pulse = sink.frames[sink.frame_count - 1U];
            CHECK(pulse.gesture == kind);
            CHECK(pulse.observation_qpc == stamp * 10U);
            CHECK(pulse.generation == sink.generation);
            CHECK(pulse.held == system_input::held_update::unchanged);
        }
    }
}

TEST_CASE("gameinput.publication.exclusive_profile_swipe_keeps_cursor_available_elsewhere",
    "[integration][gameinput][publication][pointer][gesture]") {
    input::program_builder builder{input::program::identity()};
    builder.set_touchpad_cursor_enabled(true);
    builder.set_swipe_settings(input::gesture_motion_settings{.minimum_distance = 80U,
        .long_distance = 400U,
        .exclusive = true});
    const input::gesture_selector left_swipe{
        .gesture = input::gesture_type::swipe_right,
        .zone = {.left = 0.0, .top = 0.0, .right = 0.5, .bottom = 1.0},
    };
    const std::array swipe_route{input::route{.kind = input::target_kind::keyboard, .key = 0x23U}};
    REQUIRE(builder.add_gesture(left_swipe, std::span<const input::route>{swipe_route}));
    const auto mappings = required_value(builder.build());
    const auto custom_kind = input::indexed_gesture_kind(gesture_index(mappings));

    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);

    const auto before_exclusive_swipe = sink.frame_count;
    REQUIRE(publish_gesture_read(fixture, one_contact(102U, {.id = 1U, .x = 300.0, .y = 200.0})) ==
            publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture, one_contact(103U, {.id = 1U, .x = 500.0, .y = 200.0})) ==
            publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture, one_contact(104U, {.id = 1U, .x = 700.0, .y = 200.0})) ==
            publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture, empty_contacts(105U)) == publication_outcome::published);

    CHECK(count_gesture(sink, custom_kind, before_exclusive_swipe) == 1U);
    for (std::size_t index = before_exclusive_swipe; index < sink.frame_count; ++index) {
        CHECK(sink.frames[index].kind != system_input::frame_kind::move);
    }

    const auto before_cursor_swipe = sink.frame_count;
    REQUIRE(
        publish_gesture_read(fixture, one_contact(106U, {.id = 2U, .x = 1'200.0, .y = 200.0})) ==
        publication_outcome::published);
    REQUIRE(
        publish_gesture_read(fixture, one_contact(107U, {.id = 2U, .x = 1'300.0, .y = 200.0})) ==
        publication_outcome::published);
    REQUIRE(
        publish_gesture_read(fixture, one_contact(108U, {.id = 2U, .x = 1'400.0, .y = 200.0})) ==
        publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture, empty_contacts(109U)) == publication_outcome::published);
    std::size_t cursor_moves{};
    for (std::size_t index = before_cursor_swipe; index < sink.frame_count; ++index) {
        cursor_moves += sink.frames[index].kind == system_input::frame_kind::move ? 1U : 0U;
    }
    CHECK(cursor_moves > 0U);
}

} // namespace
