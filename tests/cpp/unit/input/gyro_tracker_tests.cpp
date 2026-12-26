#include "input/gyro_settings.hpp"
#include "input/gyro_tracker.hpp"
#include "input/gyro_velocity.hpp"
#include "input/pointer_intent.hpp"
#include "input/sources.hpp"
#include "input/system_input_events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <inputnext/gamepad_state.hpp>

#include <cstdint>

using namespace inputnext;
using namespace inputnext::input;

namespace {

[[nodiscard]] pointer_intent observe_pad(gyro_tracker& tracker,
    const std::uint64_t timestamp,
    const std::uint64_t qpc,
    const gamepad_state& pad) {
    return tracker.observe({.timestamp_us = timestamp, .observation_qpc = qpc, .pad = &pad});
}

[[nodiscard]] pointer_intent observe_sensor(gyro_tracker& tracker,
    const std::uint64_t timestamp,
    const std::uint64_t qpc,
    const gyro_velocity& velocity) {
    return tracker.observe(
        {.timestamp_us = timestamp, .observation_qpc = qpc, .velocity = &velocity});
}

[[nodiscard]] pointer_intent observe_combined(gyro_tracker& tracker,
    const std::uint64_t timestamp,
    const std::uint64_t qpc,
    const gamepad_state& pad,
    const gyro_velocity& velocity) {
    return tracker.observe(
        {.timestamp_us = timestamp, .observation_qpc = qpc, .pad = &pad, .velocity = &velocity});
}

} // namespace

