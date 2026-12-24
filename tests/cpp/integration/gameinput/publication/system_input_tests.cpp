#include "source_test_support.hpp"

#include "gameinput/core/discrete_input_tracker.hpp"
#include "gameinput/core/publication_source.hpp"
#include "gameinput/history/capture.hpp"
#include "gameinput/input_profile.hpp"
#include "input/program.hpp"
#include "input/system_input_events.hpp"
#include "input/touch_resolver.hpp"
#include "support/gameinput/system_input_test_support.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>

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

[[nodiscard]] input::program mouse_face_bottom_program() {
    input::program_builder builder{input::program::identity()};
    static_cast<void>(builder.set(input::source::face_bottom,
        input::route{.kind = input::target_kind::mouse, .mouse = input::mouse_button::right}));
    return builder.build().value_or(input::program::identity());
}

[[nodiscard]] input::program mouse_touch_program() {
    input::program_builder builder{input::program::identity()};
    static_cast<void>(builder.set(input::source::touch_fallback,
        input::route{.kind = input::target_kind::mouse, .mouse = input::mouse_button::left}));
    return builder.build().value_or(input::program::identity());
}

[[nodiscard]] input::program touch_key_and_wheel_program() {
    input::program_builder builder{};
    REQUIRE(builder.set(input::source::touch_fallback,
        input::route{.kind = input::target_kind::keyboard, .key = 0x2eU}));
    REQUIRE(builder.set(input::source::right_shoulder,
        input::route{.kind = input::target_kind::wheel, .wheel = input::wheel_direction::right}));
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());
    return mappings.value_or(input::program::identity());
}

class history_observing_sink final : public system_input::input_sink {
public:
    explicit history_observing_sink(const std::uint64_t initial_generation) noexcept
        : generation(initial_generation) {}

    [[nodiscard]] std::uint64_t grant() const noexcept override { return generation; }

    void submit(const system_input::frame& event) noexcept override {
        if (event.kind != system_input::frame_kind::observation || history == nullptr) {
            return;
        }
        ++observation_count;
        observed_frame = event;
        const auto captured = history->snapshot();
        if (captured.fallback_baseline.has_value()) {
            const auto baseline = captured.fallback_baseline.value_or(history_sample{});
            buttons_before_capture = baseline.state.buttons;
        }
    }

    void reset(const std::uint64_t value) noexcept override { generation = value; }

    std::uint64_t generation;
    std::size_t observation_count{};
    history_capture* history{};
    std::optional<system_input::frame> observed_frame;
    std::optional<button_mask> buttons_before_capture;
};

TEST_CASE("gameinput.publication.keyboard_cut_and_touch_loss_preserve_group_release",
    "[integration][gameinput][publication][keyboard]") {
    recording_system_input_sink sink{11U};
    const auto mappings = keyboard_touch_program();
    const publication_fixture fixture{mappings,
        native_input_profile{
            .history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true,
        },
        &sink};
    REQUIRE(fixture.ready());
    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));
    const auto baseline = touch_pad_read(false, 80U, 800U);
    REQUIRE(fixture.source->on_seed(fixture.source->before_seed(),
                baseline,
                fixture.source->before_system_input_seed()) == publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::baseline);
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
    const auto fallback_bit = system_binding_bit(mappings, input::source::touch_fallback);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[sink.frame_count - 1U].held == system_input::held_update::replace);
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
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[sink.frame_count - 1U].held == system_input::held_update::drop_touch);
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
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[sink.frame_count - 1U].active == fallback_bit);

    fixture.source->close();
    REQUIRE(sink.frame_count == 7U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::retire);
}

TEST_CASE("gameinput.publication.mouse_routes_use_the_live_system_input_contributor",
    "[integration][gameinput][publication][mouse]") {
    recording_system_input_sink sink{11U};
    const auto mappings = mouse_face_bottom_program();
    const publication_fixture fixture{mappings, native_input_profile{}, &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->has_discrete_input_tracker());
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));

    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 101U, 1'010U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[0U].active == 0U);

    const auto pressed = gamepad_state{
        .buttons = static_cast<button_mask>(gamepad_button::south) |
                   static_cast<button_mask>(gamepad_button::west),
    };
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    const auto face_bottom_bit = system_binding_bit(mappings, input::source::face_bottom);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].held == system_input::held_update::replace);
    CHECK(sink.frames[1U].active == face_bottom_bit);
    const auto projected = fixture.connection.reader.read();
    REQUIRE(projected.has_value());
    CHECK(projected->sample.state.buttons == static_cast<button_mask>(gamepad_button::west));

    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 103U, 1'030U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].active == 0U);
    fixture.source->close();
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].kind == system_input::frame_kind::retire);
}

