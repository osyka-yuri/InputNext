#include "source_test_support.hpp"
#include "support/gameinput/scripted_native.hpp"

#include "gameinput/history/capture.hpp"
#include "gameinput/history/capture_log.hpp"
#include "gameinput/history/source_cursor.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/native/port.hpp"
#include "gameinput/reading_parts.hpp"
#include "history/cursor.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"
#include "support/history/capture_test_access.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

namespace inputnext::gameinput_detail {
namespace {

using namespace std::chrono_literals;

struct pad_callback_run final {
    std::size_t count{};
    std::uint64_t first_qpc{};
    button_mask buttons{};
};

void append_pad_callbacks(history_capture& capture, pad_callback_run run) {
    for (std::size_t index = 0U; index < run.count; ++index) {
        const auto qpc = run.first_qpc + static_cast<std::uint64_t>(index);
        capture.on_callback(reading_parts{
            .pad = gamepad_state{.buttons = run.buttons},
            .source_timestamp_us = qpc,
            .observation_qpc = qpc,
        });
    }
}

[[nodiscard]] input::program chord_history_program(
    input::source modifier = input::source::left_shoulder) {
    input::program_builder builder;
    static_cast<void>(
        builder.add_chord((std::uint32_t{1U} << static_cast<std::uint8_t>(input::source::dpad_up)) |
                              (std::uint32_t{1U} << static_cast<std::uint8_t>(modifier)),
            input::route{.kind = input::target_kind::button, .button = gamepad_button::east}));
    return builder.build().value_or(input::program::identity());
}

TEST_CASE("gameinput.history.source_cursor_turns_seed_cuts_into_explicit_loss",
    "[component][gameinput][history][source]") {
    scripted_now = history_time{};
    SECTION("first guide seed cuts an active native cursor") {
        cursor_fixture fixture;
        fixture.capture->set_callback_coverage(true);
        REQUIRE(fixture.cursor.start(history_time{}).has_value());
        fixture.capture->on_seed(reading_parts{
            .guide = false,
            .source_timestamp_us = 100U,
            .observation_qpc = 100U,
        });

        CHECK(fixture.cursor.next(history_time{}).kind ==
              history_detail::cursor_step_kind::history_lost);
    }

    SECTION("changed pad seed cuts an active fallback cursor") {
        const auto zero = history_time{};
        cursor_fixture fixture;
        fixture.qualify_guide();
        fixture.capture->on_seed(reading_parts{
            .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::south)},
            .source_timestamp_us = 100U,
            .observation_qpc = 100U,
        });
        fixture.native.create_failures = 1U;
        REQUIRE(fixture.cursor.start(zero).has_value());

        fixture.capture->on_seed(reading_parts{
            .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::east)},
            .source_timestamp_us = 200U,
            .observation_qpc = 200U,
        });

        CHECK(fixture.cursor.next(zero + 100ms).kind ==
              history_detail::cursor_step_kind::history_lost);
    }
}

TEST_CASE("gameinput.history.source_cursor_drains_captured_prefix_before_exhaustion",
    "[component][gameinput][history][source]") {
    const auto zero = history_time{};
    scripted_now = zero;
    cursor_fixture fixture;
    fixture.qualify_guide();
    fixture.capture->on_seed(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::south)},
        .source_timestamp_us = 100U,
        .observation_qpc = 100U,
    });
    fixture.native.create_failures = 1U;
    REQUIRE(fixture.cursor.start(zero).has_value());

    fixture.capture->on_callback(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::east)},
        .source_timestamp_us = 200U,
        .observation_qpc = 200U,
    });
    history_capture_test_access::exhaust_log(*fixture.capture);

    const auto prefix = fixture.cursor.next(zero + 100ms);
    REQUIRE(prefix.kind == history_detail::cursor_step_kind::reading);
    CHECK(prefix.reading.state.buttons == static_cast<button_mask>(gamepad_button::east));
    CHECK(fixture.cursor.next(zero + 100ms).kind == history_detail::cursor_step_kind::exhausted);
}

