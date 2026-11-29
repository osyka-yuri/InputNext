#include "runtime_test_support.hpp"

#include "gameinput/native/native_gameinput.hpp"
#include "input/keyboard_events.hpp"
#include "input/program.hpp"
#include "support/gameinput/keyboard_test_support.hpp"
#include <inputnext/gameinput_runtime.hpp>
#include <inputnext/gamepad_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
using namespace inputnext::gameinput_test_support;

constexpr std::uint32_t face_bottom_keyboard_bit =
    std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::face_bottom);

TEST_CASE("gameinput.runtime.keyboard_grant_forces_fresh_quiet_baseline_and_tracks_live_edges",
    "[gameinput][runtime][keyboard][integration]") {
    recording_keyboard_sink sink{7U};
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
    CHECK(sink.frames[0U].kind == keyboard::frame_kind::baseline);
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
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::activity);
    CHECK(sink.frames[sink.frame_count - 1U].active == face_bottom_keyboard_bit);
    fixture.native->publish(device, pad_parts(test_pad(0U), 1'003U, 4'003U));
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[sink.frame_count - 1U].active == 0U);

    sink.generation = 0U;
    fixture.runtime->maintain(fixture.now + std::chrono::milliseconds{4});
    sink.generation = 8U;
    fixture.native->set_history_source_timestamp(1'100U);
    fixture.runtime->maintain(fixture.now + std::chrono::milliseconds{8});
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::baseline);
    CHECK(sink.frames[sink.frame_count - 1U].generation == 8U);
    CHECK(sink.reset_count == 0U);

    fixture.native->emit(device, native_device_event::disconnected);
    fixture.runtime->maintain(fixture.now + std::chrono::milliseconds{12});
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::retire);
    CHECK(sink.frames[sink.frame_count - 1U].generation == 8U);
}

TEST_CASE("gameinput.runtime.keyboard_polling_fallback_observes_release_after_baseline",
    "[gameinput][runtime][keyboard][integration]") {
    recording_keyboard_sink sink{7U};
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
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::baseline);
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
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::activity);
    CHECK(sink.frames[sink.frame_count - 1U].active == face_bottom_keyboard_bit);
}

} // namespace