TEST_CASE("gameinput.publication.system_observation_precedes_history_capture",
    "[integration][gameinput][publication][history][keyboard]") {
    input::program_builder builder{input::program::identity()};
    REQUIRE(builder.set(input::source::face_bottom,
        input::route{.kind = input::target_kind::keyboard, .key = 0x1dU}));
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());

    history_observing_sink sink{11U};
    const publication_fixture fixture{mappings.value_or(input::program::identity()), {}, &sink};
    REQUIRE(fixture.ready());
    sink.history = &fixture.source->history();
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));

    const auto neutral = pad_read(gamepad_state{}, 101U, 1'010U);
    REQUIRE(fixture.source->on_callback(neutral) == publication_outcome::published);
    const auto before_press = fixture.source->history().snapshot();
    REQUIRE(before_press.fallback_baseline.has_value());
    CHECK(before_press.fallback_baseline.value_or(history_sample{}).state.buttons == 0U);

    const auto pressed =
        pad_read(make_pad(static_cast<button_mask>(gamepad_button::south)), 102U, 1'020U);
    REQUIRE(fixture.source->on_callback(pressed) == publication_outcome::published);

    REQUIRE(sink.observed_frame.has_value());
    const auto observed_frame = sink.observed_frame.value_or(system_input::frame{});
    CHECK(observed_frame.kind == system_input::frame_kind::observation);
    CHECK(observed_frame.held == system_input::held_update::replace);
    CHECK(observed_frame.active == system_binding_bit(mappings.value_or(input::program::identity()),
                                       input::source::face_bottom));
    REQUIRE(sink.buttons_before_capture.has_value());
    CHECK(sink.buttons_before_capture.value_or(1U) == 0U);

    const auto after_press = fixture.source->history().snapshot();
    REQUIRE(after_press.fallback_baseline.has_value());
    CHECK(after_press.fallback_baseline.value_or(history_sample{}).state.buttons ==
          static_cast<button_mask>(gamepad_button::south));

    sink.buttons_before_capture.reset();
    const auto released = pad_read(gamepad_state{}, 103U, 1'030U);
    REQUIRE(fixture.source->on_seed(fixture.source->before_seed(),
                released,
                fixture.source->before_system_input_seed()) == publication_outcome::published);
    CHECK(sink.observation_count == 2U);
    CHECK(sink.buttons_before_capture.value_or(1U) ==
          static_cast<button_mask>(gamepad_button::south));
    const auto after_release = fixture.source->history().snapshot();
    REQUIRE(after_release.fallback_baseline.has_value());
    CHECK(after_release.fallback_baseline.value_or(history_sample{}).state.buttons == 0U);
}

TEST_CASE("gameinput.publication.mouse_touch_route_uses_the_existing_touch_loss_path",
    "[integration][gameinput][publication][mouse]") {
    recording_system_input_sink sink{11U};
    const auto mappings = mouse_touch_program();
    const publication_fixture fixture{mappings,
        native_input_profile{
            .history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true,
        },
        &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->has_discrete_input_tracker());
    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));
    REQUIRE(fixture.source->on_callback(touch_pad_read(false, 101U, 1'010U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);

    REQUIRE(fixture.source->on_callback(touch_pad_read(true, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    const auto fallback_bit = system_binding_bit(mappings, input::source::touch_fallback);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].held == system_input::held_update::replace);
    CHECK(sink.frames[1U].active == fallback_bit);

    fixture.source->set_callback_coverage(false);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].held == system_input::held_update::drop_touch);
    CHECK(sink.frames[2U].active == 0U);
}

TEST_CASE("gameinput.publication.trigger_routes_share_the_existing_threshold_edge",
    "[integration][gameinput][publication][keyboard][trigger]") {
    input::program_builder builder{};
    REQUIRE(builder.set(input::source::left_trigger,
        input::route{.kind = input::target_kind::keyboard, .threshold = 0.5, .key = 0x1eU}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The trigger remap compiles");
        return;
    }
    const auto& compiled = *mappings;
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{compiled, native_input_profile{}, &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));

    const auto publish = [&](const float value, const std::uint64_t timestamp) {
        REQUIRE(fixture.source->on_callback(
                    pad_read(gamepad_state{.left_trigger = value}, timestamp, timestamp * 10U)) ==
                publication_outcome::published);
    };
    publish(0.49F, 101U);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    publish(0.499F, 102U);
    CHECK(sink.frame_count == 1U);

    const auto binding = system_binding_bit(compiled, input::source::left_trigger);
    publish(0.5F, 103U);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].held == system_input::held_update::replace);
    CHECK(sink.frames[1U].active == binding);

    // The source uses the same threshold in both directions, with no second debounce path.
    publish(0.499F, 104U);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].held == system_input::held_update::replace);
    CHECK(sink.frames[2U].active == 0U);
    publish(0.501F, 105U);
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].active == binding);
}