TEST_CASE("gameinput.history.source_cursor_does_not_replay_terminal_capture_after_start",
    "[component][gameinput][history][source]") {
    const auto zero = history_time{};
    scripted_now = zero;
    cursor_fixture fixture;
    history_capture_test_access::set_next_position(*fixture.capture,
        std::numeric_limits<std::uint64_t>::max());
    fixture.capture->on_seed(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::south)},
        .source_timestamp_us = 100U,
        .observation_qpc = 100U,
    });
    REQUIRE(fixture.capture->snapshot().exhausted);

    fixture.native.create_failures = 1U;
    const auto seed = fixture.cursor.start(zero);
    REQUIRE(seed.has_value());
    CHECK(seed->baseline.state.buttons == static_cast<button_mask>(gamepad_button::south));
    CHECK(fixture.cursor.next(zero).kind == history_detail::cursor_step_kind::exhausted);
}

TEST_CASE("gameinput.history.source_cursor_falls_back_when_native_clock_seed_is_invalid",
    "[component][gameinput][history][source]") {
    scripted_now = history_time{};
    SECTION("valid fallback baseline and frequency") {
        cursor_fixture fixture;
        fixture.qualify_guide();
        fixture.capture->on_seed(reading_parts{
            .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::south)},
            .source_timestamp_us = 100U,
            .observation_qpc = 100U,
        });
        fixture.native.history.seed.qpc_frequency = 0U;

        const auto seed = fixture.cursor.start(history_time{});
        REQUIRE(seed.has_value());
        CHECK(seed->source == history_source_kind::callback_capture);
        CHECK(seed->qpc_frequency == fixture.native.frequency);
    }

    SECTION("no fallback baseline keeps clock failure pending") {
        cursor_fixture fixture;
        fixture.capture->set_callback_coverage(true);
        fixture.native.history.seed.qpc_frequency = 0U;

        const auto seed = fixture.cursor.start(history_time{});
        if (seed.has_value()) {
            FAIL("an invalid native clock without a fallback baseline must not start");
        } else {
            CHECK(seed.error().code == history_error::clock_discontinuity);
        }
    }
}

TEST_CASE("gameinput.history.chord_fallback_pins_committed_baseline_and_capture_position",
    "[component][gameinput][history][source][chord]") {
    scripted_now = history_time{};
    const auto mappings = chord_history_program();
    const auto capture = std::make_unique<history_capture>(mappings);
    int device{};
    scripted_native native;
    source_history_cursor cursor(native, native_device_handle{&device}, *capture);
    source_history_cursor_test_access::use_scripted_clock(cursor);
    native.create_failures = 1U;
    capture->set_callback_coverage(true);
    capture->on_seed(
        reading_parts{
            .pad = gamepad_state{},
            .source_timestamp_us = 100U,
            .observation_qpc = 100U,
        },
        gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::south)});

    test_gate gate;
    native.frequency_gate = &gate;
    auto seed = history_result<history_detail::cursor_seed>{};
    gated_thread starter{gate, [&] { seed = cursor.start(history_time{}); }};
    REQUIRE(starter.wait_until_entered_for(1s));
    capture->on_callback(
        reading_parts{
            .pad = gamepad_state{},
            .source_timestamp_us = 200U,
            .observation_qpc = 200U,
        },
        gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::west)});
    starter.finish();
    native.frequency_gate = nullptr;

    REQUIRE(seed.has_value());
    CHECK(seed->source == history_source_kind::callback_capture);
    CHECK(seed->baseline.state.buttons == static_cast<button_mask>(gamepad_button::south));
    const auto appended = cursor.next(history_time{});
    REQUIRE(appended.kind == history_detail::cursor_step_kind::reading);
    CHECK(appended.reading.state.buttons == static_cast<button_mask>(gamepad_button::west));
    CHECK(appended.reading.effective_qpc == 200U);
}

