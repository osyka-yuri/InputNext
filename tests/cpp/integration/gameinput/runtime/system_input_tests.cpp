#include "history_test_support.hpp"
#include "test_support.hpp"

#include "gameinput/input_profile.hpp"
#include "gameinput/native/port.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/gyro_settings.hpp"
#include "input/gyro_velocity.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
#include "input/sources.hpp"
#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"
#include "input/touch_resolver.hpp"
#include "support/gameinput/system_input_test_support.hpp"
#include <inputnext/device_identity.hpp>
#include <inputnext/device_metadata.hpp>
#include <inputnext/gameinput_runtime.hpp>
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
using namespace inputnext::gameinput_test_support;

constexpr std::uint64_t face_bottom_binding_bit{1U};

enum class pointer_mode : std::uint8_t { cursor, swipe, scroll };

TEST_CASE("gameinput.runtime.system_input_grant_forces_fresh_quiet_baseline_and_tracks_live_edges",
    "[gameinput][runtime][keyboard][integration]") {
    recording_system_input_sink sink{7U};
    runtime_fixture fixture{keyboard_face_bottom_program(), &sink};
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.native->set_history_source_timestamp(1'000U);
    fixture.native->set_current(device,
        native_reading_lane::gamepad,
        pad_parts(test_pad(static_cast<button_mask>(gamepad_button::south)), 400U, 4'000U));
    fixture.connect(device);
    fixture.maintain();

    REQUIRE(fixture.connection_count() == 1U);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[0U].generation == 7U);
    CHECK(sink.frames[0U].connection == fixture.connection().target.connection.value);
    CHECK(sink.frames[0U].active == 0U);
    const auto ordinary = fixture.connection().reader.read();
    REQUIRE(ordinary.has_value());
    CHECK(ordinary->sample.revision == 1U);

    fixture.native->publish(device, pad_parts(test_pad(0U), 1'001U, 4'001U));
    CHECK(sink.frame_count == 1U);
    fixture.native->publish(device,
        pad_parts(test_pad(static_cast<button_mask>(gamepad_button::south)), 1'002U, 4'002U));
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[sink.frame_count - 1U].active == face_bottom_binding_bit);
    fixture.native->publish(device, pad_parts(test_pad(0U), 1'003U, 4'003U));
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[sink.frame_count - 1U].active == 0U);

    sink.generation = 0U;
    fixture.runtime->maintain(fixture.now + std::chrono::milliseconds{4});
    sink.generation = 8U;
    fixture.native->set_history_source_timestamp(1'100U);
    fixture.runtime->maintain(fixture.now + std::chrono::milliseconds{8});
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[sink.frame_count - 1U].generation == 8U);
    CHECK(sink.reset_count == 0U);

    fixture.native->emit(device, native_device_event::disconnected);
    fixture.runtime->maintain(fixture.now + std::chrono::milliseconds{12});
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::retire);
    CHECK(sink.frames[sink.frame_count - 1U].generation == 8U);
}

