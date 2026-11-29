#include "publication_source_test_support.hpp"

#include "gameinput/core/keyboard_tracker.hpp"
#include "gameinput/core/publication_source.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/keyboard_events.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"
#include "support/gameinput/keyboard_test_support.hpp"
#include <inputnext/gamepad_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
using namespace inputnext::gameinput_test_support;

[[nodiscard]] input::program keyboard_touch_program() {
    input::program_builder builder{};
    static_cast<void>(builder.set(input::source::touch_left,
        input::route{.kind = input::target_kind::keyboard, .key = 0x1eU}));
    static_cast<void>(builder.set(input::source::touch_right,
        input::route{.kind = input::target_kind::keyboard, .key = 0x30U}));
    static_cast<void>(builder.set(input::source::touch_fallback,
        input::route{.kind = input::target_kind::keyboard, .key = 0x2eU}));
    return builder.build().value_or(input::program::identity());
}

[[nodiscard]] reading_parts
touch_pad_read(bool clicked, std::uint64_t timestamp, std::uint64_t qpc) {
    return reading_parts{
        .pad = gamepad_state{},
        .source_timestamp_us = timestamp,
        .observation_qpc = qpc,
        .touch =
            input::touch_observation{
                .click_status = input::observation_status::observed,
                .click_pressed = clicked,
                .contacts_status = input::observation_status::unsupported,
                .source_timestamp = timestamp,
            },
    };
}

