#include "source_test_support.hpp"

#include "gameinput/core/publication_source.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/program.hpp"
#include "input/system_input_events.hpp"
#include "input/touch_resolver.hpp"
#include "support/gameinput/system_input_test_support.hpp"
#include <inputnext/gamepad_state.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
using namespace inputnext::gameinput_test_support;

[[nodiscard]] input::program touch_chord_and_singleton_program(input::route chord_target) {
    input::program_builder builder{};
    static_cast<void>(builder.set(input::source::touch_fallback,
        input::route{.kind = input::target_kind::keyboard, .key = 0x40U}));
    const auto members =
        (std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::left_shoulder)) |
        (std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::touch_left));
    static_cast<void>(builder.add_chord(members, chord_target));
    return builder.build().value_or(input::program::identity());
}

TEST_CASE("gameinput.publication.chord_baseline_gates_held_input_and_reconciles_the_next_owner",
    "[integration][gameinput][publication][chord]") {
    constexpr auto from_bit = [](const input::source source) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(source);
    };
    constexpr auto short_mask =
        from_bit(input::source::left_shoulder) | from_bit(input::source::dpad_up);
    input::program_builder builder{};
    REQUIRE(builder.add_chord(short_mask,
        input::route{.kind = input::target_kind::keyboard, .key = 0x3fU}));
    REQUIRE(builder.add_chord(short_mask | from_bit(input::source::right_shoulder),
        input::route{.kind = input::target_kind::keyboard, .key = 0x40U}));
    constexpr auto long_mask = short_mask | from_bit(input::source::right_shoulder);
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{compiled, {}, &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));

    constexpr auto left_shoulder = static_cast<button_mask>(gamepad_button::left_shoulder);
    constexpr auto right_shoulder = static_cast<button_mask>(gamepad_button::right_shoulder);
    constexpr auto dpad_up = static_cast<button_mask>(gamepad_button::dpad_up);
    constexpr auto full = static_cast<button_mask>(left_shoulder | dpad_up);
    const auto read = [](const button_mask buttons, const std::uint64_t timestamp) {
        return pad_read(make_pad(buttons), timestamp, timestamp * 10U);
    };
    const auto publish = [&](const button_mask buttons, const std::uint64_t timestamp) {
        REQUIRE(fixture.source->on_callback(read(buttons, timestamp)) ==
                publication_outcome::published);
    };

    fixture.source->seed_system_input(fixture.source->before_system_input_seed(), read(full, 99U));
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[0U].active == 0U);
    CHECK(!fixture.connection.reader.read().has_value());

    publish(full, 101U);
    const auto first = fixture.connection.reader.read();
    REQUIRE(first.has_value());
    CHECK(first->sample.state.buttons == 0U);
    CHECK(sink.frame_count == 1U);

    // Private polling cannot update arming or deliver activity after the baseline.
    fixture.source->seed_system_input(fixture.source->before_system_input_seed(),
        read(left_shoulder, 102U));
    publish(full, 103U);
    CHECK(sink.frame_count == 1U);

    publish(left_shoulder, 104U);
    REQUIRE(fixture.source->on_seed(fixture.source->before_seed(),
                read(full, 105U),
                fixture.source->before_system_input_seed()) == publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].active == system_chord_binding_bit_for_members(compiled, short_mask));

    publish(static_cast<button_mask>(full | right_shoulder), 106U);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].active == system_chord_binding_bit_for_members(compiled, long_mask));

    publish(full, 107U);
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].active == 0U);
    const auto after_release = fixture.connection.reader.read();
    REQUIRE(after_release.has_value());
    CHECK(after_release->sample.state.buttons == 0U);

    publish(left_shoulder, 108U);
    CHECK(sink.frame_count == 4U);
    publish(full, 109U);
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[4U].active == system_chord_binding_bit_for_members(compiled, short_mask));
    publish(full, 110U);
    CHECK(sink.frame_count == 5U);
    publish(0U, 111U);
    REQUIRE(sink.frame_count == 6U);
    CHECK(sink.frames[5U].active == 0U);
}

