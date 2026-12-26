#include "source_test_support.hpp"

#include "gameinput/core/publication_source.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/gyro_settings.hpp"
#include "input/gyro_velocity.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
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

[[nodiscard]] input::program gyro_program(bool with_touchpad = false) {
    input::program_builder builder{input::program::identity()};
    REQUIRE(builder.set(input::source::left_trigger, input::route{}));
    builder.set_gyro(input::gyro_settings{.enabled = true});
    builder.set_touchpad_cursor_enabled(with_touchpad);
    return builder.build().value_or(input::program::identity());
}

[[nodiscard]] native_input_profile gyro_touch_profile() {
    return {.history = input_history_path::composite,
        .reason = input_fallback_reason::none,
        .callback_coherent = true,
        .coordinates = touch_coordinate_source::surface,
        .surface_width = 1920U,
        .surface_height = 1080U,
        .transport = physical_transport::usb,
        .gyro_capable = true};
}

void begin_generation(publication_source& source, std::uint64_t generation, std::uint64_t cut) {
    REQUIRE(source.begin_system_input_generation({.generation = generation, .cut = cut}));
    REQUIRE(source.service_pointer_clock({.generation = generation, .timestamp_us = cut}));
}

[[nodiscard]] reading_parts gyro_read(std::uint64_t timestamp,
    std::optional<gamepad_state> pad = std::nullopt) {
    return {.pad = pad,
        .source_timestamp_us = timestamp,
        .observation_qpc = timestamp * 10U,
        .gyro = input::gyro_velocity{.x = -2.0F, .y = -4.0F}};
}

[[nodiscard]] reading_parts pad_only(std::uint64_t timestamp, float trigger) {
    return pad_read(gamepad_state{.left_trigger = trigger}, timestamp, timestamp * 10U);
}

[[nodiscard]] reading_parts contact_read(std::uint64_t timestamp, std::optional<double> pos_x) {
    input::pointer_contacts_observation contact{
        .status = input::observation_status::observed,
        .complete = true,
        .surface_width = 1920.0,
        .surface_height = 1080.0,
        .source_timestamp = timestamp,
    };
    if (pos_x.has_value()) {
        contact.contact_count = 1U;
        contact.contacts[0U] = {.id = 1U, .x = *pos_x, .y = 100.0, .active = true};
    }
    return {.source_timestamp_us = timestamp,
        .observation_qpc = timestamp * 10U,
        .pointer_contacts = contact};
}

} // namespace