TEST_CASE("gameinput.history.chord_fallback_preserves_the_snapshot_before_native_start",
    "[component][gameinput][history][source][chord]") {
    scripted_now = history_time{};
    const auto capture = std::make_unique<history_capture>(chord_history_program());
    int device{};
    scripted_native native;
    source_history_cursor cursor(native, native_device_handle{&device}, *capture);
    source_history_cursor_test_access::use_scripted_clock(cursor);
    capture->set_callback_coverage(true);
    constexpr auto south = static_cast<button_mask>(gamepad_button::south);
    constexpr auto west = static_cast<button_mask>(gamepad_button::west);
    capture->on_seed(
        reading_parts{
            .pad = gamepad_state{},
            .source_timestamp_us = 100U,
            .observation_qpc = 100U,
        },
        gamepad_state{.buttons = south});

    SECTION("native recovery fails") {
        native.history.seed.baseline.state.buttons =
            static_cast<button_mask>(gamepad_button::dpad_up);
    }
    SECTION("native recovery returns an anchor at the connection boundary") {
        native.history.seed.baseline.source_timestamp_us = 100U;
    }

    test_gate gate;
    native.history.start_gate = &gate;
    auto seed = history_result<history_detail::cursor_seed>{};
    gated_thread starter{gate, [&] { seed = cursor.start(history_time{}); }};
    REQUIRE(starter.wait_until_entered_for(1s));
    capture->on_callback(
        reading_parts{
            .pad = gamepad_state{.buttons = west},
            .source_timestamp_us = 200U,
            .observation_qpc = 200U,
        },
        gamepad_state{.buttons = west});
    starter.finish();
    native.history.start_gate = nullptr;

    REQUIRE(seed.has_value());
    CHECK(seed->source == history_source_kind::callback_capture);
    CHECK(seed->baseline.state.buttons == south);
    CHECK(seed->baseline.effective_qpc == 100U);
    const auto appended = cursor.next(history_time{});
    REQUIRE(appended.kind == history_detail::cursor_step_kind::reading);
    CHECK(appended.reading.state.buttons == west);
    CHECK(appended.reading.effective_qpc == 200U);
}

TEST_CASE("gameinput.history.chord_capture_cannot_reuse_a_previous_projection_for_a_new_frame",
    "[component][gameinput][history][source][chord]") {
    scripted_now = history_time{};
    const auto capture = std::make_unique<history_capture>(chord_history_program());
    int device{};
    scripted_native native;
    source_history_cursor cursor(native, native_device_handle{&device}, *capture);
    source_history_cursor_test_access::use_scripted_clock(cursor);
    native.create_failures = 1U;
    capture->set_callback_coverage(true);
    capture->on_seed(
        reading_parts{
            .pad = gamepad_state{},
            .source_timestamp_us = 100U,
            .observation_qpc = 100U,
        },
        gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::east)});
    const auto seed = cursor.start(history_time{});
    REQUIRE(seed.has_value());
    REQUIRE(seed->source == history_source_kind::callback_capture);

    capture->on_callback(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::west)},
        .source_timestamp_us = 101U,
        .observation_qpc = 101U,
    });

    CHECK(cursor.next(history_time{}).kind == history_detail::cursor_step_kind::history_lost);
    CHECK_FALSE(capture->snapshot().fallback_baseline.has_value());
}