TEST_CASE("input.gyro_tracker_requires_neutral_then_repress_and_first_sample_only_readies",
    "[unit][input][gyro]") {
    const gyro_settings settings{.enabled = true, .activation = source::face_bottom};
    gyro_tracker tracker{settings};
    tracker.reset(100U);
    const gamepad_state held{.buttons = static_cast<button_mask>(gamepad_button::south)};
    const gamepad_state neutral{};
    const gyro_velocity velocity{.x = 1.0F, .y = -1.0F, .z = 0.25F};

    CHECK(!tracker.engaged());
    CHECK(observe_pad(tracker, 101U, 1'001U, held).kind == pointer_intent_kind::none);
    CHECK(!tracker.engaged());
    CHECK(observe_pad(tracker, 102U, 1'002U, neutral).kind == pointer_intent_kind::none);
    CHECK(observe_pad(tracker, 103U, 1'003U, held).kind == pointer_intent_kind::none);
    CHECK(tracker.engaged());

    const auto equal_time_sensor = observe_sensor(tracker, 103U, 1'004U, velocity);
    CHECK(equal_time_sensor.kind == pointer_intent_kind::none);
    CHECK(tracker.engaged());

    const auto ready = observe_sensor(tracker, 104U, 1'005U, velocity);
    CHECK(ready.kind == pointer_intent_kind::ready);
    CHECK(ready.observation_accepted);
    CHECK(tracker.engaged());
}

TEST_CASE("input.gyro_tracker_integrates_signed_axes_with_deadzone_fraction_and_oldest_stamp",
    "[unit][input][gyro]") {
    const gyro_settings settings{.enabled = true,
        .activation = source::left_trigger,
        .threshold = 0.5,
        .sensitivity_x = 200.0,
        .sensitivity_y = 100.0,
        .deadzone = 0.2};
    gyro_tracker tracker{settings};
    tracker.reset(1U);
    const gamepad_state neutral{};
    const gamepad_state held{.left_trigger = 0.7F};
    const gyro_velocity first{.x = 0.0F, .y = 1.0F};
    const gyro_velocity below_deadzone{.x = 0.0F, .y = 0.1F};

    CHECK(observe_pad(tracker, 2U, 20U, neutral).kind == pointer_intent_kind::none);
    REQUIRE(observe_combined(tracker, 3U, 30U, held, first).kind == pointer_intent_kind::ready);
    const auto initial_motion = observe_sensor(tracker, 10'003U, 100U, first);
    REQUIRE(initial_motion.kind == pointer_intent_kind::move);
    CHECK(initial_motion.dx == -1); // 1.6 counts, with a fractional remainder.
    CHECK(initial_motion.dy == 0);
    CHECK(initial_motion.previous_observation_stamp == 30U);

    CHECK(observe_sensor(tracker, 10'003U, 101U, first).kind == pointer_intent_kind::none);
    CHECK(observe_pad(tracker, 19'003U, 105U, held).kind == pointer_intent_kind::none);
    CHECK(observe_sensor(tracker, 20'003U, 110U, below_deadzone).kind == pointer_intent_kind::none);
    CHECK(observe_pad(tracker, 29'003U, 115U, held).kind == pointer_intent_kind::none);
    const auto after_deadzone = observe_sensor(tracker, 30'003U, 120U, first);
    REQUIRE(after_deadzone.kind == pointer_intent_kind::move);
    CHECK(after_deadzone.dx == -2);
    CHECK(after_deadzone.dy == 0);
    CHECK(after_deadzone.previous_observation_stamp == 110U);

    const gyro_velocity opposite{.x = -2.0F, .y = 0.0F};
    const auto vertical = observe_sensor(tracker, 40'003U, 130U, opposite);
    REQUIRE(vertical.kind == pointer_intent_kind::move);
    CHECK(vertical.dx == 0);
    CHECK(vertical.dy == 1);
}

TEST_CASE("input.gyro_tracker_same_timestamp_release_revokes_ready_and_reset_needs_neutral",
    "[unit][input][gyro]") {
    const gyro_settings settings{.enabled = true, .activation = source::face_bottom};
    gyro_tracker tracker{settings};
    tracker.reset(10U);
    const gamepad_state neutral{};
    const gamepad_state held{.buttons = static_cast<button_mask>(gamepad_button::south)};
    const gyro_velocity velocity{.y = 1.0F};

    CHECK(observe_pad(tracker, 11U, 111U, neutral).kind == pointer_intent_kind::none);
    REQUIRE(
        observe_combined(tracker, 12U, 112U, held, velocity).kind == pointer_intent_kind::ready);
    CHECK(observe_sensor(tracker, 20U, 120U, velocity).kind == pointer_intent_kind::none);

    const auto released = observe_pad(tracker, 20U, 121U, neutral);
    CHECK(released.kind == pointer_intent_kind::lost);
    CHECK(!tracker.engaged());
    CHECK(observe_pad(tracker, 21U, 122U, held).kind == pointer_intent_kind::none);
    CHECK(tracker.engaged());

    tracker.reset(21U);
    CHECK(!tracker.engaged());
    CHECK(observe_pad(tracker, 21U, 125U, held).kind == pointer_intent_kind::none);
    CHECK(observe_pad(tracker, 22U, 126U, held).kind == pointer_intent_kind::none);
    CHECK(!tracker.engaged());
    CHECK(observe_pad(tracker, 23U, 127U, neutral).kind == pointer_intent_kind::none);
    CHECK(observe_pad(tracker, 24U, 128U, held).kind == pointer_intent_kind::none);
    CHECK(tracker.engaged());
}

TEST_CASE("input.gyro_tracker_honors_equal_timestamp_release_but_ignores_equal_timestamp_press",
    "[unit][input][gyro]") {
    const gyro_settings settings{.enabled = true, .activation = source::face_bottom};
    gyro_tracker tracker{settings};
    tracker.reset(10U);
    const gamepad_state neutral{};
    const gamepad_state held{.buttons = static_cast<button_mask>(gamepad_button::south)};
    const gyro_velocity velocity{.y = 1.0F};

    CHECK(observe_pad(tracker, 11U, 111U, neutral).kind == pointer_intent_kind::none);
    CHECK(observe_pad(tracker, 11U, 112U, held).kind == pointer_intent_kind::none);
    CHECK(!tracker.engaged());
    REQUIRE(
        observe_combined(tracker, 12U, 120U, held, velocity).kind == pointer_intent_kind::ready);

    const auto released = observe_pad(tracker, 12U, 121U, neutral);
    CHECK(released.kind == pointer_intent_kind::lost);
    CHECK(!tracker.engaged());
}

TEST_CASE("input.gyro_tracker_loses_on_gap_failure_and_missing_qpc", "[unit][input][gyro]") {
    const gyro_settings settings{.enabled = true, .activation = source::face_bottom};
    const gamepad_state neutral{};
    const gamepad_state held{.buttons = static_cast<button_mask>(gamepad_button::south)};
    const gyro_velocity velocity{.y = 1.0F};

    SECTION("integration gap") {
        gyro_tracker tracker{settings};
        tracker.reset(1U);
        CHECK(observe_pad(tracker, 2U, 2U, neutral).kind == pointer_intent_kind::none);
        REQUIRE(
            observe_combined(tracker, 3U, 3U, held, velocity).kind == pointer_intent_kind::ready);
        CHECK(observe_sensor(tracker, 53'004U, 4U, velocity).kind == pointer_intent_kind::lost);
        CHECK(!tracker.engaged());
        CHECK(observe_combined(tracker, 54'004U, 5U, held, velocity).kind ==
              pointer_intent_kind::none);
        CHECK(observe_pad(tracker, 55'004U, 6U, neutral).kind == pointer_intent_kind::none);
        CHECK(observe_combined(tracker, 56'004U, 7U, held, velocity).kind ==
              pointer_intent_kind::ready);
    }
    SECTION("sensor failure") {
        gyro_tracker tracker{settings};
        tracker.reset(1U);
        CHECK(observe_pad(tracker, 2U, 2U, neutral).kind == pointer_intent_kind::none);
        REQUIRE(
            observe_combined(tracker, 3U, 3U, held, velocity).kind == pointer_intent_kind::ready);
        CHECK(tracker.observe({.timestamp_us = 4U, .observation_qpc = 4U, .sensor_failed = true})
                  .kind == pointer_intent_kind::lost);
    }
    SECTION("zero qpc") {
        gyro_tracker tracker{settings};
        tracker.reset(1U);
        CHECK(observe_pad(tracker, 2U, 2U, neutral).kind == pointer_intent_kind::none);
        REQUIRE(
            observe_combined(tracker, 3U, 3U, held, velocity).kind == pointer_intent_kind::ready);
        CHECK(tracker.observe({.timestamp_us = 4U, .observation_qpc = 0U, .velocity = &velocity})
                  .kind == pointer_intent_kind::lost);
        CHECK(!tracker.engaged());
    }
}

TEST_CASE("input.gyro_tracker_skips_sensor_gaps_and_resumes_from_the_new_sample",
    "[unit][input][gyro]") {
    const gyro_settings settings{.enabled = true,
        .activation = source::face_bottom,
        .sensitivity_x = 2'000.0,
        .deadzone = 0.0};
    gyro_tracker tracker{settings};
    tracker.reset(0U);
    const gamepad_state neutral{};
    const gamepad_state held{.buttons = static_cast<button_mask>(gamepad_button::south)};
    const gyro_velocity velocity{.y = 1.0F};

    CHECK(observe_pad(tracker, 1U, 1U, neutral).kind == pointer_intent_kind::none);
    REQUIRE(observe_combined(tracker, 2U, 2U, held, velocity).kind == pointer_intent_kind::ready);
    const auto initial = observe_sensor(tracker, 10'002U, 10'002U, velocity);
    REQUIRE(initial.kind == pointer_intent_kind::move);
    CHECK(initial.dx == -20);

    // A 25 ms gap is discarded even though the trigger remains held.
    const auto sensor_gap = observe_sensor(tracker, 35'002U, 35'002U, velocity);
    CHECK(sensor_gap.kind == pointer_intent_kind::none);
    CHECK(sensor_gap.observation_accepted);
    CHECK(tracker.engaged());

    // A separate unchanged pad sample just before the next sensor does not affect its interval.
    CHECK(observe_pad(tracker, 44'002U, 44'002U, held).kind == pointer_intent_kind::none);
    const auto recovered = observe_sensor(tracker, 45'002U, 45'002U, velocity);
    REQUIRE(recovered.kind == pointer_intent_kind::move);
    CHECK(recovered.dx == -20);
    CHECK(recovered.previous_observation_stamp == 35'002U);

    // A 20 ms sensor interval is also reseeded, even when pad evidence is current.
    const auto threshold_gap = observe_combined(tracker, 65'002U, 65'002U, held, velocity);
    CHECK(threshold_gap.kind == pointer_intent_kind::none);
    CHECK(threshold_gap.observation_accepted);
    CHECK(tracker.engaged());
    CHECK(observe_sensor(tracker, 65'003U, 65'003U, velocity).kind == pointer_intent_kind::none);
    const auto no_catchup = observe_sensor(tracker, 75'003U, 75'003U, velocity);
    REQUIRE(no_catchup.kind == pointer_intent_kind::move);
    CHECK(no_catchup.dx == -20);
}

TEST_CASE("input.gyro_tracker_rearms_only_from_observations_newer_than_the_stream_failure",
    "[unit][input][gyro]") {
    gyro_tracker tracker{gyro_settings{.enabled = true}};
    const gamepad_state neutral{};
    const gamepad_state held{.left_trigger = 1.0F};
    const gyro_velocity velocity{.y = 1.0F};
    CHECK(observe_pad(tracker, 1U, 1U, neutral).kind == pointer_intent_kind::none);
    REQUIRE(observe_combined(tracker, 2U, 2U, held, velocity).kind == pointer_intent_kind::ready);

    SECTION("a delayed pad reading cannot supersede a newer sensor reading") {
        REQUIRE(observe_sensor(tracker, 30U, 30U, velocity).observation_accepted);
        CHECK(observe_pad(tracker, 20U, 31U, neutral).kind == pointer_intent_kind::lost);
        CHECK(observe_pad(tracker, 25U, 32U, held).kind == pointer_intent_kind::none);
    }
    SECTION("a failed reading closes the earlier portion of the stream") {
        CHECK(tracker.observe({.timestamp_us = 30U, .observation_qpc = 30U, .sensor_failed = true})
                  .kind == pointer_intent_kind::lost);
        CHECK(observe_pad(tracker, 20U, 31U, neutral).kind == pointer_intent_kind::none);
        CHECK(observe_pad(tracker, 25U, 32U, held).kind == pointer_intent_kind::none);
    }

    CHECK(observe_combined(tracker, 40U, 40U, held, velocity).kind == pointer_intent_kind::none);
    CHECK(!tracker.engaged());
    CHECK(observe_pad(tracker, 41U, 41U, neutral).kind == pointer_intent_kind::none);
    CHECK(observe_combined(tracker, 42U, 42U, held, velocity).kind == pointer_intent_kind::ready);
}

TEST_CASE("input.gyro_tracker_limits_initial_and_running_sensor_silence", "[unit][input][gyro]") {
    gyro_tracker tracker{gyro_settings{.enabled = true}};
    const gamepad_state neutral{};
    const gamepad_state held{.left_trigger = 1.0F};
    const gyro_velocity velocity{.y = 1.0F};
    static_cast<void>(observe_pad(tracker, 1U, 1U, neutral));
    static_cast<void>(observe_pad(tracker, 2U, 2U, held));
    REQUIRE(tracker.engaged());
    CHECK_FALSE(tracker.sensor_overdue(1U));
    CHECK_FALSE(tracker.sensor_overdue(150'002U));
    CHECK(tracker.sensor_overdue(150'003U));

    SECTION("held pad updates do not extend the first sample deadline") {
        static_cast<void>(observe_pad(tracker, 140'000U, 3U, held));
        CHECK(observe_sensor(tracker, 150'003U, 4U, velocity).kind == pointer_intent_kind::none);
    }
    SECTION("the running deadline follows the sensor, not repeated held pad updates") {
        REQUIRE(observe_sensor(tracker, 150'002U, 3U, velocity).kind == pointer_intent_kind::ready);
        CHECK_FALSE(tracker.sensor_overdue(200'002U));
        CHECK(observe_pad(tracker, 200'003U, 4U, held).kind == pointer_intent_kind::lost);
    }
    SECTION("a release after a gap still arms the next press") {
        REQUIRE(observe_sensor(tracker, 150'002U, 3U, velocity).kind == pointer_intent_kind::ready);
        CHECK(observe_pad(tracker, 200'003U, 4U, neutral).kind == pointer_intent_kind::lost);
        CHECK(observe_combined(tracker, 201'000U, 5U, held, velocity).kind ==
              pointer_intent_kind::ready);
        return;
    }
    CHECK_FALSE(tracker.engaged());
    CHECK(
        observe_combined(tracker, 210'000U, 5U, held, velocity).kind == pointer_intent_kind::none);
    static_cast<void>(observe_pad(tracker, 220'000U, 6U, neutral));
    CHECK(
        observe_combined(tracker, 230'000U, 7U, held, velocity).kind == pointer_intent_kind::ready);
}

TEST_CASE("input.gyro_tracker_tracks_an_unchanged_trigger_during_a_sustained_sensor_only_stream",
    "[unit][input][gyro]") {
    const gyro_settings settings{.enabled = true, .deadzone = 0.0};
    gyro_tracker tracker{settings};
    tracker.reset(0U);
    const gamepad_state neutral{};
    const gamepad_state held{.left_trigger = 1.0F};
    const gyro_velocity velocity{.y = 1.0F};

    CHECK(observe_pad(tracker, 1U, 1U, neutral).kind == pointer_intent_kind::none);
    CHECK(observe_pad(tracker, 2U, 2U, held).kind == pointer_intent_kind::none);
    constexpr std::uint64_t first_sensor_us{120'002U};
    REQUIRE(observe_sensor(tracker, first_sensor_us, first_sensor_us, velocity).kind ==
            pointer_intent_kind::ready);
    auto movement_count = 0U;
    std::int64_t movement_x = 0;
    auto timestamp_us = first_sensor_us;
    for (auto sample = 0U; sample < 3'000U; ++sample) {
        timestamp_us += 10'000U;
        const auto intent = observe_sensor(tracker, timestamp_us, timestamp_us, velocity);
        movement_count += intent.kind == pointer_intent_kind::move ? 1U : 0U;
        movement_x += intent.dx;
    }
    CHECK(movement_count == 3'000U);
    CHECK(movement_x == -9'000);
    CHECK(observe_pad(tracker, timestamp_us, timestamp_us + 1U, neutral).kind ==
          pointer_intent_kind::lost);
    CHECK(observe_sensor(tracker, timestamp_us + 10'000U, timestamp_us + 10'000U, velocity).kind ==
          pointer_intent_kind::none);
    CHECK(!tracker.engaged());
}

TEST_CASE("input.gyro_tracker_clamps_per_axis_motion_and_discards_clipped_fraction",
    "[unit][input][gyro]") {
    const gyro_settings settings{.enabled = true,
        .activation = source::face_bottom,
        .sensitivity_x = 2'000.0,
        .deadzone = 0.0};
    gyro_tracker tracker{settings};
    tracker.reset(1U);
    const gamepad_state neutral{};
    const gamepad_state held{.buttons = static_cast<button_mask>(gamepad_button::south)};
    const gyro_velocity extreme{.y = 100'000.0F};
    const gyro_velocity zero{};

    CHECK(observe_pad(tracker, 2U, 2U, neutral).kind == pointer_intent_kind::none);
    REQUIRE(observe_combined(tracker, 3U, 3U, held, zero).kind == pointer_intent_kind::ready);
    const auto clipped = observe_sensor(tracker, 10'003U, 4U, extreme);
    REQUIRE(clipped.kind == pointer_intent_kind::move);
    CHECK(clipped.dx == -system_input::maximum_move_delta);
    CHECK(clipped.dy == 0);
    const auto no_debt = observe_sensor(tracker, 20'003U, 5U, zero);
    CHECK(no_debt.kind == pointer_intent_kind::none);
    CHECK(no_debt.observation_accepted);
}
