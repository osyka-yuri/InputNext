#include "source_test_support.hpp"

#include "gameinput/core/discrete_input_tracker.hpp"
#include "gameinput/core/publication_source.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"
#include "input/touch_resolver.hpp"
#include "support/gameinput/system_input_test_support.hpp"

#include <inputnext/device_metadata.hpp>
#include <inputnext/gamepad_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
using namespace inputnext::gameinput_test_support;

[[nodiscard]] input::program pointer_only_program() {
    input::program_builder builder{input::program::identity()};
    builder.set_touchpad_cursor_enabled(true);
    return builder.build().value_or(input::program::identity());
}

[[nodiscard]] native_input_profile pointer_profile() {
    return native_input_profile{
        .history = input_history_path::composite,
        .reason = input_fallback_reason::none,
        .callback_coherent = true,
        .coordinates = touch_coordinate_source::surface,
        .surface_width = 1920U,
        .surface_height = 1080U,
        .transport = physical_transport::usb,
    };
}

[[nodiscard]] input::pointer_contacts_observation empty_contacts(std::uint64_t timestamp) {
    return input::pointer_contacts_observation{
        .status = input::observation_status::observed,
        .complete = true,
        .surface_width = 1920.0,
        .surface_height = 1080.0,
        .source_timestamp = timestamp,
    };
}

[[nodiscard]] input::pointer_contacts_observation one_contact(std::uint64_t timestamp,
    input::touch_contact contact) {
    auto result = empty_contacts(timestamp);
    result.contacts[0U] = contact;
    result.contact_count = 1U;
    return result;
}

[[nodiscard]] reading_parts pointer_read(std::uint64_t qpc,
    input::pointer_contacts_observation contacts,
    std::optional<gamepad_state> pad = std::nullopt) {
    return reading_parts{
        .pad = pad,
        .source_timestamp_us = contacts.source_timestamp,
        .observation_qpc = qpc,
        .pointer_contacts = contacts,
    };
}

} // namespace