TEST_CASE("gameinput.history.chord_native_cut_during_read_discards_the_pending_frame",
    "[component][gameinput][history][source][chord]") {
    scripted_now = history_time{};
    const auto capture = std::make_unique<history_capture>(chord_history_program());
    int device{};
    scripted_native native;
    source_history_cursor cursor(native, native_device_handle{&device}, *capture);
    source_history_cursor_test_access::use_scripted_clock(cursor);
    capture->on_seed(
        reading_parts{
            .pad = gamepad_state{},
            .source_timestamp_us = 100U,
            .observation_qpc = 100U,
        },
        gamepad_state{});
    native.history.seed.baseline.source_timestamp_us = 110U;
    native.history.seed.baseline.observation_qpc = 110U;
    const auto seed = cursor.start(history_time{});
    REQUIRE(seed.has_value());
    REQUIRE(seed->source == history_source_kind::native_history);

    constexpr auto west = static_cast<button_mask>(gamepad_button::west);
    native.history.steps[0] = reading_step(west, 150U, 150U);
    native.history.step_count = 1U;
    test_gate gate;
    native.history.next_gate = &gate;
    history_detail::cursor_step step;
    gated_thread reader{gate, [&] { step = cursor.next(history_time{}); }};
    REQUIRE(reader.wait_until_entered_for(1s));
    capture->on_seed(
        reading_parts{
            .pad = gamepad_state{.buttons = west},
            .source_timestamp_us = 120U,
            .observation_qpc = 120U,
        },
        gamepad_state{.buttons = west});
    reader.finish();
    native.history.next_gate = nullptr;
    CHECK(step.kind == history_detail::cursor_step_kind::history_lost);

    const auto restarted = cursor.start(history_time{});
    REQUIRE(restarted.has_value());
    CHECK(restarted->source == history_source_kind::callback_capture);
    CHECK(restarted->baseline.state.buttons == west);
    CHECK(restarted->baseline.effective_qpc == 120U);
}

TEST_CASE("gameinput.history.chord_native_anchor_must_follow_connection_start",
    "[component][gameinput][history][source][chord]") {
    scripted_now = history_time{};
    const auto mappings = chord_history_program();

    SECTION("an equal timestamp cannot prove an anchor after the first accepted pad") {
        const auto capture = std::make_unique<history_capture>(mappings);
        int device{};
        scripted_native native;
        source_history_cursor cursor(native, native_device_handle{&device}, *capture);
        source_history_cursor_test_access::use_scripted_clock(cursor);
        capture->on_seed(
            reading_parts{
                .pad = gamepad_state{},
                .source_timestamp_us = 100U,
                .observation_qpc = 100U,
            },
            gamepad_state{});

        const auto seed = cursor.start(history_time{});

        REQUIRE(seed.has_value());
        CHECK(seed.value().source == history_source_kind::callback_capture);
    }

    SECTION("a later neutral anchor on the same connection is accepted") {
        const auto capture = std::make_unique<history_capture>(mappings);
        int device{};
        scripted_native native;
        source_history_cursor cursor(native, native_device_handle{&device}, *capture);
        source_history_cursor_test_access::use_scripted_clock(cursor);
        capture->on_seed(
            reading_parts{
                .pad = gamepad_state{},
                .source_timestamp_us = 100U,
                .observation_qpc = 100U,
            },
            gamepad_state{});
        capture->on_callback(
            reading_parts{
                .pad = gamepad_state{},
                .source_timestamp_us = 101U,
                .observation_qpc = 101U,
            },
            gamepad_state{});
        native.history.seed.baseline.source_timestamp_us = 101U;
        native.history.seed.baseline.observation_qpc = 101U;

        const auto seed = cursor.start(history_time{});

        REQUIRE(seed.has_value());
        CHECK(seed.value().source == history_source_kind::native_history);
    }

    SECTION("a later cut with an older timestamp cannot move the connection boundary") {
        const auto capture = std::make_unique<history_capture>(mappings);
        int device{};
        scripted_native native;
        source_history_cursor cursor(native, native_device_handle{&device}, *capture);
        source_history_cursor_test_access::use_scripted_clock(cursor);
        capture->on_seed(
            reading_parts{
                .pad = gamepad_state{},
                .source_timestamp_us = 100U,
                .observation_qpc = 100U,
            },
            gamepad_state{});
        capture->on_seed(
            reading_parts{
                .pad = gamepad_state{},
                .source_timestamp_us = 90U,
                .observation_qpc = 101U,
            },
            gamepad_state{});
        native.history.seed.baseline.source_timestamp_us = 95U;
        native.history.seed.baseline.observation_qpc = 102U;

        const auto seed = cursor.start(history_time{});

        REQUIRE(seed.has_value());
        CHECK(seed->source == history_source_kind::callback_capture);
        CHECK(seed->baseline.effective_qpc == 101U);
    }
}