TEST_CASE("gameinput.publication.touch_loss_does_not_replay_physical_wheel_edges",
    "[integration][gameinput][publication][mouse][touch]") {
    input::program_builder builder{};
    REQUIRE(builder.set(input::source::touch_fallback,
        input::route{.kind = input::target_kind::wheel, .wheel = input::wheel_direction::down}));
    REQUIRE(builder.set(input::source::right_shoulder,
        input::route{.kind = input::target_kind::wheel, .wheel = input::wheel_direction::right}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The wheel remaps compile");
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
    const auto neutral = touch_pad_read(false, 101U, 1'010U, true);
    REQUIRE(fixture.source->on_callback(neutral) == publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);

    auto pressed = touch_pad_read(true, 102U, 1'020U, true);
    pressed.pad = make_pad(static_cast<button_mask>(gamepad_button::right_shoulder));
    REQUIRE(fixture.source->on_callback(pressed) == publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    const auto expected_edges = system_binding_bit(compiled, input::source::touch_fallback) |
                                system_binding_bit(compiled, input::source::right_shoulder);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].wheel_edges == expected_edges);

    fixture.source->set_callback_coverage(false);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].held == system_input::held_update::drop_touch);
    CHECK(sink.frames[2U].wheel_edges == 0U);
    CHECK(sink.frames[2U].active == 0U);
}

TEST_CASE("gameinput.publication.pending_touch_drop_precedes_a_wheel_observation",
    "[integration][gameinput][publication][mouse][touch]") {
    const auto mappings = touch_key_and_wheel_program();
    recording_system_input_sink sink{11U};
    discrete_input_tracker tracker{sink, mappings};
    tracker.set_connection(17U);
    REQUIRE(tracker.begin_generation({.generation = sink.generation, .cut = 100U}));
    const input::chord_state committed{};

    tracker.observe(touch_pad_read(false, 101U, 1'010U, true), true, true, committed);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);

    tracker.observe(touch_pad_read(true, 102U, 1'020U, true), true, true, committed);
    const auto press = tracker.take_pending_observation();
    REQUIRE(press.has_value());
    sink.submit(press.value_or(system_input::frame{}));
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].held == system_input::held_update::replace);
    CHECK(sink.frames[1U].active == system_binding_bit(mappings, input::source::touch_fallback));

    tracker.invalidate_touch();
    auto wheel_read = touch_pad_read(false, 103U, 1'030U, true);
    wheel_read.pad = make_pad(static_cast<button_mask>(gamepad_button::right_shoulder));
    tracker.observe(wheel_read, true, false, committed);

    // The mandatory release is submitted before the optional wheel pulse replaces the slot.
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].held == system_input::held_update::drop_touch);
    CHECK(sink.frames[2U].wheel_edges == 0U);

    const auto wheel = tracker.take_pending_observation();
    REQUIRE(wheel.has_value());
    sink.submit(wheel.value_or(system_input::frame{}));
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].held == system_input::held_update::unchanged);
    CHECK(
        sink.frames[3U].wheel_edges == system_binding_bit(mappings, input::source::right_shoulder));
}

