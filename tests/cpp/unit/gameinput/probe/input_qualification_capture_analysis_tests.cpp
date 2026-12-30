#include "input_qualification/capture_analysis.hpp"
#include "input_qualification/capture_report.hpp"
#include "input_qualification/gameinput_observation.hpp"
#include "input_qualification/report.hpp"

#include <GameInput.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <sstream>

using namespace inputnext::input_qualification::diagnostic;
using inputnext::input_qualification::reading_sample;

namespace {

[[nodiscard]] capture_analysis make_capture_analysis(const bool touch_diagnostics = false) {
    constexpr auto gamepad_kind = static_cast<std::uint32_t>(GameInput::v4::GameInputKindGamepad);
    constexpr auto sensor_kind = static_cast<std::uint32_t>(GameInput::v4::GameInputKindSensors);
    const std::array<reading_sample, 3U> samples{
        reading_sample{.timestamp = 100U,
            .input_kind = gamepad_kind | sensor_kind,
            .gamepad_available = true,
            .gamepad_getter_attempted = true,
            .sensor_getter_attempted = true,
            .sensor_state_available = true,
            .left_trigger = 0.7F,
            .angular_velocity_x = 1.0F,
            .angular_velocity_y = 2.0F,
            .angular_velocity_z = 3.0F,
            .raw_touch = {.attempted = true,
                .click_state_available = true,
                .click_pressed = true,
                .available = true,
                .contact_count = 1U}},
        reading_sample{.timestamp = 110U,
            .input_kind = sensor_kind,
            .sensor_getter_attempted = true,
            .sensor_state_available = true,
            .angular_velocity_x = std::numeric_limits<float>::infinity()},
        reading_sample{.timestamp = 130U,
            .input_kind = gamepad_kind | sensor_kind,
            .gamepad_available = true,
            .gamepad_getter_attempted = true,
            .sensor_getter_attempted = true,
            .sensor_state_available = false,
            .left_trigger = 0.0F},
    };
    const std::array callbacks{
        reading_view{.data = std::cref(samples[0U]), .canonical_identity = 1U},
        reading_view{.data = std::cref(samples[1U]), .canonical_identity = 2U},
        reading_view{.data = std::cref(samples[2U]), .canonical_identity = 3U}};
    const std::array native{reading_view{.data = std::cref(samples.front()),
        .canonical_identity = callbacks.front().canonical_identity}};
    const device_report device{};
    report_context report{};
    report.device = &device;
    report.callbacks = {.records = callbacks,
        .filter_input_kind = gamepad_kind | sensor_kind,
        .gyroscope_mode = true,
        .touch_diagnostics = touch_diagnostics};
    report.native_forward.frames = native;
    return analyze_capture(report);
}

} // namespace

TEST_CASE("input_qualification.report_identity_serializes_v2_filter_for_both_controllers",
    "[unit][gameinput][report]") {
    std::ostringstream output;
    output << '{';
    write_report_identity_fields(output);
    output << '}';

    CHECK(
        output.str() ==
        R"({"schema":"inputnext.gameinput-qualification.v2","target_filter":{"vid":"054c","pids":["0ce6","0df2"]}})");
}

TEST_CASE("input_qualification.empty_report_distinguishes_no_device_from_initialization_failure",
    "[unit][gameinput][report]") {
    report_context report{};
    CHECK(analyze_capture(report).qualification == "inconclusive_no_matching_device_seen");

    report.status.initialized = false;
    CHECK(analyze_capture(report).qualification == "inconclusive_gameinput_initialization_failed");
}

TEST_CASE("input_qualification.gyro_empty_stream_is_inconclusive", "[unit][gameinput][gyro]") {
    const device_report device{};
    report_context report{};
    report.device = &device;
    report.callbacks.gyroscope_mode = true;
    const auto result = analyze_capture(report);
    CHECK(result.qualification == "inconclusive_gyro_callback_stream_empty");
    CHECK(result.gyro_callbacks.callback_gaps.intervals == 0U);
    CHECK(result.gyro_callbacks.left_trigger.press_edges == 0U);
}

TEST_CASE("input_qualification.gyro_analysis_preserves_getter_kind_and_payload_counts",
    "[unit][gameinput][gyro]") {
    const auto analysis = make_capture_analysis();
    const auto& gyro = analysis.gyro_callbacks;
    CHECK(gyro.gamepad_kind_samples == 2U);
    CHECK(gyro.sensor_kind_samples == 3U);
    CHECK(gyro.sensor_only_samples == 1U);
    CHECK(gyro.kind_cooccurrence_samples == 2U);
    CHECK(gyro.gamepad_getter_attempts == 2U);
    CHECK(gyro.gamepad_getter_successes == 2U);
    CHECK(gyro.gamepad_kind_getter_successes == 2U);
    CHECK(gyro.sensor_getter_attempts == 3U);
    CHECK(gyro.sensor_getter_successes == 2U);
    CHECK(gyro.finite_sensor_payloads == 1U);
    CHECK(gyro.gamepad_sensor_getter_successes == 1U);
    CHECK(gyro.gamepad_finite_sensor_payloads == 1U);
    CHECK(gyro.left_trigger.held_samples == 1U);
    CHECK(gyro.left_trigger.released_samples == 1U);
    CHECK(gyro.left_trigger.press_edges == 0U);
    CHECK(gyro.left_trigger.release_edges == 1U);
    CHECK(gyro.callback_gaps.intervals == 2U);
    CHECK(gyro.callback_gaps.maximum_us == 20U);
    CHECK(gyro.gamepad_getter_gaps.intervals == 1U);
    CHECK(gyro.gamepad_getter_gaps.maximum_us == 30U);
    CHECK(gyro.sensor_getter_gaps.intervals == 1U);
    CHECK(gyro.sensor_getter_gaps.maximum_us == 10U);
    CHECK(gyro.finite_sensor_payload_gaps.intervals == 0U);
    CHECK(gyro.cooccurring_getter_gaps.intervals == 0U);
    CHECK(
        analysis.qualification ==
        "gyro_runtime_callback_observations_captured_manual_review_required_no_auto_qualification");
}

TEST_CASE("input_qualification.gyro_mode_keeps_overlap_analysis_without_touch_diagnostics",
    "[unit][gameinput][gyro]") {
    const auto analysis = make_capture_analysis();
    CHECK(analysis.forward_overlap.identity_pairs == 1U);
    CHECK(analysis.forward_overlap.native_records_seen_in_callback == 1U);
    CHECK(analysis.forward_overlap.payload_matches == 1U);
    CHECK(analysis.tail_overlap.identity_pairs == 0U);
    CHECK_FALSE(analysis.callback_unlabeled_activity);
    CHECK(analysis.callback_raw_touch.reads_attempted == 0U);
}

TEST_CASE("input_qualification.touch_analysis_keeps_raw_touch_counts_with_gyro_enabled",
    "[unit][gameinput][gyro]") {
    const auto analysis = make_capture_analysis(true);
    CHECK(analysis.callback_raw_touch.reads_attempted == 1U);
    CHECK(analysis.callback_raw_touch.reads_available == 1U);
    CHECK(analysis.callback_raw_touch.click_pressed == 1U);
    CHECK(analysis.callback_raw_touch.frames_with_contacts == 1U);
    CHECK(analysis.callback_raw_touch.contacts == 1U);
    CHECK(analysis.gyro_callbacks.sensor_kind_samples == 3U);
}