TEST_CASE("gameinput.history.chord_native_touch_anchor_must_follow_current_click_evidence",
    "[component][gameinput][history][source][chord]") {
    scripted_now = history_time{};
    const auto capture =
        std::make_unique<history_capture>(chord_history_program(input::source::touch_left),
            touch_profile(input_history_path::composite));
    int device{};
    scripted_native native;
    native.allow_composite_history = true;
    source_history_cursor cursor(native, native_device_handle{&device}, *capture);
    source_history_cursor_test_access::use_scripted_clock(cursor);
    capture->set_callback_coverage(true);
    capture->on_seed(
        reading_parts{
            .pad = gamepad_state{},
            .source_timestamp_us = 100U,
            .observation_qpc = 100U,
            .resolved_touch = input::touch_snapshot{.epoch = 1U, .first_accepted_timestamp = 100U},
        },
        gamepad_state{});
    capture->invalidate_touch(input::touch_snapshot{.awaiting_release = true, .epoch = 2U},
        input_fallback_reason::epoch_changed,
        false,
        gamepad_state{});
    capture->on_callback(
        reading_parts{
            .pad = gamepad_state{},
            .source_timestamp_us = 120U,
            .observation_qpc = 120U,
            .resolved_touch = input::touch_snapshot{.epoch = 2U, .first_accepted_timestamp = 120U},
        },
        gamepad_state{});
    native.history.seed.baseline.source_timestamp_us = 110U;
    native.history.seed.baseline.observation_qpc = 110U;

    const auto seed = cursor.start(history_time{});

    REQUIRE(seed.has_value());
    CHECK(seed->source == history_source_kind::callback_capture);
    CHECK(seed->baseline.effective_qpc == 120U);
}

TEST_CASE("gameinput.history.source_cursor_skips_pad_capture_and_reports_guide_overwrite",
    "[component][gameinput][history][source]") {
    scripted_now = history_time{};
    SECTION("overwritten pad captures take one bounded progress step") {
        cursor_fixture fixture;
        fixture.qualify_guide();
        REQUIRE(fixture.cursor.start(history_time{}).has_value());

        for (std::size_t index = 0U; index < history_capture_capacity + 1U; ++index) {
            const auto value = static_cast<std::uint64_t>(index) + 101U;
            fixture.capture->on_callback(reading_parts{
                .pad = gamepad_state{.buttons = 1U},
                .source_timestamp_us = value,
                .observation_qpc = value,
            });
        }

        CHECK(
            fixture.cursor.next(history_time{}).kind == history_detail::cursor_step_kind::progress);
    }

    SECTION("overwritten guide control is explicit loss") {
        cursor_fixture fixture;
        fixture.qualify_guide();
        REQUIRE(fixture.cursor.start(history_time{}).has_value());

        fixture.capture->on_callback(reading_parts{
            .guide = true,
            .source_timestamp_us = 101U,
            .observation_qpc = 101U,
        });
        for (std::size_t index = 0U; index < history_capture_capacity; ++index) {
            const auto value = static_cast<std::uint64_t>(index) + 102U;
            fixture.capture->on_callback(reading_parts{
                .pad = gamepad_state{.buttons = 1U},
                .source_timestamp_us = value,
                .observation_qpc = value,
            });
        }

        CHECK(fixture.cursor.next(history_time{}).kind ==
              history_detail::cursor_step_kind::history_lost);
    }
}

