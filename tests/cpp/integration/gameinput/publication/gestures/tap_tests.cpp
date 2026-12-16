#include "../pointer_test_support.hpp"
#include "../source_test_support.hpp"
#include "test_support.hpp"

#include "gameinput/core/publication_source.hpp"
#include "input/gestures/types.hpp"
#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"
#include "support/gameinput/system_input_test_support.hpp"
#include "support/values/required_value.hpp"

#include <inputnext/gamepad_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
using namespace inputnext::gameinput_test_support;
using inputnext::test::required_value;

[[nodiscard]] std::optional<input::program> double_tap_program(const bool with_button = false) {
    input::program_builder builder{input::program::identity()};
    const input::route button{.kind = input::target_kind::keyboard, .key = 0x3fU};
    if (with_button && !builder.set(input::source::face_bottom, button)) {
        return std::nullopt;
    }
    const std::array legacy_tap_route{
        input::route{.kind = input::target_kind::mouse, .mouse = input::mouse_button::left}};
    const std::array double_tap_route{
        input::route{.kind = input::target_kind::keyboard, .key = 0x21U}};
    if (!builder.set(input::source::tap, legacy_tap_route) ||
        !builder.add_gesture(input::gesture_selector{.gesture = input::gesture_type::double_tap},
            std::span<const input::route>{double_tap_route})) {
        return std::nullopt;
    }
    return builder.build();
}