TEST_CASE(
    "gameinput.publication.pointer_only_mode_orders_ready_after_baseline_and_tracks_live_motion",
    "[integration][gameinput][publication][pointer]") {
    recording_system_input_sink sink{17U};
    const auto mappings = pointer_only_program();
    const publication_fixture fixture{mappings, pointer_profile(), &sink};
    REQUIRE(fixture.ready());
    CHECK(mappings.touchpad_cursor_enabled());
    CHECK_FALSE(mappings.has_system_routes());
    CHECK_FALSE(mappings.has_touch_routes());
    CHECK(fixture.source->has_pointer_tracker());
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));
    REQUIRE(fixture.source->begin_pointer_generation(
        pointer_generation_seed{.generation = sink.generation, .cut = 100U}));

    const auto baseline = pointer_read(1'010U,
        empty_contacts(101U),
        make_pad(static_cast<button_mask>(gamepad_button::south)));
    REQUIRE(fixture.source->on_callback(baseline) == publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[1U].connection == fixture.connection.target.connection.value);
    CHECK(sink.frames[1U].observation_qpc == 1'010U);
    const auto ordinary = fixture.connection.reader.read();
    REQUIRE(ordinary.has_value());
    CHECK(ordinary->sample.state.buttons == static_cast<button_mask>(gamepad_button::south));

    // Fresh touch-only samples are valid even when they just establish the motion origin.
    CHECK(fixture.source->on_callback(pointer_read(1'020U,
              one_contact(102U, {.id = 9U, .x = 300.0, .y = 200.0, .active = true}))) ==
          publication_outcome::partial_only);
    CHECK(sink.frame_count == 2U);
    CHECK(fixture.source->on_callback(pointer_read(1'030U,
              one_contact(103U, {.id = 9U, .x = 307.0, .y = 197.0, .active = true}))) ==
          publication_outcome::partial_only);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[2U].dx == 7);
    CHECK(sink.frames[2U].dy == -3);
    CHECK(sink.frames[2U].observation_qpc == 1'020U);
    const auto after_motion = fixture.connection.reader.read();
    REQUIRE(after_motion.has_value());
    CHECK(after_motion->sample.revision == ordinary->sample.revision);

    CHECK(fixture.source->on_callback(pointer_read(1'031U,
              one_contact(103U, {.id = 9U, .x = 990.0, .y = 197.0, .active = true}))) ==
          publication_outcome::invalid);
    CHECK(sink.frame_count == 3U);

    // A non-touch callback has no contact observation and cannot be treated as an all-up frame.
    REQUIRE(fixture.source->on_callback(pad_read(make_pad(0U), 104U, 1'040U)) ==
            publication_outcome::published);
    CHECK(sink.frame_count == 3U);
    REQUIRE(fixture.connection.reader.read().has_value());
    CHECK(fixture.connection.reader.read()->sample.state.buttons == 0U);

    fixture.source->set_callback_coverage(false);
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].kind == system_input::frame_kind::pointer_lost);
    CHECK(sink.frames[3U].observation_qpc == 0U);
    CHECK(fixture.source->on_callback(pointer_read(1'050U, empty_contacts(105U))) ==
          publication_outcome::invalid);
    CHECK(sink.frame_count == 4U);

    fixture.source->set_callback_coverage(true);
    CHECK(fixture.source->on_callback(pointer_read(1'060U,
              one_contact(106U, {.id = 9U, .x = 350.0, .y = 200.0, .active = true}))) ==
          publication_outcome::partial_only);
    CHECK(sink.frame_count == 4U);
    CHECK(fixture.source->on_callback(pointer_read(1'070U, empty_contacts(107U))) ==
          publication_outcome::partial_only);
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[4U].kind == system_input::frame_kind::pointer_ready);
    fixture.source->close();
    REQUIRE(sink.frame_count == 7U);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::pointer_lost);
    CHECK(sink.frames[6U].kind == system_input::frame_kind::retire);

    const auto captured = fixture.source->history().snapshot();
    CHECK(captured.input_profile.history == input_history_path::gamepad);
}

TEST_CASE("gameinput.publication.click_loss_releases_the_button_without_losing_pointer_coverage",
    "[integration][gameinput][publication][pointer][mouse]") {
    recording_system_input_sink sink{17U};
    input::program_builder builder{pointer_only_program()};
    REQUIRE(builder.set(input::source::touch_fallback,
        input::route{.kind = input::target_kind::mouse, .mouse = input::mouse_button::left}));
    REQUIRE(builder.set(input::source::swipe_right,
        input::route{.kind = input::target_kind::keyboard, .key = 0x10U}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("Could not build the pointer and mouse button mappings");
        return;
    }
    const publication_fixture fixture{*mappings, pointer_profile(), &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));
    REQUIRE(fixture.source->begin_pointer_generation(
        pointer_generation_seed{.generation = sink.generation, .cut = 100U}));

    const auto read = [](input::pointer_contacts_observation contacts,
                          input::observation_status click_status,
                          bool pressed) {
        auto parts = pointer_read(contacts.source_timestamp * 10U, contacts, gamepad_state{});
        parts.touch = input::touch_observation{.click_status = click_status,
            .click_pressed = pressed,
            .contacts_status = input::observation_status::unsupported,
            .source_timestamp = contacts.source_timestamp};
        return parts;
    };
    using enum input::observation_status;
    REQUIRE(fixture.source->on_callback(read(empty_contacts(101U), observed, false)) ==
            publication_outcome::published);
    REQUIRE(fixture.source->on_callback(
                read(one_contact(102U, {.id = 7U, .x = 300.0, .y = 200.0, .active = true}),
                    observed,
                    true)) == publication_outcome::published);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].active == system_binding_bit(*mappings, input::source::touch_fallback));

    REQUIRE(fixture.source->on_callback(
                read(one_contact(103U, {.id = 7U, .x = 405.0, .y = 198.0, .active = true}),
                    unavailable,
                    false)) == publication_outcome::published);
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[3U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[3U].active == 0U);
    CHECK(sink.frames[4U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[4U].dx == 105);
    CHECK(sink.frames[4U].dy == -2);

    REQUIRE(fixture.source->on_callback(read(empty_contacts(104U), unavailable, false)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 6U);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[5U].gesture == input::system_binding_kind::swipe_right);
    CHECK(sink.frames[5U].tap_token == 0U);
    CHECK(sink.frames[5U].observation_qpc == 1'040U);

    fixture.source->set_callback_coverage(false);
    REQUIRE(sink.frame_count == 8U);
    CHECK(sink.frames[6U].kind == system_input::frame_kind::pointer_lost);
    CHECK(sink.frames[7U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[7U].held == system_input::held_update::drop_touch);
}

TEST_CASE("gameinput.publication.swipe_only_does_not_register_an_unqualified_device",
    "[integration][gameinput][publication][pointer][swipe]") {
    recording_system_input_sink sink{17U};
    input::program_builder builder{input::program::identity()};
    REQUIRE(builder.set(input::source::swipe_left,
        input::route{.kind = input::target_kind::keyboard, .key = 0x10U}));
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());
    auto unqualified = pointer_profile();
    unqualified.transport = physical_transport::bluetooth;
    const publication_fixture fixture{mappings.value_or(input::program::identity()),
        unqualified,
        &sink};
    REQUIRE(fixture.ready());
    CHECK_FALSE(fixture.source->has_pointer_tracker());
    CHECK_FALSE(fixture.source->has_discrete_input_tracker());
    CHECK(sink.frame_count == 0U);
}

TEST_CASE("gameinput.publication.mechanical_click_precedes_drag_cancel_without_contacts",
    "[integration][gameinput][publication][pointer][mouse]") {
    input::program_builder builder{pointer_only_program()};
    const input::route left_click{.kind = input::target_kind::mouse,
        .mouse = input::mouse_button::left};
    REQUIRE(builder.set(input::source::tap, left_click));
    REQUIRE(builder.set(input::source::touch_fallback, left_click));
    builder.set_tap_drag_enabled(true);
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());
    recording_system_input_sink sink{17U};
    const publication_fixture fixture{mappings.value_or(input::program::identity()),
        pointer_profile(),
        &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 17U, .cut = 100U}));
    REQUIRE(fixture.source->begin_pointer_generation({.generation = 17U, .cut = 100U}));

    const auto publish = [&](const std::uint64_t timestamp,
                             const std::optional<input::pointer_contacts_observation> contacts,
                             const bool pressed = false) {
        auto parts = pad_read(gamepad_state{}, timestamp, timestamp * 10U);
        parts.pointer_contacts = contacts;
        parts.touch = input::touch_observation{
            .click_status = input::observation_status::observed,
            .click_pressed = pressed,
            .contacts_status = input::observation_status::unsupported,
            .same_reading = true,
            .source_timestamp = timestamp,
        };
        REQUIRE(fixture.source->on_callback(parts) == publication_outcome::published);
    };
    publish(101'000U, empty_contacts(101'000U));
    publish(110'000U, one_contact(110'000U, {.id = 1U, .x = 300.0, .y = 200.0, .active = true}));
    publish(140'000U, one_contact(140'000U, {.id = 1U, .x = 304.0, .y = 200.0, .active = true}));
    constexpr auto lift_stamp = 180'000U;
    publish(lift_stamp, empty_contacts(lift_stamp));
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].gesture == input::system_binding_kind::tap);
    CHECK(sink.frames[2U].tap_token == lift_stamp);

    publish(240'000U, one_contact(240'000U, {.id = 2U, .x = 303.0, .y = 200.0, .active = true}));
    publish(255'000U, one_contact(255'000U, {.id = 2U, .x = 350.0, .y = 200.0, .active = true}));
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[3U].kind == system_input::frame_kind::drag);
    CHECK(sink.frames[3U].drag == system_input::drag_phase::begin);
    CHECK(sink.frames[3U].tap_token == lift_stamp);
    CHECK(sink.frames[4U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[4U].tap_token == lift_stamp);

    publish(260'000U, std::nullopt, true);
    REQUIRE(sink.frame_count == 7U);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::observation);
    CHECK(
        sink.frames[5U].active == system_binding_bit(mappings.value_or(input::program::identity()),
                                      input::source::touch_fallback));
    CHECK(sink.frames[6U].kind == system_input::frame_kind::drag);
    CHECK(sink.frames[6U].drag == system_input::drag_phase::cancel);
    CHECK(sink.frames[6U].tap_token == lift_stamp);
    CHECK(sink.frames[6U].observation_qpc == 0U);

    publish(264'000U,
        one_contact(264'000U, {.id = 2U, .x = 370.0, .y = 200.0, .active = true}),
        true);
    REQUIRE(sink.frame_count == 8U);
    CHECK(sink.frames[7U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[7U].tap_token == 0U);
}

TEST_CASE("gameinput.publication.drag_cancel_precedes_the_following_swipe_observation",
    "[integration][gameinput][publication][pointer][gesture]") {
    input::program_builder builder{pointer_only_program()};
    REQUIRE(builder.set(input::source::face_bottom,
        input::route{.kind = input::target_kind::keyboard, .key = 0x3bU}));
    REQUIRE(builder.set(input::source::tap,
        input::route{.kind = input::target_kind::mouse, .mouse = input::mouse_button::left}));
    REQUIRE(builder.set(input::source::swipe_right,
        input::route{.kind = input::target_kind::keyboard, .key = 0x10U}));
    builder.set_tap_drag_enabled(true);
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());

    recording_system_input_sink sink{17U};
    const publication_fixture fixture{mappings.value_or(input::program::identity()),
        pointer_profile(),
        &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 17U, .cut = 100U}));
    REQUIRE(fixture.source->begin_pointer_generation({.generation = 17U, .cut = 100U}));

    const auto publish = [&](const std::uint64_t timestamp,
                             const input::pointer_contacts_observation& contacts,
                             const bool pressed = false,
                             const button_mask buttons = 0U) {
        auto parts = pad_read(make_pad(buttons), timestamp, timestamp * 10U);
        parts.pointer_contacts = contacts;
        parts.touch = input::touch_observation{.click_status = input::observation_status::observed,
            .click_pressed = pressed,
            .contacts_status = input::observation_status::unsupported,
            .same_reading = true,
            .source_timestamp = timestamp};
        REQUIRE(fixture.source->on_callback(parts) == publication_outcome::published);
    };

    publish(101'000U, empty_contacts(101'000U));
    publish(110'000U, one_contact(110'000U, {.id = 1U, .x = 300.0, .y = 200.0, .active = true}));
    publish(140'000U, one_contact(140'000U, {.id = 1U, .x = 304.0, .y = 200.0, .active = true}));
    constexpr auto tap_token = 180'000U;
    publish(tap_token, empty_contacts(tap_token));
    publish(240'000U, one_contact(240'000U, {.id = 2U, .x = 303.0, .y = 200.0, .active = true}));
    publish(255'000U, one_contact(255'000U, {.id = 2U, .x = 350.0, .y = 200.0, .active = true}));
    publish(258'000U, one_contact(258'000U, {.id = 2U, .x = 450.0, .y = 200.0, .active = true}));
    const auto before_cancel = sink.frame_count;

    publish(260'000U,
        empty_contacts(260'000U),
        true,
        static_cast<button_mask>(gamepad_button::south));

    REQUIRE(sink.frame_count == before_cancel + 3U);
    const auto& physical = sink.frames[before_cancel];
    CHECK(physical.kind == system_input::frame_kind::observation);
    CHECK(physical.held == system_input::held_update::replace);
    CHECK(physical.active == system_binding_bit(mappings.value_or(input::program::identity()),
                                 input::source::face_bottom));
    CHECK(physical.gesture == input::system_binding_kind::none);

    const auto& cancel = sink.frames[before_cancel + 1U];
    CHECK(cancel.kind == system_input::frame_kind::drag);
    CHECK(cancel.drag == system_input::drag_phase::cancel);
    CHECK(cancel.tap_token == tap_token);

    const auto& swipe = sink.frames[before_cancel + 2U];
    CHECK(swipe.kind == system_input::frame_kind::observation);
    CHECK(swipe.held == system_input::held_update::unchanged);
    CHECK(swipe.gesture == input::system_binding_kind::swipe_right);
    CHECK(swipe.tap_token == 0U);
    CHECK(swipe.observation_qpc == 2'600'000U);
}