TEST_CASE("gameinput.history.fallback_overwrite_with_cuts_and_restart_is_unknown_zero",
    "[component][gameinput][history][source]") {
    const auto zero = history_time{};
    scripted_now = zero;
    cursor_fixture fixture;
    fixture.native.create_failures = 2U;
    fixture.qualify_guide();
    fixture.capture->on_seed(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::south)},
        .source_timestamp_us = 200U,
        .observation_qpc = 200U,
    });
    const auto seed = fixture.cursor.start(zero);
    REQUIRE(seed.has_value());
    CHECK(seed->source == history_source_kind::callback_capture);

    append_pad_callbacks(*fixture.capture,
        pad_callback_run{
            .count = 64U,
            .first_qpc = 300U,
            .buttons = static_cast<button_mask>(gamepad_button::south),
        });
    fixture.capture->on_seed(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::east)},
        .source_timestamp_us = 500U,
        .observation_qpc = 500U,
    });
    append_pad_callbacks(*fixture.capture,
        pad_callback_run{
            .count = history_capture_capacity + 1U,
            .first_qpc = 600U,
            .buttons = static_cast<button_mask>(gamepad_button::south),
        });

    const auto overwritten = fixture.cursor.next(zero);
    CHECK(overwritten.kind == history_detail::cursor_step_kind::history_lost);
    CHECK(overwritten.loss == history_loss::unknown);
    CHECK(overwritten.lost_count == 0U);

    const auto restarted = fixture.cursor.start(zero);
    REQUIRE(restarted.has_value());
    CHECK(restarted->source == history_source_kind::callback_capture);
    fixture.capture->on_seed(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::east)},
        .source_timestamp_us = 20'000U,
        .observation_qpc = 20'000U,
    });
    append_pad_callbacks(*fixture.capture,
        pad_callback_run{
            .count = history_capture_capacity + 1U,
            .first_qpc = 20'100U,
            .buttons = static_cast<button_mask>(gamepad_button::south),
        });

    const auto restarted_overwrite = fixture.cursor.next(zero);
    CHECK(restarted_overwrite.kind == history_detail::cursor_step_kind::history_lost);
    CHECK(restarted_overwrite.loss == history_loss::unknown);
    CHECK(restarted_overwrite.lost_count == 0U);
}

TEST_CASE("gameinput.history.source_cursor_fallback_freezes_horizon_and_promotes_at_fixed_cut",
    "[component][gameinput][history][source]") {
    const auto zero = history_time{};
    scripted_now = zero;
    cursor_fixture fixture;
    fixture.qualify_guide();
    fixture.capture->on_seed(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::south)},
        .source_timestamp_us = 100U,
        .observation_qpc = 100U,
    });
    fixture.native.create_failures = 2U;

    const auto seed = fixture.cursor.start(zero);
    REQUIRE(seed.has_value());
    CHECK(seed->source == history_source_kind::callback_capture);
    CHECK(seed->baseline.effective_qpc == 100U);
    CHECK(fixture.cursor.next(zero + 500ms).checkpoint_qpc == 100U);
    CHECK(fixture.cursor.next(zero + 750ms).checkpoint_qpc == 100U);

    fixture.capture->on_callback(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::east)},
        .source_timestamp_us = 200U,
        .observation_qpc = 200U,
    });
    const auto pad = fixture.cursor.next(zero + 800ms);
    REQUIRE(pad.kind == history_detail::cursor_step_kind::reading);
    CHECK(pad.reading.effective_qpc == 200U);
    CHECK(fixture.cursor.next(zero + 800ms).checkpoint_qpc == 200U);

    scripted_now = zero + 3s;
    CHECK(fixture.cursor.next(zero + 1s).kind == history_detail::cursor_step_kind::progress);
    CHECK(fixture.native.create_count == 2U);

    fixture.native.create_failures = 0U;
    CHECK(fixture.cursor.next(zero + 3999ms).kind == history_detail::cursor_step_kind::caught_up);
    CHECK(fixture.native.create_count == 2U);

    fixture.native.history.quiet_checkpoint_qpc = 400U;
    CHECK(fixture.cursor.next(zero + 4s).kind == history_detail::cursor_step_kind::progress);
    CHECK(fixture.native.create_count == 3U);

    fixture.capture->on_callback(reading_parts{
        .pad = gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::west)},
        .source_timestamp_us = 300U,
        .observation_qpc = 300U,
    });
    CHECK(fixture.cursor.next(zero + 4s).kind == history_detail::cursor_step_kind::history_lost);

    const auto restarted = fixture.cursor.start(zero + 4s);
    REQUIRE(restarted.has_value());
    CHECK(restarted->source == history_source_kind::native_history);
    CHECK(fixture.cursor.next(zero + 4s).kind == history_detail::cursor_step_kind::caught_up);
}

} // namespace
} // namespace inputnext::gameinput_detail