TEST_CASE("gameinput.publication.touch_loss_invalidates_an_older_private_baseline_read",
    "[integration][gameinput][publication][chord][touch][seed]") {
    const auto has_published_pad = GENERATE(false, true);
    const auto mappings = touch_chord_and_singleton_program(
        input::route{.kind = input::target_kind::keyboard, .key = 0x3fU});
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{mappings,
        native_input_profile{.history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true},
        &sink};
    REQUIRE(fixture.ready());

    // Cache a released click before the session cut. It cannot establish the new generation's
    // baseline, but it models a gamepad read that was already in flight when the session began.
    if (has_published_pad) {
        REQUIRE(fixture.source->on_callback(touch_pad_read(false, 90U, 900U, true)) ==
                publication_outcome::published);
    }
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));
    const auto old_ticket = fixture.source->before_system_input_seed();
    CHECK(old_ticket.baseline_required);
    CHECK(sink.frame_count == 0U);

    // A newer touch-only loss is accepted while the baseline read is in flight.
    auto unavailable = touch_pad_read(false, 102U, 1'020U);
    unavailable.pad.reset();
    unavailable.touch = input::touch_observation{
        .click_status = input::observation_status::unavailable,
        .contacts_status = input::observation_status::unsupported,
        .source_timestamp = 102U,
    };
    const auto expected =
        has_published_pad ? publication_outcome::published : publication_outcome::partial_only;
    REQUIRE(fixture.source->on_callback(unavailable) == expected);
    CHECK(!fixture.source->system_input_baseline_established());
    CHECK(sink.frame_count == 0U);

    // A fresh ticket still cannot make an older timestamp current.
    fixture.source->seed_system_input(fixture.source->before_system_input_seed(),
        touch_pad_read(false, 101U, 1'010U, true));
    CHECK(!fixture.source->system_input_baseline_established());
    CHECK(sink.frame_count == 0U);

    // A newer reading still cannot establish the baseline with a pre-loss ticket.
    fixture.source->seed_system_input(old_ticket, touch_pad_read(false, 103U, 1'030U, true));
    CHECK(!fixture.source->system_input_baseline_established());
    CHECK(sink.frame_count == 0U);

    constexpr auto left_shoulder = static_cast<button_mask>(gamepad_button::left_shoulder);
    const auto publish_click = [&](const bool clicked, const std::uint64_t timestamp) {
        auto parts = touch_pad_read(clicked, timestamp, timestamp * 10U, true);
        parts.pad = make_pad(left_shoulder);
        REQUIRE(fixture.source->on_callback(parts) == publication_outcome::published);
    };

    // A real current callback may establish the neutral baseline, but the click remains blocked
    // until a post-loss release is observed. The unrelated LB chord member stays held.
    publish_click(true, 104U);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    publish_click(true, 105U);
    CHECK(sink.frame_count == 1U);
    publish_click(false, 106U);
    CHECK(sink.frame_count == 1U);
    publish_click(true, 107U);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].active == system_binding_bit(mappings, input::source::touch_fallback));
}

TEST_CASE("gameinput.publication.callback_coverage_loss_invalidates_an_older_private_baseline_read",
    "[integration][gameinput][publication][chord][touch][seed]") {
    const auto resume_before_seed_returns = GENERATE(false, true);
    const auto mappings = touch_chord_and_singleton_program(
        input::route{.kind = input::target_kind::keyboard, .key = 0x3fU});
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{mappings,
        native_input_profile{.history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true},
        &sink};
    REQUIRE(fixture.ready());
    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));
    const auto old_ticket = fixture.source->before_system_input_seed();
    REQUIRE(old_ticket.baseline_required);

    const auto old_release = touch_pad_read(false, 101U, 1'010U, true);
    fixture.source->set_callback_coverage(false);
    if (resume_before_seed_returns) {
        fixture.source->set_callback_coverage(true);
    }
    fixture.source->seed_system_input(old_ticket, old_release);
    REQUIRE(!fixture.source->system_input_baseline_established());
    CHECK(sink.frame_count == 0U);
    if (!resume_before_seed_returns) {
        fixture.source->set_callback_coverage(true);
    }

    const auto publish_click = [&](const bool clicked, const std::uint64_t timestamp) {
        REQUIRE(fixture.source->on_callback(
                    touch_pad_read(clicked, timestamp, timestamp * 10U, true)) ==
                publication_outcome::published);
    };
    publish_click(true, 102U);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    publish_click(true, 103U);
    publish_click(false, 104U);
    CHECK(sink.frame_count == 1U);
    publish_click(true, 105U);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].active == system_binding_bit(mappings, input::source::touch_fallback));
}