TEST_CASE("gameinput.publication.keyboard_cut_and_touch_loss_preserve_group_release",
    "[integration][gameinput][publication][keyboard]") {
    recording_keyboard_sink sink{11U};
    const publication_fixture fixture{keyboard_touch_program(),
        native_input_profile{
            .history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true,
        },
        &sink};
    REQUIRE(fixture.ready());
    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->begin_keyboard_generation(
        keyboard_generation_seed{.generation = sink.generation, .cut = 100U}));
    const auto baseline = touch_pad_read(false, 80U, 800U);
    REQUIRE(fixture.source->on_seed(fixture.source->before_seed(),
                baseline,
                fixture.source->before_keyboard_seed()) == publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::baseline);
    CHECK(sink.frames[sink.frame_count - 1U].connection ==
          fixture.connection.target.connection.value);

    // An accepted ordinary frame at the cut still updates gamepad/history, but it must not
    // mutate the independent keyboard source state.
    REQUIRE(fixture.source->on_callback(touch_pad_read(true, 100U, 1'000U)) ==
            publication_outcome::published);
    CHECK(sink.frame_count == 1U);

    REQUIRE(fixture.source->on_callback(touch_pad_read(true, 101U, 1'010U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    constexpr auto fallback_bit = std::uint32_t{1U}
                                  << static_cast<std::uint32_t>(input::source::touch_fallback);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::activity);
    CHECK(sink.frames[sink.frame_count - 1U].active == fallback_bit);

    REQUIRE(fixture.source->on_callback(touch_pad_read(false, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[sink.frame_count - 1U].active == 0U);
    REQUIRE(fixture.source->on_callback(touch_pad_read(true, 103U, 1'030U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[sink.frame_count - 1U].active == fallback_bit);

    fixture.source->set_callback_coverage(false);
    REQUIRE(sink.frame_count == 5U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::touch_lost);
    CHECK(sink.frames[sink.frame_count - 1U].connection ==
          fixture.connection.target.connection.value);
    CHECK(sink.frames[sink.frame_count - 1U].observation_qpc == 0U);
    CHECK(fixture.source->on_callback(touch_pad_read(true, 104U, 1'040U)) ==
          publication_outcome::published);
    CHECK(sink.frame_count == 5U);

    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->on_callback(touch_pad_read(false, 105U, 1'050U)) ==
            publication_outcome::published);
    CHECK(sink.frame_count == 5U);
    REQUIRE(fixture.source->on_callback(touch_pad_read(true, 106U, 1'060U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 6U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::activity);
    CHECK(sink.frames[sink.frame_count - 1U].active == fallback_bit);

    fixture.source->close();
    REQUIRE(sink.frame_count == 7U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::retire);
}

TEST_CASE("gameinput.publication.keyboard_generation_recovers_post_cut_callback_before_install",
    "[integration][gameinput][publication][keyboard]") {
    recording_keyboard_sink sink{11U};
    const publication_fixture fixture{keyboard_face_bottom_program(),
        native_input_profile{},
        &sink};
    REQUIRE(fixture.ready());
    const auto pressed = make_pad(static_cast<button_mask>(gamepad_button::south));
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 101U, 1'010U)) ==
            publication_outcome::published);

    // This callback may arrive after the clock cut was sampled but before the runtime
    // installs the generation. Its accepted raw lane must seed the new source state.
    REQUIRE(fixture.source->begin_keyboard_generation(
        keyboard_generation_seed{.generation = sink.generation, .cut = 100U}));
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == keyboard::frame_kind::baseline);
    CHECK(sink.frames[0U].observation_qpc == 1'010U);
    CHECK(sink.frames[0U].active == 0U);

    const auto delayed_ticket = fixture.source->before_keyboard_seed();
    fixture.source->seed_keyboard(delayed_ticket, pad_read(gamepad_state{}, 100U, 1'000U));
    REQUIRE(sink.frame_count == 1U);
    const auto published = fixture.connection.reader.read();
    REQUIRE(published.has_value());
    CHECK(published->sample.revision == 1U);

    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 103U, 1'030U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == keyboard::frame_kind::activity);
    CHECK(sink.frames[1U].active ==
          (std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::face_bottom)));
}

TEST_CASE("gameinput.publication.keyboard_generation_pairs_cached_touch_release_with_pad",
    "[integration][gameinput][publication][keyboard]") {
    recording_keyboard_sink sink{11U};
    const publication_fixture fixture{keyboard_touch_program(),
        native_input_profile{
            .history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true,
        },
        &sink};
    REQUIRE(fixture.ready());
    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->on_callback(touch_pad_read(false, 101U, 1'010U)) ==
            publication_outcome::published);

    REQUIRE(fixture.source->begin_keyboard_generation(
        keyboard_generation_seed{.generation = sink.generation, .cut = 100U}));
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == keyboard::frame_kind::baseline);

    REQUIRE(fixture.source->on_callback(touch_pad_read(true, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == keyboard::frame_kind::activity);
    CHECK(sink.frames[1U].active ==
          (std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::touch_fallback)));
}

TEST_CASE("gameinput.publication.keyboard_tracker_is_not_created_without_keyboard_routes",
    "[integration][gameinput][publication][keyboard]") {
    recording_keyboard_sink sink{11U};
    const publication_fixture fixture{input::program::identity(), native_input_profile{}, &sink};
    REQUIRE(fixture.ready());
    CHECK_FALSE(fixture.source->has_keyboard_tracker());
    REQUIRE(fixture.source->on_callback(pad_read(make_pad(static_cast<button_mask>(
                gamepad_button::south)))) == publication_outcome::published);
    CHECK(sink.frame_count == 0U);
    CHECK(sink.reset_count == 0U);
}

TEST_CASE("gameinput.publication.keyboard_timestamp_regression_resets_only_its_generation",
    "[integration][gameinput][publication][keyboard]") {
    recording_keyboard_sink sink{11U};
    const publication_fixture fixture{keyboard_face_bottom_program(),
        native_input_profile{},
        &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_keyboard_generation(
        keyboard_generation_seed{.generation = sink.generation, .cut = 100U}));

    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 101U, 1'010U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::baseline);

    const auto pressed = make_pad(static_cast<button_mask>(gamepad_button::south));
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);

    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 101U, 1'030U)) ==
            publication_outcome::published);
    REQUIRE(sink.reset_count == 1U);
    CHECK(sink.resets[0U] == sink.generation);
    CHECK_FALSE(fixture.source->keyboard_baseline_established());
    CHECK_FALSE(fixture.source->begin_keyboard_generation(
        keyboard_generation_seed{.generation = sink.generation, .cut = 103U}));

    sink.generation = 12U;
    REQUIRE(fixture.source->begin_keyboard_generation(
        keyboard_generation_seed{.generation = sink.generation, .cut = 103U}));
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 104U, 1'040U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == keyboard::frame_kind::baseline);
    CHECK(sink.frames[sink.frame_count - 1U].generation == 12U);
    CHECK(sink.frames[sink.frame_count - 1U].active == 0U);
}

TEST_CASE("gameinput.publication.keyboard_post_cut_callback_wins_a_delayed_current_seed",
    "[integration][gameinput][publication][keyboard]") {
    recording_keyboard_sink sink{11U};
    const publication_fixture fixture{keyboard_face_bottom_program(),
        native_input_profile{},
        &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_keyboard_generation(
        keyboard_generation_seed{.generation = sink.generation, .cut = 100U}));
    const auto current_ticket = fixture.source->before_keyboard_seed();
    const auto pressed = make_pad(static_cast<button_mask>(gamepad_button::south));

    REQUIRE(fixture.source->on_callback(pad_read(pressed, 101U, 1'010U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == keyboard::frame_kind::baseline);
    const auto published = fixture.connection.reader.read();
    REQUIRE(published.has_value());
    fixture.source->seed_keyboard(current_ticket, pad_read(gamepad_state{}, 102U, 1'020U));
    CHECK(fixture.connection.reader.read().value_or(connection_snapshot{}).sample.revision ==
          published->sample.revision);

    REQUIRE(fixture.source->on_callback(pad_read(pressed, 103U, 1'030U)) ==
            publication_outcome::published);
    CHECK(sink.frame_count == 1U);
    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 104U, 1'040U)) ==
            publication_outcome::published);
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 105U, 1'050U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == keyboard::frame_kind::activity);
    CHECK(sink.frames[1U].active ==
          (std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::face_bottom)));
}

} // namespace