TEST_CASE("gameinput.publication.touch_loss_and_physical_wheel_share_one_callback",
    "[integration][gameinput][publication][mouse][touch]") {
    const auto mappings = touch_key_and_wheel_program();
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{mappings,
        native_input_profile{.history = input_history_path::callback_capture,
            .reason = input_fallback_reason::none,
            .callback_coherent = true},
        &sink};
    REQUIRE(fixture.ready());
    fixture.source->set_callback_coverage(true);
    REQUIRE(fixture.source->begin_system_input_generation({.generation = 11U, .cut = 100U}));

    REQUIRE(fixture.source->on_callback(touch_pad_read(false, 101U, 1'010U, true)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);

    REQUIRE(fixture.source->on_callback(touch_pad_read(true, 102U, 1'020U, true)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    const auto touch_binding = system_binding_bit(mappings, input::source::touch_fallback);
    CHECK(sink.frames[1U].active == touch_binding);

    auto lost_touch_and_wheel =
        pad_read(make_pad(static_cast<button_mask>(gamepad_button::right_shoulder)), 103U, 1'030U);
    lost_touch_and_wheel.touch = input::touch_observation{
        .click_status = input::observation_status::unavailable,
        .contacts_status = input::observation_status::unsupported,
        .source_timestamp = 103U,
    };
    REQUIRE(fixture.source->on_callback(lost_touch_and_wheel) == publication_outcome::published);

    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].held == system_input::held_update::replace);
    CHECK(sink.frames[2U].active == 0U);
    CHECK(
        sink.frames[2U].wheel_edges == system_binding_bit(mappings, input::source::right_shoulder));
    CHECK(sink.frames[2U].observation_qpc == 1'030U);
}

TEST_CASE("gameinput.publication.system_input_generation_recovers_post_cut_callback_before_install",
    "[integration][gameinput][publication][keyboard]") {
    recording_system_input_sink sink{11U};
    const auto mappings = keyboard_face_bottom_program();
    const publication_fixture fixture{mappings, native_input_profile{}, &sink};
    REQUIRE(fixture.ready());
    const auto pressed = make_pad(static_cast<button_mask>(gamepad_button::south));
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 101U, 1'010U)) ==
            publication_outcome::published);

    // This callback may arrive after the clock cut was sampled but before the runtime
    // installs the generation. Its accepted raw lane must seed the new source state.
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[0U].observation_qpc == 1'010U);
    CHECK(sink.frames[0U].active == 0U);

    const auto delayed_ticket = fixture.source->before_system_input_seed();
    fixture.source->seed_system_input(delayed_ticket, pad_read(gamepad_state{}, 100U, 1'000U));
    REQUIRE(sink.frame_count == 1U);
    const auto published = fixture.connection.reader.read();
    REQUIRE(published.has_value());
    CHECK(published->sample.revision == 1U);

    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 103U, 1'030U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].active == system_binding_bit(mappings, input::source::face_bottom));
}

TEST_CASE("gameinput.publication.system_input_generation_pairs_cached_touch_release_with_pad",
    "[integration][gameinput][publication][keyboard]") {
    recording_system_input_sink sink{11U};
    const auto mappings = keyboard_touch_program();
    const publication_fixture fixture{mappings,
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

    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);

    REQUIRE(fixture.source->on_callback(touch_pad_read(true, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].active == system_binding_bit(mappings, input::source::touch_fallback));
}

TEST_CASE("gameinput.publication.discrete_tracker_is_not_created_without_system_routes",
    "[integration][gameinput][publication][keyboard]") {
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{input::program::identity(), native_input_profile{}, &sink};
    REQUIRE(fixture.ready());
    CHECK_FALSE(fixture.source->has_discrete_input_tracker());
    REQUIRE(fixture.source->on_callback(pad_read(make_pad(static_cast<button_mask>(
                gamepad_button::south)))) == publication_outcome::published);
    CHECK(sink.frame_count == 0U);
    CHECK(sink.reset_count == 0U);
}

TEST_CASE("gameinput.publication.system_input_timestamp_regression_resets_only_its_generation",
    "[integration][gameinput][publication][keyboard]") {
    recording_system_input_sink sink{11U};
    const publication_fixture fixture{keyboard_face_bottom_program(),
        native_input_profile{},
        &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));

    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 101U, 1'010U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::baseline);

    const auto pressed = make_pad(static_cast<button_mask>(gamepad_button::south));
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 102U, 1'020U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 2U);

    REQUIRE(fixture.source->on_callback(pad_read(gamepad_state{}, 101U, 1'030U)) ==
            publication_outcome::published);
    REQUIRE(sink.reset_count == 1U);
    CHECK(sink.resets[0U] == sink.generation);
    CHECK_FALSE(fixture.source->system_input_baseline_established());
    CHECK_FALSE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 103U}));

    sink.generation = 12U;
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 103U}));
    REQUIRE(fixture.source->on_callback(pad_read(pressed, 104U, 1'040U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[sink.frame_count - 1U].kind == system_input::frame_kind::baseline);
    CHECK(sink.frames[sink.frame_count - 1U].generation == 12U);
    CHECK(sink.frames[sink.frame_count - 1U].active == 0U);
}

TEST_CASE("gameinput.publication.system_input_post_cut_callback_wins_a_delayed_current_seed",
    "[integration][gameinput][publication][keyboard]") {
    recording_system_input_sink sink{11U};
    const auto mappings = keyboard_face_bottom_program();
    const publication_fixture fixture{mappings, native_input_profile{}, &sink};
    REQUIRE(fixture.ready());
    REQUIRE(fixture.source->begin_system_input_generation(
        system_input_generation_seed{.generation = sink.generation, .cut = 100U}));
    const auto current_ticket = fixture.source->before_system_input_seed();
    const auto pressed = make_pad(static_cast<button_mask>(gamepad_button::south));

    REQUIRE(fixture.source->on_callback(pad_read(pressed, 101U, 1'010U)) ==
            publication_outcome::published);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);
    const auto published = fixture.connection.reader.read();
    REQUIRE(published.has_value());
    fixture.source->seed_system_input(current_ticket, pad_read(gamepad_state{}, 102U, 1'020U));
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
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].active == system_binding_bit(mappings, input::source::face_bottom));
}

TEST_CASE("gameinput.publication.wheel_edges_are_independent_of_held_activity",
    "[integration][gameinput][publication][mouse]") {
    input::program_builder builder{keyboard_face_bottom_program()};
    REQUIRE(builder.set(input::source::right_shoulder,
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

    constexpr auto wheel_button = static_cast<button_mask>(gamepad_button::right_shoulder);
    constexpr auto key_button = static_cast<button_mask>(gamepad_button::south);
    const auto publish = [&](const auto buttons, const std::uint64_t timestamp) {
        REQUIRE(
            fixture.source->on_callback(pad_read(make_pad(buttons), timestamp, timestamp * 10U)) ==
            publication_outcome::published);
    };
    publish(wheel_button, 101U);
    publish(wheel_button, 102U);
    REQUIRE(sink.frame_count == 1U);
    CHECK(sink.frames[0U].kind == system_input::frame_kind::baseline);

    publish(button_mask{}, 103U);
    publish(static_cast<button_mask>(wheel_button | key_button), 104U);
    REQUIRE(sink.frame_count == 2U);
    CHECK(sink.frames[1U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[1U].held == system_input::held_update::replace);
    CHECK(sink.frames[1U].active == system_binding_bit(compiled, input::source::face_bottom));
    CHECK(
        sink.frames[1U].wheel_edges == system_binding_bit(compiled, input::source::right_shoulder));
    CHECK(sink.frames[1U].observation_qpc == 1'040U);

    publish(static_cast<button_mask>(wheel_button | key_button), 105U);
    publish(key_button, 106U);
    REQUIRE(sink.frame_count == 2U);
    publish(button_mask{}, 107U);
    REQUIRE(sink.frame_count == 3U);
    CHECK(sink.frames[2U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[2U].held == system_input::held_update::replace);
    CHECK(sink.frames[2U].active == 0U);
    publish(wheel_button, 108U);
    REQUIRE(sink.frame_count == 4U);
    CHECK(sink.frames[3U].kind == system_input::frame_kind::observation);
    CHECK(sink.frames[3U].held == system_input::held_update::unchanged);
    CHECK(
        sink.frames[3U].wheel_edges == system_binding_bit(compiled, input::source::right_shoulder));
}

} // namespace