TEST_CASE("gameinput.publication.incoherent_release_cannot_arm_a_standalone_touch_key",
    "[integration][gameinput][publication][chord][touch]") {
    const auto mappings = touch_chord_and_singleton_program(
        input::route{.kind = input::target_kind::button, .button = gamepad_button::east});
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{mappings,
        native_input_profile{.history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true},
        &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));
    const auto publish = [&](bool pressed, bool coherent, std::uint64_t timestamp) {
        REQUIRE(fixture.source->on_callback(
                    touch_pad_read(pressed, timestamp, timestamp * 10U, coherent)) ==
                publication_outcome::published);
    };

    publish(false, true, 101U);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    publish(false, false, 102U);
    publish(true, true, 103U);
    CHECK(sink.frame_count == 1U);
    publish(false, true, 104U);
    publish(true, true, 105U);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].active == system_binding_bit(mappings, input::source::touch_fallback));
}

TEST_CASE("gameinput.publication.chord_suppresses_the_click_across_touch_classifications",
    "[integration][gameinput][publication][chord][touch][seed]") {
    constexpr auto source_bit = [](const input::source source) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(source);
    };
    input::program_builder builder{};
    REQUIRE(builder.set(input::source::touch_left,
        input::route{.kind = input::target_kind::keyboard, .key = 0x40U}));
    constexpr auto chord_members =
        source_bit(input::source::left_shoulder) | source_bit(input::source::touch_fallback);
    REQUIRE(builder.add_chord(chord_members,
        input::route{.kind = input::target_kind::keyboard, .key = 0x3fU}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{compiled,
        native_input_profile{.history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true},
        &sink};
    REQUIRE(fixture.ready());
    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));
    fixture.source->seed_system_input(fixture.source->before_system_input_seed(),
        touch_pad_read(false, 101U, 1'010U, true));
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);

    const auto publish = [&](const button_mask buttons,
                             const bool clicked,
                             const std::uint64_t timestamp) {
        const reading_parts parts{.pad = make_pad(buttons),
            .source_timestamp_us = timestamp,
            .observation_qpc = timestamp * 10U,
            .touch = input::touch_observation{.click_status = input::observation_status::observed,
                .click_pressed = clicked,
                .contacts_status = input::observation_status::observed,
                .same_reading = true,
                .contacts_complete = true,
                .surface_width = 1.0,
                .surface_height = 1.0,
                .contacts = {input::touch_contact{.id = 1U, .x = 0.25, .y = 0.5, .active = true}},
                .contact_count = 1U,
                .source_timestamp = timestamp}};
        REQUIRE(fixture.source->on_callback(parts) == publication_outcome::published);
    };

    // Delivery has seen a released click. The first public frame still classifies it as unknown-side.
    publish(static_cast<button_mask>(gamepad_button::left_shoulder), true, 102U);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].active == system_chord_binding_bit_for_members(compiled, chord_members));
    publish(0U, true, 103U);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].active == 0U);
    publish(0U, false, 104U);
    CHECK(sink.frame_count == 3U);
    publish(0U, true, 105U);
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].active == system_binding_bit(compiled, input::source::touch_left));
}