TEST_CASE("gameinput.publication.swipe_completion_coalesces_physical_and_wheel_edges",
    "[integration][gameinput][publication][pointer][gesture][wheel]") {
    input::program_builder builder{pointer_only_program()};
    REQUIRE(builder.set(input::source::face_bottom,
        input::route{.kind = input::target_kind::keyboard, .key = 0x1dU}));
    REQUIRE(builder.set(input::source::right_shoulder,
        input::route{.kind = input::target_kind::wheel, .wheel = input::wheel_direction::down}));
    REQUIRE(builder.set(input::source::swipe_right,
        input::route{.kind = input::target_kind::keyboard, .key = 0x3fU}));
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());

    recording_system_input_sink sink{17U};
    const publication_fixture fixture{mappings.value_or(input::program::identity()),
        pointer_profile(),
        &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 17U, .cut = 100U}));
    REQUIRE(fixture.source->begin_pointer_generation({.generation = 17U, .cut = 100U}));

    const auto publish = [&](const std::uint64_t timestamp,
                             const input::pointer_contacts_observation& contacts,
                             const button_mask buttons = 0U) {
        const auto parts = pointer_read(timestamp * 10U, contacts, make_pad(buttons));
        REQUIRE(fixture.source->on_callback(parts) == publication_outcome::published);
    };
    publish(101U, empty_contacts(101U));
    publish(102U, one_contact(102U, {.id = 1U, .x = 300.0, .y = 200.0, .active = true}));
    publish(103U, one_contact(103U, {.id = 1U, .x = 405.0, .y = 200.0, .active = true}));
    const auto before_swipe = sink.frame_count;

    constexpr std::uint64_t completion_time{104U};
    const auto buttons = static_cast<button_mask>(gamepad_button::south) |
                         static_cast<button_mask>(gamepad_button::right_shoulder);
    publish(completion_time, empty_contacts(completion_time), buttons);

    REQUIRE(sink.frame_count == before_swipe + 1U);
    const auto& combined = sink.frames[before_swipe];
    const auto& compiled = mappings.value_or(input::program::identity());
    CHECK(combined.kind == system_input::frame_kind::observation);
    CHECK(combined.held == system_input::held_update::replace);
    CHECK(combined.active == system_binding_bit(compiled, input::source::face_bottom));
    CHECK(combined.wheel_edges == system_binding_bit(compiled, input::source::right_shoulder));
    CHECK(combined.gesture == input::system_binding_kind::swipe_right);
    CHECK(combined.tap_token == 0U);
    CHECK(combined.observation_qpc == completion_time * 10U);
}