TEST_CASE("gameinput.publication.double_tap_selects_one_indexed_profile_gesture",
    "[integration][gameinput][publication][pointer][gesture]") {
    const auto mappings = required_value(double_tap_program());
    const auto custom_kind = input::indexed_gesture_kind(gesture_index(mappings));

    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);
    REQUIRE(publish_gesture_read(fixture, one_contact(110U, {.id = 1U, .x = 300.0, .y = 200.0})) ==
            publication_outcome::published);
    constexpr std::uint64_t first_lift{120U};
    REQUIRE(publish_gesture_read(fixture, empty_contacts(first_lift)) ==
            publication_outcome::published);
    CHECK(sink.frame_count == 2U);
    CHECK(fixture.source->needs_pointer_clock(sink.generation));

    REQUIRE(
        publish_gesture_read(fixture, one_contact(180'000U, {.id = 2U, .x = 320.0, .y = 200.0})) ==
        publication_outcome::published);
    // The clock runs first, while an in-window lift is still queued for publication.
    REQUIRE(fixture.source->service_pointer_clock(
        {.generation = sink.generation, .timestamp_us = first_lift + 204'000U}));
    REQUIRE(sink.frame_count == 2U);
    constexpr std::uint64_t second_lift{first_lift + 199'000U};
    REQUIRE(publish_gesture_read(fixture, empty_contacts(second_lift)) ==
            publication_outcome::published);

    REQUIRE(sink.frame_count == 3U);
    const auto& pulse = sink.frames[2U];
    CHECK(pulse.kind == system_input::frame_kind::observation);
    CHECK(pulse.generation == sink.generation);
    CHECK(pulse.connection == fixture.connection.target.connection.value);
    CHECK(pulse.observation_qpc == second_lift * 10U);
    CHECK(pulse.active == 0U);
    CHECK(pulse.wheel_edges == 0U);
    CHECK(pulse.tap_token == 0U);
    CHECK(pulse.dx == 0);
    CHECK(pulse.dy == 0);
    CHECK(pulse.scroll_steps == 0);
    CHECK(pulse.held == system_input::held_update::unchanged);
    CHECK(pulse.gesture == custom_kind);
    CHECK(pulse.axis == system_input::wheel_axis::none);
    CHECK(pulse.drag == system_input::drag_phase::none);
    CHECK_FALSE(fixture.source->needs_pointer_clock(sink.generation));
}

TEST_CASE("gameinput.publication.unmatched_double_tap_flushes_the_original_single_tap",
    "[integration][gameinput][publication][pointer][gesture]") {
    const auto mappings = required_value(double_tap_program());
    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);
    REQUIRE(publish_gesture_read(fixture, one_contact(110U, {.id = 1U, .x = 300.0, .y = 200.0})) ==
            publication_outcome::published);
    constexpr std::uint64_t lift{120'000U};
    REQUIRE(publish_gesture_read(fixture, empty_contacts(lift)) == publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    REQUIRE(fixture.source->needs_pointer_clock(sink.generation));

    constexpr std::uint64_t expiry_service{332'001U};
    REQUIRE(fixture.source->service_pointer_clock(
        pointer_clock_sample{.generation = sink.generation, .timestamp_us = 320'001U}));
    CHECK(sink.frame_count == 2U);
    REQUIRE(fixture.source->service_pointer_clock(
        pointer_clock_sample{.generation = sink.generation, .timestamp_us = expiry_service}));
    REQUIRE(sink.frame_count == 3U);
    const auto& pulse = sink.frames[2U];
    CHECK(pulse.kind == system_input::frame_kind::observation);
    CHECK(pulse.generation == sink.generation);
    CHECK(pulse.connection == fixture.connection.target.connection.value);
    CHECK(pulse.observation_qpc == lift * 10U);
    CHECK(pulse.active == 0U);
    CHECK(pulse.wheel_edges == 0U);
    CHECK(pulse.tap_token == lift);
    CHECK(pulse.held == system_input::held_update::unchanged);
    CHECK(pulse.gesture == input::system_binding_kind::tap);
    CHECK_FALSE(fixture.source->needs_pointer_clock(sink.generation));

    REQUIRE(fixture.source->service_pointer_clock(
        pointer_clock_sample{.generation = sink.generation, .timestamp_us = expiry_service + 1U}));
    CHECK(sink.frame_count == 3U);
    CHECK(count_gesture(sink, input::system_binding_kind::tap) == 1U);
}

TEST_CASE("gameinput.publication.deferred_tap_preserves_a_newer_physical_press",
    "[integration][gameinput][publication][pointer][gesture]") {
    const auto mappings = required_value(double_tap_program(true));
    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);
    const auto before = sink.frame_count;
    REQUIRE(
        publish_gesture_read(fixture, one_contact(10'000U, {.id = 1U, .x = 300.0, .y = 200.0})) ==
        publication_outcome::published);
    constexpr std::uint64_t lift{20'000U};
    REQUIRE(publish_gesture_read(fixture, empty_contacts(lift)) == publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture,
                empty_contacts(120'000U),
                make_pad(static_cast<button_mask>(gamepad_button::south))) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == before + 1U);
    CHECK(sink.frames[before].active == system_binding_bit(mappings, input::source::face_bottom));
    CHECK(sink.frames[before].observation_qpc == 1'200'000U);

    REQUIRE(fixture.source->service_pointer_clock(
        {.generation = sink.generation, .timestamp_us = lift + 212'001U}));
    REQUIRE(sink.frame_count == before + 2U);
    const auto& tap = sink.frames[before + 1U];
    CHECK(tap.gesture == input::system_binding_kind::tap);
    CHECK(tap.held == system_input::held_update::unchanged);
    CHECK(tap.observation_qpc == lift * 10U);
    CHECK(tap.tap_token == lift);

    REQUIRE(
        publish_gesture_read(fixture, empty_contacts(240'000U)) == publication_outcome::published);
    REQUIRE(sink.frame_count == before + 3U);
    CHECK(sink.frames[before + 2U].active == 0U);
    CHECK(count_gesture(sink, input::system_binding_kind::tap) == 1U);
}

TEST_CASE("gameinput.publication.tap_requires_a_coherent_click_observation",
    "[integration][gameinput][publication][pointer][gesture]") {
    input::program_builder builder{input::program::identity()};
    const std::array tap_route{
        input::route{.kind = input::target_kind::mouse, .mouse = input::mouse_button::left}};
    REQUIRE(builder.set(input::source::tap, std::span<const input::route>{tap_route}));
    const auto mappings = required_value(builder.build());

    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);
    REQUIRE(publish_gesture_read(fixture,
                one_contact(110U, {.id = 1U, .x = 300.0, .y = 200.0}),
                make_pad(0U),
                std::nullopt) == publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture, empty_contacts(120U), make_pad(0U), std::nullopt) ==
            publication_outcome::published);

    CHECK(sink.frame_count == 2U);
    CHECK_FALSE(fixture.source->needs_pointer_clock(sink.generation));
    CHECK_FALSE(has_gesture(sink, input::system_binding_kind::tap));
}

TEST_CASE("gameinput.publication.loss_and_renewal_clear_pending_single_gestures",
    "[integration][gameinput][publication][pointer][gesture]") {
    const auto mappings = required_value(double_tap_program());
    recording_system_input_sink sink{17U};
    publication_fixture fixture{mappings, pointer_profile(), &sink};
    start_gestures(fixture);
    REQUIRE(publish_gesture_read(fixture, one_contact(110U, {.id = 1U, .x = 300.0, .y = 200.0})) ==
            publication_outcome::published);
    REQUIRE(publish_gesture_read(fixture, empty_contacts(120U)) == publication_outcome::published);
    REQUIRE(fixture.source->needs_pointer_clock(sink.generation));

    const auto before_loss = sink.frame_count;
    fixture.source->set_callback_coverage(false);
    CHECK(sink.frame_count > before_loss);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::pointer_lost);
    REQUIRE(fixture.source->service_pointer_clock(
        pointer_clock_sample{.generation = sink.generation, .timestamp_us = 320'001U}));
    CHECK_FALSE(has_gesture(sink, input::system_binding_kind::tap));

    fixture.source->set_callback_coverage(true);
    REQUIRE(
        publish_gesture_read(fixture, empty_contacts(322'000U)) == publication_outcome::published);
    REQUIRE(
        publish_gesture_read(fixture, one_contact(330'000U, {.id = 2U, .x = 300.0, .y = 200.0})) ==
        publication_outcome::published);
    constexpr std::uint64_t second_lift{340'000U};
    REQUIRE(publish_gesture_read(fixture, empty_contacts(second_lift)) ==
            publication_outcome::published);
    REQUIRE(fixture.source->needs_pointer_clock(sink.generation));

    fixture.source->revoke_system_input_generation();
    sink.generation = 18U;
    REQUIRE(fixture.source->needs_pointer_clock(sink.generation));
    REQUIRE(fixture.source->begin_system_input_generation(
        {.generation = sink.generation, .cut = second_lift}));
    REQUIRE(fixture.source->service_pointer_clock(
        pointer_clock_sample{.generation = sink.generation, .timestamp_us = 400'000U}));
    CHECK_FALSE(fixture.source->needs_pointer_clock(sink.generation));
    REQUIRE(
        publish_gesture_read(fixture, empty_contacts(400'001U)) == publication_outcome::published);
    REQUIRE(fixture.source->service_pointer_clock(
        pointer_clock_sample{.generation = sink.generation, .timestamp_us = 600'001U}));

    CHECK(count_gesture(sink, input::system_binding_kind::tap) == 0U);
    for (std::size_t index{}; index < sink.frame_count; ++index) {
        CHECK_FALSE(input::is_indexed_gesture(sink.frames[index].gesture));
    }
}

} // namespace