TEST_CASE("gameinput.publication.chord_touch_loss_uses_one_full_frame_and_requires_real_release",
    "[integration][gameinput][publication][chord][touch]") {
    constexpr auto from_bit = [](const input::source source) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(source);
    };
    constexpr auto key = input::route{.kind = input::target_kind::keyboard, .key = 0x3fU};
    input::program_builder builder{};
    constexpr auto touch_chord_members =
        from_bit(input::source::left_shoulder) | from_bit(input::source::touch_fallback);
    constexpr auto independent_chord_members =
        from_bit(input::source::right_shoulder) | from_bit(input::source::dpad_up);
    REQUIRE(builder.add_chord(touch_chord_members, key));
    REQUIRE(builder.add_chord(independent_chord_members, key));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{compiled,
        native_input_profile{.history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true},
        &sink};
    REQUIRE(fixture.ready());
    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));

    constexpr auto left_shoulder = static_cast<button_mask>(gamepad_button::left_shoulder);
    constexpr auto other = static_cast<button_mask>(gamepad_button::right_shoulder) |
                           static_cast<button_mask>(gamepad_button::dpad_up);
    const auto publish = [&](const button_mask buttons,
                             const input::observation_status status,
                             const bool clicked,
                             const std::uint64_t timestamp) {
        auto parts = touch_pad_read(clicked, timestamp, timestamp * 10U);
        parts.pad = make_pad(buttons);
        parts.touch->click_status = status;
        parts.touch->same_reading = status == input::observation_status::observed;
        REQUIRE(fixture.source->on_callback(parts) == publication_outcome::published);
    };

    publish(left_shoulder, input::observation_status::observed, false, 101U);
    publish(left_shoulder, input::observation_status::observed, true, 102U);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].active ==
          system_chord_binding_bit_for_members(compiled, touch_chord_members));

    publish(static_cast<button_mask>(left_shoulder | other),
        input::observation_status::unavailable,
        false,
        103U);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].active ==
          system_chord_binding_bit_for_members(compiled, independent_chord_members));

    publish(left_shoulder, input::observation_status::observed, true, 104U);
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].active == 0U);
    publish(left_shoulder, input::observation_status::observed, false, 105U);
    publish(left_shoulder, input::observation_status::observed, true, 106U);
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[4U].active ==
          system_chord_binding_bit_for_members(compiled, touch_chord_members));

    fixture.source->revoke_system_input_generation();
    sink.generation = 12U;
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 12U, .cut = 106U}));
    publish(0U, input::observation_status::observed, true, 107U);
    REQUIRE(sink.frame_count == 6U);
    CHECK(sink.frames[5U].kind == system_input::frame_kind::baseline);
    publish(left_shoulder, input::observation_status::observed, true, 108U);
    CHECK(sink.frame_count == 6U);
    publish(left_shoulder, input::observation_status::observed, false, 109U);
    publish(left_shoulder, input::observation_status::observed, true, 110U);
    REQUIRE(sink.frame_count == 7U);
    CHECK(sink.frames[6U].active ==
          system_chord_binding_bit_for_members(compiled, touch_chord_members));

    fixture.source->set_callback_coverage(false);
    REQUIRE(sink.frame_count == 8U);
    CHECK(sink.frames[7U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[7U].held == system_input::held_update::drop_touch);
    CHECK(sink.frames[7U].active == 0U);
}

TEST_CASE("gameinput.publication.chord_wheel_is_a_single_discrete_pulse_per_completion",
    "[integration][gameinput][publication][chord][mouse]") {
    constexpr auto left = std::uint32_t{1U}
                          << static_cast<std::uint32_t>(input::source::left_shoulder);
    constexpr auto right = std::uint32_t{1U}
                           << static_cast<std::uint32_t>(input::source::right_shoulder);
    input::program_builder builder{};
    REQUIRE(builder.add_chord(left | right,
        input::route{.kind = input::target_kind::wheel, .wheel = input::wheel_direction::down}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{compiled, {}, &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));

    constexpr auto left_shoulder = static_cast<button_mask>(gamepad_button::left_shoulder);
    constexpr auto both = left_shoulder | static_cast<button_mask>(gamepad_button::right_shoulder);
    const auto publish = [&](const button_mask buttons, const std::uint64_t timestamp) {
        REQUIRE(
            fixture.source->on_callback(pad_read(make_pad(buttons), timestamp, timestamp * 10U)) ==
            publication_outcome::published);
    };
    publish(left_shoulder, 101U);
    publish(both, 102U);
    publish(both, 103U);
    publish(left_shoulder, 104U);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].held == system_input::held_update::unchanged);
    CHECK(sink.frames[1U].wheel_edges ==
          system_chord_binding_bit_for_members(compiled, left | right));
    CHECK(sink.frames[1U].observation_qpc == 1'020U);
    publish(both, 105U);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].wheel_edges ==
          system_chord_binding_bit_for_members(compiled, left | right));
}

} // namespace