TEST_CASE("gameinput.runtime.keyboard_polling_fallback_observes_release_after_baseline",
    "[gameinput][runtime][keyboard][integration]") {
    recording_system_input_sink sink{7U};
    runtime_fixture fixture{keyboard_face_bottom_program(), &sink};
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.native->set_history_source_timestamp(1'000U);
    fixture.native->set_current(device,
        native_reading_lane::gamepad,
        pad_parts(test_pad(static_cast<button_mask>(gamepad_button::south)), 400U, 4'000U));
    fixture.native->fail_next_reading_registrations(1U);
    fixture.connect(device);
    fixture.maintain();

    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::baseline);
    CHECK(fixture.connection().health == connection_health::polling_fallback);

    fixture.native->set_current(device,
        native_reading_lane::gamepad,
        pad_parts(test_pad(0U), 1'001U, 4'001U));
    fixture.runtime->maintain(fixture.now);
    CHECK(sink.frame_count == 1U);

    fixture.native->set_current(device,
        native_reading_lane::gamepad,
        pad_parts(test_pad(static_cast<button_mask>(gamepad_button::south)), 1'002U, 4'002U));
    fixture.runtime->maintain(fixture.now + std::chrono::milliseconds{4});
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[sink.frame_count - 1U].active == face_bottom_binding_bit);
}

TEST_CASE("gameinput.runtime.chord_history_reads_committed_frames_without_live_side_effects",
    "[gameinput][runtime][history][chord][integration]") {
    constexpr auto from_bit = [](const input::source source) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(source);
    };
    const auto builder = std::make_unique<input::program_builder>(input::program::defaults());
    constexpr auto chord_members =
        from_bit(input::source::left_shoulder) | from_bit(input::source::dpad_up);
    constexpr std::array chord_actions{
        input::route{.kind = input::target_kind::button, .button = gamepad_button::east},
        input::route{.kind = input::target_kind::keyboard, .key = 0x3fU},
    };
    REQUIRE(builder->add_chord(chord_members, chord_actions));
    const auto program = builder->build();
    if (!program.has_value()) {
        FAIL("The mixed chord compiles");
        return;
    }
    const auto& compiled = *program;
    recording_system_input_sink sink{7U};
    runtime_fixture fixture{compiled, &sink};
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.native->set_history_source_timestamp(1'000U);
    fixture.native->configure_history(std::make_shared<native_history_script>());
    fixture.native->set_input_profile(device,
        native_input_profile{.history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true});
    fixture.native->set_current(device,
        native_reading_lane::gamepad,
        pad_parts(test_pad(0U), 400U, 4'000U));
    fixture.connect(device);
    fixture.maintain();

    const auto target = fixture.connection().target;
    const auto reader = fixture.runtime->open_history(target, fixture.now);
    REQUIRE(reader.has_value());
    const auto baseline_domain = [&] {
        const auto baseline = fixture.runtime->read_history(*reader, fixture.now);
        REQUIRE(baseline.count == 1U);
        CHECK(baseline.source == history_source_kind::callback_capture);
        return baseline.domain;
    }();

    constexpr auto left_shoulder = static_cast<button_mask>(gamepad_button::left_shoulder);
    constexpr auto full = left_shoulder | static_cast<button_mask>(gamepad_button::dpad_up);
    const auto publish = [&](const button_mask buttons, const std::uint64_t timestamp) {
        fixture.native->publish(device, pad_parts(test_pad(buttons), timestamp, timestamp * 10U));
    };
    publish(left_shoulder, 1'001U);
    publish(full, 1'002U);
    publish(left_shoulder, 1'003U);
    publish(0U, 1'004U);
    publish(left_shoulder, 1'005U);
    REQUIRE(sink.frame_count == 3U);
    const auto chord_binding = system_chord_binding_bit(compiled, 0U);
    CHECK(sink.frames[1U].active == chord_binding);
    CHECK(sink.frames[2U].active == 0U);
    const auto before = fixture.connection().reader.read();
    REQUIRE(before.has_value());

    const auto history = fixture.runtime->read_history(*reader, fixture.now);
    REQUIRE(history.count == 5U);
    CHECK(!history.failure.has_value());
    CHECK(history.domain == baseline_domain);
    CHECK(history.records[0U].sample.state.buttons == left_shoulder);
    CHECK(history.records[1U].sample.source_timestamp_us == 1'002U);
    CHECK((history.records[1U].sample.state.buttons &
              static_cast<button_mask>(gamepad_button::east)) != 0U);
    CHECK(history.records[2U].sample.source_timestamp_us == 1'003U);
    CHECK(history.records[2U].sample.state.buttons == 0U);
    CHECK(history.records[4U].sample.state.buttons == left_shoulder);
    const auto remaining = [&] {
        return fixture.runtime->read_history(*reader, fixture.now).count;
    };
    CHECK(remaining() == 0U);

    const auto after = fixture.connection().reader.read();
    REQUIRE(after.has_value());
    CHECK(after->sample == before->sample);
    CHECK(sink.frame_count == 3U);
    CHECK(sink.reset_count == 0U);
    CHECK(fixture.runtime->close_history(*reader).has_value());
}

TEST_CASE("gameinput.runtime.pointer_skips_partial_registration_and_rearms_after_owner_retirement",
    "[gameinput][runtime][pointer][integration]") {
    const auto mode = GENERATE(pointer_mode::cursor, pointer_mode::swipe, pointer_mode::scroll);
    CAPTURE(mode);
    input::program_builder builder{input::program::identity()};
    switch (mode) {
    case pointer_mode::cursor:
        builder.set_touchpad_cursor_enabled(true);
        break;
    case pointer_mode::swipe:
        REQUIRE(builder.set(input::source::swipe_right,
            input::route{.kind = input::target_kind::mouse, .mouse = input::mouse_button::middle}));
        break;
    case pointer_mode::scroll:
        builder.set_touchpad_scroll_enabled(true);
        break;
    }
    const auto program = builder.build();
    REQUIRE(program.has_value());
    recording_system_input_sink sink{7U};
    runtime_fixture fixture{program.value_or(input::program::identity()), &sink};
    REQUIRE(fixture.start().has_value());
    const auto first = handle(fixture.device_memory[0U]);
    const auto second = handle(fixture.device_memory[1U]);
    const native_input_profile profile{
        .history = input_history_path::composite,
        .reason = input_fallback_reason::none,
        .callback_coherent = true,
        .coordinates = touch_coordinate_source::surface,
        .surface_width = 1920U,
        .surface_height = 1080U,
        .transport = physical_transport::usb,
    };
    fixture.native->set_history_source_timestamp(1'000U);
    fixture.native->fail_next_reading_registration_with_partial_token();
    fixture.native->set_input_profile(first, profile);
    fixture.native->set_input_profile(second, profile);
    for (const auto device : {first, second}) {
        fixture.native->set_current(device,
            native_reading_lane::gamepad,
            pad_parts(test_pad(0U), 400U, 4'000U));
    }
    fixture.connect(first);
    fixture.maintain();
    REQUIRE(fixture.native->has_active_reading(first));
    const auto first_id = fixture.connection().target.connection;
    fixture.connect(second);
    fixture.maintain();
    REQUIRE(fixture.connection_count() == 2U);
    const auto second_id = fixture.connection(1U).target.connection;
    REQUIRE(second_id.value > first_id.value);

    const auto neutral = [](std::uint64_t timestamp) {
        return reading_parts{
            .source_timestamp_us = timestamp,
            .observation_qpc = timestamp * 4U,
            .touch = input::touch_observation{.click_status = input::observation_status::observed,
                .same_reading = true,
                .source_timestamp = timestamp},
            .pointer_contacts =
                input::pointer_contacts_observation{
                    .status = input::observation_status::observed,
                    .complete = true,
                    .surface_width = 1920.0,
                    .surface_height = 1080.0,
                    .source_timestamp = timestamp,
                },
        };
    };
    const auto stroke = [&neutral, mode](std::uint64_t timestamp, double position_x) {
        auto parts = neutral(timestamp);
        parts.pointer_contacts->contacts[0U] =
            input::touch_contact{.id = 1U, .x = position_x, .y = 400.0, .active = true};
        parts.pointer_contacts->contact_count = 1U;
        if (mode == pointer_mode::scroll) {
            parts.pointer_contacts->contacts[1U] =
                input::touch_contact{.id = 2U, .x = position_x + 220.0, .y = 410.0, .active = true};
            parts.pointer_contacts->contact_count = 2U;
        }
        return parts;
    };
    const auto publish_stroke = [&](const native_device_handle device, const std::uint64_t start) {
        fixture.native->publish(device, stroke(start, 400.0));
        fixture.native->publish(device,
            stroke(start + 1U, mode == pointer_mode::scroll ? 740.0 : 520.0));
        fixture.native->publish(device, neutral(start + 2U));
    };
    const auto check_selected_stroke = [&](const native_device_handle device,
                                           const std::uint64_t start,
                                           const connection_id connection) {
        const auto before = sink.frame_count;
        publish_stroke(device, start);
        REQUIRE(sink.frame_count == before + 1U);
        const auto& action = sink.frames[before];
        CHECK(action.connection == connection.value);
        switch (mode) {
        case pointer_mode::swipe:
            CHECK(action.kind == system_input::frame_kind::observation);
            CHECK(action.gesture == input::system_binding_kind::swipe_right);
            CHECK(action.tap_token == 0U);
            CHECK(action.observation_qpc == (start + 2U) * 4U);
            break;
        case pointer_mode::cursor:
            CHECK(action.kind == system_input::frame_kind::move);
            CHECK(action.dx == 120);
            CHECK(action.dy == 0);
            CHECK(action.observation_qpc == start * 4U);
            break;
        case pointer_mode::scroll:
            CHECK(action.kind == system_input::frame_kind::scroll);
            CHECK(action.axis == system_input::wheel_axis::horizontal);
            CHECK(action.scroll_steps == -1);
            CHECK(action.observation_qpc == start * 4U);
            break;
        }
    };
    const auto baselines = sink.frame_count;
    fixture.native->publish(first, neutral(1'001U));
    CHECK(sink.frame_count == baselines);
    fixture.native->publish(second, neutral(1'001U));
    REQUIRE(sink.frame_count == baselines + 1U);
    CHECK(sink.frames[baselines].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[baselines].connection == second_id.value);

    publish_stroke(first, 1'002U);
    CHECK(sink.frame_count == baselines + 1U);
    check_selected_stroke(second, 1'002U, second_id);

    fixture.native->emit(second, native_device_event::disconnected);
    fixture.native->set_history_source_timestamp(2'000U);
    fixture.now += std::chrono::seconds{1};
    fixture.maintain();
    fixture.now += std::chrono::seconds{1};
    fixture.maintain();
    REQUIRE(fixture.native->has_active_reading(first));
    fixture.maintain();
    REQUIRE(sink.frame_count == baselines + 4U);
    CHECK(sink.frames[baselines + 2U].kind == system_input::frame_kind::pointer_lost);
    CHECK(sink.frames[baselines + 3U].kind == system_input::frame_kind::retire);
    CHECK(sink.frames[baselines + 3U].connection == second_id.value);

    fixture.native->publish(first, neutral(1'999U));
    CHECK(sink.frame_count == baselines + 4U);
    fixture.native->publish(first, neutral(2'001U));
    REQUIRE(sink.frame_count == baselines + 5U);
    CHECK(sink.frames[baselines + 4U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[baselines + 4U].connection == first_id.value);
    check_selected_stroke(first, 2'002U, first_id);
}

TEST_CASE("gameinput.runtime.pointer_reselects_lowest_owner_on_direct_generation_change",
    "[gameinput][runtime][pointer][integration]") {
    input::program_builder builder{input::program::identity()};
    builder.set_touchpad_cursor_enabled(true);
    const auto program = builder.build();
    REQUIRE(program.has_value());
    recording_system_input_sink sink{7U};
    runtime_fixture fixture{program.value_or(input::program::identity()), &sink};
    REQUIRE(fixture.start().has_value());
    const auto first = handle(fixture.device_memory[0U]);
    const auto second = handle(fixture.device_memory[1U]);
    const native_input_profile profile{
        .history = input_history_path::composite,
        .reason = input_fallback_reason::none,
        .callback_coherent = true,
        .coordinates = touch_coordinate_source::surface,
        .surface_width = 1920U,
        .surface_height = 1080U,
        .transport = physical_transport::usb,
    };
    fixture.native->set_history_source_timestamp(1'000U);
    fixture.native->fail_next_reading_registration_with_partial_token();
    fixture.native->set_input_profile(first, profile);
    fixture.native->set_input_profile(second, profile);
    for (const auto device : {first, second}) {
        fixture.native->set_current(device,
            native_reading_lane::gamepad,
            pad_parts(test_pad(0U), 400U, 4'000U));
    }
    fixture.connect(first);
    fixture.maintain();
    const auto first_id = fixture.connection().target.connection.value;
    fixture.connect(second);
    fixture.maintain();
    REQUIRE(fixture.connection_count() == 2U);

    const auto neutral = [](const std::uint64_t timestamp) {
        return reading_parts{
            .source_timestamp_us = timestamp,
            .observation_qpc = timestamp * 4U,
            .pointer_contacts =
                input::pointer_contacts_observation{
                    .status = input::observation_status::observed,
                    .complete = true,
                    .surface_width = 1920.0,
                    .surface_height = 1080.0,
                    .source_timestamp = timestamp,
                },
        };
    };

    const auto initial_frames = sink.frame_count;
    fixture.native->publish(first, neutral(1'001U));
    CHECK(sink.frame_count == initial_frames);
    fixture.native->publish(second, neutral(1'001U));
    REQUIRE(sink.frame_count == initial_frames + 1U);
    CHECK(sink.frames[initial_frames].kind == system_input::frame_kind::pointer_ready);
    const auto second_id = sink.frames[initial_frames].connection;
    CHECK(second_id > first_id);

    // The low-ID source becomes eligible again, but the current grant keeps its owner pinned.
    fixture.now += std::chrono::seconds{1};
    fixture.maintain();
    fixture.now += std::chrono::seconds{1};
    fixture.maintain();
    CHECK(fixture.native->reading_registration_attempts == 3U);
    REQUIRE(fixture.native->has_active_reading(first));
    const auto same_grant_frames = sink.frame_count;
    fixture.native->publish(first, neutral(1'002U));
    CHECK(sink.frame_count == same_grant_frames);

    // Skip grant zero: the first observed generation change must select the lower ID.
    sink.generation = 8U;
    fixture.native->set_history_source_timestamp(2'000U);
    fixture.maintain();
    const auto new_generation_frames = sink.frame_count;
    fixture.native->publish(first, neutral(2'001U));
    REQUIRE(sink.frame_count == new_generation_frames + 1U);
    CHECK(sink.frames[new_generation_frames].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[new_generation_frames].connection == first_id);
}

TEST_CASE("gameinput.runtime.gyro_acquires_only_a_qualified_connection_in_the_current_grant",
    "[gameinput][runtime][pointer][integration][gyro]") {
    const auto builder = std::make_unique<input::program_builder>();
    builder->set_gyro(input::gyro_settings{.enabled = true});
    const auto program = builder->build();
    if (!program) {
        FAIL("Expected the gyro settings to compile");
        return;
    }
    recording_system_input_sink sink{7U};
    runtime_fixture fixture{*program, &sink};
    REQUIRE(fixture.start().has_value());
    const auto other = handle(fixture.device_memory[0U]);
    const auto supported = handle(fixture.device_memory[1U]);
    fixture.native->set_input_profile(supported, {.gyro_capable = true});
    fixture.native->set_history_source_timestamp(1'000U);
    for (const auto device : {other, supported}) {
        fixture.native->set_current(device,
            native_reading_lane::gamepad,
            pad_parts(gamepad_state{}, 400U, 4'000U));
        fixture.connect(device);
        fixture.maintain();
    }
    REQUIRE(fixture.connection_count() == 2U);
    REQUIRE(sink.frame_count == 1U);
    REQUIRE(sink.frames[0U].kind == system_input::frame_kind::baseline);
    const auto selected_connection = sink.frames[0U].connection;

    const auto publish_gyro =
        [&](native_device_handle device, std::uint64_t timestamp, float held) {
            fixture.native->publish(device,
                reading_parts{.pad = gamepad_state{.left_trigger = held},
                    .source_timestamp_us = timestamp,
                    .observation_qpc = timestamp * 10U,
                    .gyro = input::gyro_velocity{.y = 2.0F}});
        };
    publish_gyro(other, 2'000U, 0.0F);
    publish_gyro(other, 3'000U, 1.0F);
    CHECK(!fixture.runtime->gyro_aim_active());
    publish_gyro(supported, 2'000U, 0.0F);
    publish_gyro(supported, 2'500U, 0.49F);
    CHECK(!fixture.runtime->gyro_aim_active());
    publish_gyro(supported, 3'000U, 0.5F);
    CHECK(fixture.runtime->gyro_aim_active());
    publish_gyro(supported, 13'000U, 1.0F);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[2U].connection == selected_connection);

    sink.generation = 0U;
    CHECK(!fixture.runtime->gyro_aim_active());
    fixture.maintain();
    publish_gyro(supported, 23'000U, 1.0F);
    CHECK(sink.frame_count == 3U);

    sink.generation = 8U;
    fixture.native->set_history_source_timestamp(24'000U);
    fixture.maintain();
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].kind == system_input::frame_kind::baseline);
    publish_gyro(supported, 25'000U, 1.0F);
    publish_gyro(supported, 35'000U, 1.0F);
    CHECK(!fixture.runtime->gyro_aim_active());
    CHECK(sink.frame_count == 4U);
    publish_gyro(supported, 36'000U, 0.0F);
    publish_gyro(supported, 37'000U, 1.0F);
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[4U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[4U].generation == 8U);
    CHECK(fixture.runtime->gyro_aim_active());

    fixture.native->emit(supported, native_device_event::disconnected);
    fixture.maintain();
    CHECK(!fixture.runtime->gyro_aim_active());
    REQUIRE(sink.frame_count == 7U);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::pointer_lost);
    CHECK(sink.frames[6U].kind == system_input::frame_kind::retire);
    CHECK(sink.frames[6U].connection == selected_connection);

    fixture.native->set_history_source_timestamp(40'000U);
    fixture.native->set_current(supported,
        native_reading_lane::gamepad,
        pad_parts(gamepad_state{.left_trigger = 1.0F}, 39'000U, 390'000U));
    fixture.connect(supported);
    fixture.maintain();
    REQUIRE(sink.frame_count == 8U);
    CHECK(sink.frames[7U].kind == system_input::frame_kind::baseline);
    const auto replacement_connection = sink.frames[7U].connection;
    CHECK(replacement_connection != selected_connection);
    publish_gyro(supported, 41'000U, 1.0F);
    CHECK(sink.frame_count == 8U);
    publish_gyro(supported, 42'000U, 0.0F);
    publish_gyro(supported, 43'000U, 1.0F);
    REQUIRE(sink.frame_count == 9U);
    CHECK(sink.frames[8U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[8U].connection == replacement_connection);
    CHECK(fixture.runtime->gyro_aim_active());
    publish_gyro(supported, 44'000U, 0.0F);
    CHECK(!fixture.runtime->gyro_aim_active());
}

TEST_CASE("gameinput.runtime.maintenance_expires_gyro_without_any_more_callbacks",
    "[gameinput][runtime][pointer][integration][gyro]") {
    const bool sensor_started = GENERATE(false, true);
    CAPTURE(sensor_started);
    input::program_builder builder;
    builder.set_gyro(input::gyro_settings{.enabled = true});
    const auto program = builder.build();
    REQUIRE(program.has_value());
    recording_system_input_sink sink{7U};
    runtime_fixture fixture{program.value_or(input::program::identity()), &sink};
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.native->set_input_profile(device, {.gyro_capable = true});
    fixture.native->set_history_source_timestamp(1'000U);
    fixture.native->set_current(device,
        native_reading_lane::gamepad,
        pad_parts(gamepad_state{}, 400U, 4'000U));
    fixture.connect(device);
    fixture.maintain();
    const auto send = [&](std::uint64_t timestamp, float trigger, bool sensor) {
        auto parts = pad_parts(gamepad_state{.left_trigger = trigger}, timestamp, timestamp * 10U);
        if (sensor) {
            parts.gyro = input::gyro_velocity{.y = 2.0F};
        }
        fixture.native->publish(device, parts);
    };
    send(2'000U, 0.0F, false);
    send(3'000U, 1.0F, sensor_started);
    CHECK(fixture.runtime->gyro_aim_active() == sensor_started);
    const auto initial_frames = sensor_started ? 2U : 1U;
    REQUIRE(sink.frame_count == initial_frames);

    const auto boundary = sensor_started ? 53'000U : 153'000U;
    fixture.native->set_history_source_timestamp(boundary);
    fixture.maintain();
    CHECK(fixture.runtime->gyro_aim_active() == sensor_started);
    REQUIRE(sink.frame_count == initial_frames);
    fixture.native->set_history_source_timestamp(boundary + 1U);
    fixture.maintain();
    fixture.maintain();
    const auto after_loss = sensor_started ? 3U : 1U;
    CHECK(!fixture.runtime->gyro_aim_active());
    REQUIRE(sink.frame_count == after_loss);
    if (sensor_started) {
        CHECK(sink.frames[2U].kind == system_input::frame_kind::pointer_lost);
        CHECK(sink.frames[2U].connection == sink.frames[1U].connection);
    }
    send(200'000U, 1.0F, true);
    send(210'000U, 1.0F, true);
    CHECK(!fixture.runtime->gyro_aim_active());
    CHECK(sink.frame_count == after_loss);
    send(220'000U, 0.0F, false);
    send(230'000U, 1.0F, true);
    send(240'000U, 1.0F, true);
    REQUIRE(sink.frame_count == after_loss + 2U);
    CHECK(sink.frames[after_loss].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[after_loss + 1U].kind == system_input::frame_kind::move);
    REQUIRE(fixture.runtime->gyro_aim_active());

    // Focus may return with a new grant before maintenance sees the revocation.
    sink.generation = 8U;
    CHECK(!fixture.runtime->gyro_aim_active());
    CHECK(sink.frame_count == after_loss + 2U);
}

TEST_CASE("gameinput.runtime.mixed_pointer_prefers_gyro_at_fresh_selection_and_keeps_its_owner",
    "[gameinput][runtime][pointer][integration][gyro]") {
    const bool touch_first = GENERATE(false, true);
    CAPTURE(touch_first);
    input::program_builder builder{input::program::identity()};
    builder.set_touchpad_cursor_enabled(true);
    builder.set_gyro(input::gyro_settings{.enabled = true,
        .activation = input::source::right_trigger,
        .threshold = 0.75});
    const auto program = builder.build();
    REQUIRE(program.has_value());
    recording_system_input_sink sink{7U};
    runtime_fixture fixture{program.value_or(input::program::identity()), &sink};
    REQUIRE(fixture.start().has_value());
    const auto first = handle(fixture.device_memory[0U]);
    const auto second = handle(fixture.device_memory[1U]);
    const auto touch = touch_first ? first : second;
    const auto gyro = touch_first ? second : first;
    const native_input_profile touch_profile{.callback_coherent = true,
        .coordinates = touch_coordinate_source::surface,
        .surface_width = 1920U,
        .surface_height = 1080U,
        .transport = physical_transport::usb};
    fixture.native->set_input_profile(touch, touch_profile);
    fixture.native->set_input_profile(gyro, {.gyro_capable = true});
    fixture.native->set_history_source_timestamp(1'000U);
    for (const auto device : {first, second}) {
        fixture.native->set_current(device,
            native_reading_lane::gamepad,
            pad_parts(gamepad_state{}, 400U, 4'000U));
    }

    const auto publish_touch_neutral = [&](std::uint64_t timestamp) {
        fixture.native->publish(touch,
            reading_parts{.source_timestamp_us = timestamp,
                .observation_qpc = timestamp * 10U,
                .pointer_contacts = input::pointer_contacts_observation{
                    .status = input::observation_status::observed,
                    .complete = true,
                    .surface_width = 1920.0,
                    .surface_height = 1080.0,
                    .source_timestamp = timestamp,
                }});
    };
    const auto publish_gyro = [&](std::uint64_t timestamp, float trigger) {
        fixture.native->publish(gyro,
            reading_parts{.pad = gamepad_state{.right_trigger = trigger},
                .source_timestamp_us = timestamp,
                .observation_qpc = timestamp * 10U,
                .gyro = input::gyro_velocity{.y = 2.0F}});
    };

    fixture.connect(first);
    fixture.maintain();
    const auto first_id = fixture.connection().target.connection.value;
    if (touch_first) {
        const auto before_touch = sink.frame_count;
        publish_touch_neutral(1'001U);
        REQUIRE(sink.frame_count == before_touch + 1U);
        CHECK(sink.frames[before_touch].kind == system_input::frame_kind::pointer_ready);
        CHECK(sink.frames[before_touch].connection == first_id);
    }
    fixture.connect(second);
    fixture.maintain();
    REQUIRE(fixture.connection_count() == 2U);
    const auto gyro_id = touch_first ? fixture.connection(1U).target.connection.value : first_id;
    if (touch_first) {
        // A new device leaves the current grant's touch owner in place.
        const auto before_gyro = sink.frame_count;
        publish_gyro(1'002U, 0.0F);
        publish_gyro(1'003U, 1.0F);
        CHECK(sink.frame_count == before_gyro);
        CHECK(!fixture.runtime->gyro_aim_active());
    }

    sink.generation = 8U;
    fixture.native->set_history_source_timestamp(2'000U);
    fixture.maintain();
    const auto baselines = sink.frame_count;
    publish_touch_neutral(2'001U);
    CHECK(sink.frame_count == baselines);
    publish_gyro(2'001U, 0.0F);
    publish_gyro(2'002U, 0.74F);
    CHECK(!fixture.runtime->gyro_aim_active());
    publish_gyro(2'003U, 0.75F);
    CHECK(fixture.runtime->gyro_aim_active());
    publish_gyro(12'002U, 1.0F);
    REQUIRE(sink.frame_count == baselines + 2U);
    CHECK(sink.frames[baselines].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[baselines].connection == gyro_id);
    CHECK(sink.frames[baselines + 1U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[baselines + 1U].connection == gyro_id);
}

} // namespace