TEST_CASE("gameinput.publication.gyro_uses_physical_activation_and_quiet_generation_baselines",
    "[integration][gameinput][publication][gyro]") {
    recording_system_input_sink sink{17U};
    const publication_fixture fixture{gyro_program(), {.gyro_capable = true}, &sink};
    REQUIRE(fixture.ready());
    auto& source = *fixture.source;
    begin_generation(source, sink.generation, 1'000U);

    CHECK(source.on_callback(pad_only(2'000U, 1.0F)) == publication_outcome::published);
    static_cast<void>(source.on_callback(gyro_read(3'000U)));
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);

    CHECK(source.on_callback(pad_only(4'000U, 0.0F)) == publication_outcome::published);
    REQUIRE(source.on_callback(gyro_read(6'000U, gamepad_state{.left_trigger = 1.0F})) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::pointer_ready);
    const auto before = fixture.connection.reader.read();
    REQUIRE(before.has_value());
    CHECK(before->sample.state.left_trigger == 0.0F);

    REQUIRE(source.on_callback(gyro_read(16'000U)) == publication_outcome::partial_only);
    REQUIRE(sink.frame_count == 3U);
    const auto move = sink.frames[2U];
    CHECK(move.kind == system_input::frame_kind::move);
    CHECK(move.connection == fixture.connection.target.connection.value);
    CHECK(move.generation == sink.generation);
    CHECK(move.tap_token == 0U);
    CHECK(move.dx > 0);
    CHECK(move.dy > 0);
    CHECK(move.observation_qpc == 60'000U);
    const auto after = fixture.connection.reader.read();
    REQUIRE(after.has_value());
    CHECK(after->sample.revision == before->sample.revision);

    // Motion keeps flowing without repeated L2 readings, with sensor freshness on the sink.
    for (std::uint64_t time = 26'000U; time <= 126'000U; time += 10'000U) {
        const auto next = sink.frame_count;
        REQUIRE(source.on_callback(gyro_read(time)) == publication_outcome::partial_only);
        REQUIRE(sink.frame_count == next + 1U);
        CHECK(sink.frames[next].kind == system_input::frame_kind::move);
        CHECK(sink.frames[next].observation_qpc == (time - 10'000U) * 10U);
    }

    // A separate physical release can share the sensor timestamp.
    const auto before_release = sink.frame_count;
    CHECK(source.on_callback(pad_only(126'000U, 0.0F)) == publication_outcome::published);
    REQUIRE(sink.frame_count == before_release + 1U);
    CHECK(sink.frames[before_release].kind == system_input::frame_kind::pointer_lost);
    static_cast<void>(source.on_callback(gyro_read(136'000U)));
    CHECK(sink.frame_count == before_release + 1U);

    source.revoke_system_input_generation();
    sink.generation = 18U;
    begin_generation(source, sink.generation, 150'000U);
    CHECK(source.on_callback(pad_only(151'000U, 1.0F)) == publication_outcome::published);
    static_cast<void>(source.on_callback(gyro_read(161'000U)));
    REQUIRE(sink.frame_count == before_release + 2U);
    CHECK(sink.frames[before_release + 1U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[before_release + 1U].generation == 18U);
}

TEST_CASE("gameinput.publication.gyro_cancels_touch_motion_then_restores_from_neutral",
    "[integration][gameinput][publication][gyro]") {
    recording_system_input_sink sink{17U};
    const publication_fixture fixture{gyro_program(true), gyro_touch_profile(), &sink};
    REQUIRE(fixture.ready());
    auto& source = *fixture.source;
    begin_generation(source, sink.generation, 1'000U);

    CHECK(source.on_callback(pad_only(2'000U, 0.0F)) == publication_outcome::published);
    CHECK(source.on_callback(contact_read(3'000U, std::nullopt)) ==
          publication_outcome::partial_only);
    CHECK(source.on_callback(contact_read(4'000U, 100.0)) == publication_outcome::partial_only);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::pointer_ready);

    CHECK(source.on_callback(gyro_read(5'000U, gamepad_state{.left_trigger = 1.0F})) ==
          publication_outcome::published);
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::pointer_lost);
    CHECK(sink.frames[3U].kind == system_input::frame_kind::pointer_ready);
    static_cast<void>(source.on_callback(contact_read(6'000U, 400.0)));
    CHECK(sink.frame_count == 4U);
    CHECK(source.on_callback(gyro_read(15'000U)) == publication_outcome::partial_only);
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[4U].kind == system_input::frame_kind::move);

    CHECK(source.on_callback(pad_only(16'000U, 0.0F)) == publication_outcome::published);
    REQUIRE(sink.frame_count == 6U);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::pointer_lost);
    static_cast<void>(source.on_callback(contact_read(17'000U, 500.0)));
    CHECK(sink.frame_count == 6U);
    CHECK(source.on_callback(contact_read(18'000U, std::nullopt)) ==
          publication_outcome::partial_only);
    REQUIRE(sink.frame_count == 7U);
    CHECK(sink.frames[6U].kind == system_input::frame_kind::pointer_ready);
    CHECK(source.on_callback(contact_read(19'000U, 100.0)) == publication_outcome::partial_only);
    CHECK(source.on_callback(contact_read(20'000U, 110.0)) == publication_outcome::partial_only);
    REQUIRE(sink.frame_count == 8U);
    CHECK(sink.frames[7U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[7U].dx == 10);
}

TEST_CASE("gameinput.publication.silent_gyro_returns_the_pointer_to_fresh_neutral_touch",
    "[integration][gameinput][publication][gyro][pointer]") {
    recording_system_input_sink sink{17U};
    const publication_fixture fixture{gyro_program(true), gyro_touch_profile(), &sink};
    REQUIRE(fixture.ready());
    auto& source = *fixture.source;
    begin_generation(source, sink.generation, 1'000U);
    const auto send = [&](const reading_parts& parts) {
        static_cast<void>(source.on_callback(parts));
    };
    const gamepad_state held{.left_trigger = 1.0F};
    send(pad_only(2'000U, 0.0F));
    send(gyro_read(3'000U, held));
    send(gyro_read(13'000U));
    REQUIRE(sink.frame_count == 3U);
    REQUIRE(source.needs_pointer_clock(sink.generation));

    SECTION("maintenance closes the stream and rejects delayed touch and activation") {
        CHECK_FALSE(source.service_pointer_clock({.generation = 16U, .timestamp_us = 100'000U}));
        REQUIRE(
            source.service_pointer_clock({.generation = sink.generation, .timestamp_us = 9'000U}));
        REQUIRE(sink.frame_count == 3U);
        REQUIRE(source.service_pointer_clock(
            {.generation = sink.generation, .timestamp_us = 100'000U}));
        send(contact_read(99'999U, std::nullopt));
        send(pad_only(99'999U, 0.0F));
        send(gyro_read(101'000U, held));
    }
    SECTION("touch reports continue before the next maintenance pass") {
        send(contact_read(100'000U, 90.0));
    }
    send(contact_read(102'000U, 120.0));
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].kind == system_input::frame_kind::pointer_lost);
    CHECK_FALSE(source.needs_pointer_clock(sink.generation));
    send(contact_read(103'000U, std::nullopt));
    send(contact_read(104'000U, 100.0));
    send(contact_read(105'000U, 110.0));
    REQUIRE(sink.frame_count == 6U);
    CHECK(sink.frames[4U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[5U].dx == 10);
}

TEST_CASE("gameinput.publication.gyro_takeover_preserves_click_and_ends_drag",
    "[integration][gameinput][publication][gyro][pointer]") {
    input::program_builder builder{gyro_program(true)};
    const input::route click{.kind = input::target_kind::mouse, .mouse = input::mouse_button::left};
    REQUIRE(builder.set(input::source::tap, click));
    REQUIRE(builder.set(input::source::touch_fallback, click));
    builder.set_tap_drag_enabled(true);
    const auto program = builder.build();
    if (!program) {
        FAIL("Expected tap drag and mechanical clicks to coexist with gyro");
        return;
    }
    recording_system_input_sink sink{17U};
    const publication_fixture fixture{*program, gyro_touch_profile(), &sink};
    REQUIRE(fixture.ready());
    auto& source = *fixture.source;
    begin_generation(source, sink.generation, 100U);

    const auto publish = [&](std::uint64_t timestamp,
                             std::optional<double> pos_x,
                             float trigger = 0.0F,
                             bool pressed = false) {
        auto parts = touch_pad_read(pressed, timestamp, timestamp * 10U, true);
        parts.pad->left_trigger = trigger;
        parts.pointer_contacts = contact_read(timestamp, pos_x).pointer_contacts;
        parts.gyro = input::gyro_velocity{.y = 2.0F};
        REQUIRE(source.on_callback(parts) == publication_outcome::published);
    };
    publish(101'000U, std::nullopt);
    publish(110'000U, 300.0);
    publish(140'000U, 304.0);
    publish(180'000U, std::nullopt);
    publish(240'000U, 303.0);
    publish(255'000U, 350.0);
    REQUIRE(sink.frame_count == 5U);
    REQUIRE(sink.frames[3U].drag == system_input::drag_phase::begin);
    REQUIRE(sink.frames[4U].tap_token != 0U);

    // The mechanical click and the gyro activation arrive in the same callback.
    publish(260'000U, 350.0, 1.0F, true);
    REQUIRE(sink.frame_count == 8U);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[5U].active == system_binding_bit(*program, input::source::touch_fallback));
    CHECK(sink.frames[6U].kind == system_input::frame_kind::pointer_lost);
    CHECK(sink.frames[7U].kind == system_input::frame_kind::pointer_ready);
    publish(270'000U, 450.0, 1.0F);
    REQUIRE(sink.frame_count == 10U);
    CHECK(sink.frames[8U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[8U].active == 0U);
    CHECK(sink.frames[9U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[9U].tap_token == 0U);
    CHECK(sink.frames[9U].dx < 0);
}

TEST_CASE("gameinput.publication.gyro_rejects_stale_touch_after_a_delayed_release",
    "[integration][gameinput][publication][gyro][pointer]") {
    recording_system_input_sink sink{17U};
    const publication_fixture fixture{gyro_program(true), gyro_touch_profile(), &sink};
    REQUIRE(fixture.ready());
    auto& source = *fixture.source;
    begin_generation(source, sink.generation, 100U);

    REQUIRE(source.on_callback(pad_only(1'000U, 0.0F)) == publication_outcome::published);
    REQUIRE(source.on_callback(gyro_read(2'000U, gamepad_state{.left_trigger = 1.0F})) ==
            publication_outcome::published);
    REQUIRE(source.on_callback(gyro_read(14'000U)) == publication_outcome::partial_only);

    // The release follows the last pad update but predates the most recent gyro sample.
    auto release = pad_only(5'000U, 0.0F);
    release.observation_qpc = 150'000U;
    REQUIRE(source.on_callback(release) == publication_outcome::published);
    const auto after_release = sink.frame_count;
    REQUIRE(after_release > 0U);
    REQUIRE(sink.frames[after_release - 1U].kind == system_input::frame_kind::pointer_lost);

    auto qpc = release.observation_qpc;
    const auto touch = [&](std::uint64_t timestamp, std::optional<double> pos_x) {
        auto parts = contact_read(timestamp, pos_x);
        parts.observation_qpc = ++qpc;
        static_cast<void>(source.on_callback(parts));
    };
    touch(6'000U, std::nullopt);
    touch(7'000U, 100.0);
    touch(8'000U, 155.0);
    touch(14'000U, std::nullopt);
    touch(15'000U, 155.0);
    CHECK(sink.frame_count == after_release);

    touch(16'000U, std::nullopt);
    touch(17'000U, 100.0);
    touch(18'000U, 125.0);
    REQUIRE(sink.frame_count == after_release + 2U);
    CHECK(sink.frames[after_release].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[after_release + 1U].kind == system_input::frame_kind::move);
    CHECK(sink.frames[after_release + 1U].dx == 25);
}

TEST_CASE("gameinput.publication.failed_gyro_reading_requires_neutral_before_resuming",
    "[integration][gameinput][publication][gyro]") {
    recording_system_input_sink sink{17U};
    const publication_fixture fixture{gyro_program(), {.gyro_capable = true}, &sink};
    REQUIRE(fixture.ready());
    auto& source = *fixture.source;
    begin_generation(source, sink.generation, 1'000U);
    const gamepad_state held{.left_trigger = 1.0F};
    const auto send = [&](const reading_parts& parts) {
        static_cast<void>(source.on_callback(parts));
    };
    send(pad_only(2'000U, 0.0F));
    send(gyro_read(6'000U, held));
    send(gyro_read(16'000U));
    REQUIRE(sink.frame_count == 3U);
    REQUIRE(sink.frames[2U].kind == system_input::frame_kind::move);

    reading_parts failed{.source_timestamp_us = 18'000U, .observation_qpc = 180'000U};
    SECTION("failed sensor report alone") {
        failed.gyro_failed = true;
    }
    SECTION("failed gamepad getter with valid gyro velocity") {
        failed = gyro_read(18'000U);
        failed.gyro_failed = true;
    }
    SECTION("sensor getter failed while L2 appears held") {
        failed.pad = held;
        failed.gyro_failed = true;
    }
    SECTION("no usable observation clock") {
        failed = gyro_read(18'000U);
        failed.observation_qpc = 0U;
    }
    send(failed);
    REQUIRE(sink.frame_count == 4U);
    REQUIRE(sink.frames[3U].kind == system_input::frame_kind::pointer_lost);
    send(gyro_read(24'000U, held));
    send(gyro_read(30'000U));
    REQUIRE(sink.frame_count == 4U);
    send(pad_only(32'000U, 0.0F));
    send(gyro_read(36'000U, held));
    send(gyro_read(46'000U));
    REQUIRE(sink.frame_count == 6U);
    CHECK(sink.frames[4U].kind == system_input::frame_kind::pointer_ready);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::move);
}
