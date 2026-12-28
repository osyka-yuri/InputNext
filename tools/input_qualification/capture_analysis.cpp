#include "capture_analysis.hpp"

#include <GameInput.h>

#include "capture_report.hpp"
#include "gameinput/native/reading_callback_kinds.hpp"
#include "gameinput_observation.hpp"
#include "report.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace inputnext::input_qualification::diagnostic {
namespace {

class timestamp_gap_tracker final {
public:
    void observe(const std::uint64_t timestamp) noexcept {
        if (has_previous_ && timestamp >= previous_) {
            ++analysis_.intervals;
            analysis_.maximum_us = std::max(analysis_.maximum_us, timestamp - previous_);
        }
        previous_ = timestamp;
        has_previous_ = true;
    }

    [[nodiscard]] timestamp_gap_analysis analysis() const noexcept { return analysis_; }

private:
    timestamp_gap_analysis analysis_{};
    std::uint64_t previous_{};
    bool has_previous_{};
};

class trigger_transition_tracker final {
public:
    void observe(const float value) noexcept {
        if (!std::isfinite(value)) {
            return;
        }
        const bool held = value >= 0.5F;
        analysis_.held_samples += static_cast<std::uint64_t>(held);
        analysis_.released_samples += static_cast<std::uint64_t>(!held);
        if (previously_held_.has_value()) {
            analysis_.press_edges += static_cast<std::uint64_t>(held && !*previously_held_);
            analysis_.release_edges += static_cast<std::uint64_t>(!held && *previously_held_);
        }
        previously_held_ = held;
    }

    [[nodiscard]] trigger_transition_analysis analysis() const noexcept { return analysis_; }

private:
    trigger_transition_analysis analysis_{};
    std::optional<bool> previously_held_;
};

[[nodiscard]] gyro_callback_analysis inspect_gyro_callbacks(
    const std::span<const reading_view> records) {
    constexpr auto gamepad_kind = static_cast<std::uint32_t>(gameinput::GameInputKindGamepad);
    constexpr auto sensor_kind = static_cast<std::uint32_t>(gameinput::GameInputKindSensors);
    gyro_callback_analysis result{};
    timestamp_gap_tracker callback_gaps{};
    timestamp_gap_tracker gamepad_getter_gaps{};
    timestamp_gap_tracker sensor_getter_gaps{};
    timestamp_gap_tracker finite_sensor_payload_gaps{};
    timestamp_gap_tracker cooccurring_getter_gaps{};
    trigger_transition_tracker left_trigger{};

    for (const auto& record : records) {
        const auto& sample = record.data.get();
        const bool has_gamepad_kind = (sample.input_kind & gamepad_kind) != 0U;
        const bool has_sensor_kind = (sample.input_kind & sensor_kind) != 0U;
        const bool sensor_only =
            inputnext::gameinput_detail::is_sensor_only_gyro_reading(sample.input_kind);
        const bool has_pad_state = sample.gamepad_getter_attempted && sample.gamepad_available;
        const bool has_sensor_state =
            sample.sensor_getter_attempted && sample.sensor_state_available;
        const bool finite_payload = has_sensor_state && std::isfinite(sample.angular_velocity_x) &&
                                    std::isfinite(sample.angular_velocity_y) &&
                                    std::isfinite(sample.angular_velocity_z);
        result.gamepad_kind_samples += static_cast<std::uint64_t>(has_gamepad_kind);
        result.sensor_kind_samples += static_cast<std::uint64_t>(has_sensor_kind);
        result.sensor_only_samples += static_cast<std::uint64_t>(sensor_only);
        result.kind_cooccurrence_samples +=
            static_cast<std::uint64_t>(has_gamepad_kind && has_sensor_kind);
        result.gamepad_getter_attempts +=
            static_cast<std::uint64_t>(sample.gamepad_getter_attempted);
        result.gamepad_getter_successes += static_cast<std::uint64_t>(has_pad_state);
        result.gamepad_kind_getter_successes +=
            static_cast<std::uint64_t>(has_gamepad_kind && has_pad_state);
        result.sensor_getter_attempts += static_cast<std::uint64_t>(sample.sensor_getter_attempted);
        result.sensor_getter_successes += static_cast<std::uint64_t>(has_sensor_state);
        callback_gaps.observe(sample.timestamp);
        if (has_pad_state) {
            gamepad_getter_gaps.observe(sample.timestamp);
            left_trigger.observe(sample.left_trigger);
        }
        if (has_sensor_state) {
            sensor_getter_gaps.observe(sample.timestamp);
        }
        if (finite_payload) {
            ++result.finite_sensor_payloads;
            finite_sensor_payload_gaps.observe(sample.timestamp);
        }
        if (has_pad_state && has_sensor_state) {
            ++result.gamepad_sensor_getter_successes;
            cooccurring_getter_gaps.observe(sample.timestamp);
            result.gamepad_finite_sensor_payloads += static_cast<std::uint64_t>(finite_payload);
        }
    }

    result.left_trigger = left_trigger.analysis();
    result.callback_gaps = callback_gaps.analysis();
    result.gamepad_getter_gaps = gamepad_getter_gaps.analysis();
    result.sensor_getter_gaps = sensor_getter_gaps.analysis();
    result.finite_sensor_payload_gaps = finite_sensor_payload_gaps.analysis();
    result.cooccurring_getter_gaps = cooccurring_getter_gaps.analysis();
    return result;
}

[[nodiscard]] std::vector<reading_view> index_callback_readings(
    const std::span<const reading_view> records) {
    std::vector<reading_view> index;
    index.reserve(records.size());
    for (const auto& record : records) {
        if (record.canonical_identity != 0U) {
            index.push_back(record);
        }
    }
    std::ranges::sort(index, {}, &reading_view::canonical_identity);
    return index;
}

void compare_native_record(const reading_view& native,
    const std::span<const reading_view> callback_index,
    const std::uint64_t unlabeled_mask,
    capture_overlap_analysis& result) {
    if (native.canonical_identity == 0U) {
        return;
    }
    const auto first = std::ranges::lower_bound(callback_index,
        native.canonical_identity,
        {},
        &reading_view::canonical_identity);
    if (first == callback_index.end() || first->canonical_identity != native.canonical_identity) {
        return;
    }
    ++result.native_records_seen_in_callback;
    const auto& native_sample = native.data.get();
    for (auto match = first;
        match != callback_index.end() && match->canonical_identity == native.canonical_identity;
        ++match) {
        const auto& callback = match->data.get();
        ++result.identity_pairs;
        if (native_sample.raw_touch.attempted && callback.raw_touch.attempted) {
            ++result.raw_touch_identity_pairs;
            if (inputnext::input_qualification::dualsense_usb_touch_payload_equal(
                    native_sample.raw_touch,
                    callback.raw_touch)) {
                ++result.raw_touch_payload_matches;
            } else {
                ++result.raw_touch_payload_mismatches;
            }
        }
        const bool payload_equal = reading_payload_equal(native_sample, callback);
        if (payload_equal) {
            ++result.payload_matches;
        } else {
            ++result.payload_mismatches;
        }
        const std::span<const std::uint32_t> surface_contact_counts{
            callback.returned_contact_counts.data(),
            callback.surface_count};
        const bool has_touch_contact =
            inputnext::input_qualification::has_any_touch_contacts(surface_contact_counts);
        const bool has_raw_touch_contact =
            callback.raw_touch.available && callback.raw_touch.contact_count != 0U;
        const bool gesture_bearing =
            ((native_sample.button_bits | callback.button_bits) & unlabeled_mask) != 0U ||
            has_touch_contact || has_raw_touch_contact;
        if (gesture_bearing) {
            ++result.gesture_bearing_identity_matches;
            if (payload_equal) {
                ++result.gesture_bearing_payload_matches;
            }
        }
    }
}

[[nodiscard]] capture_overlap_analysis compare_callback_native(
    const native_capture_view& native_capture,
    const std::span<const reading_view> callback_index,
    const std::uint64_t unlabeled_mask) {
    capture_overlap_analysis result{};
    for (const auto& native : native_capture.frames) {
        compare_native_record(native, callback_index, unlabeled_mask, result);
    }
    return result;
}

[[nodiscard]] std::uint64_t count_timestamp_collisions(
    std::vector<std::pair<std::uint64_t, std::uintptr_t>>& timestamp_identities) {
    std::ranges::sort(timestamp_identities);
    std::uint64_t collisions{};
    for (std::size_t begin = 0U; begin < timestamp_identities.size();) {
        auto end = begin + 1U;
        while (end < timestamp_identities.size() &&
               timestamp_identities[end].first == timestamp_identities[begin].first) {
            ++end;
        }
        const auto has_distinct_identity =
            end - begin > 1U && std::ranges::any_of(timestamp_identities.begin() +
                                                        static_cast<std::ptrdiff_t>(begin + 1U),
                                    timestamp_identities.begin() + static_cast<std::ptrdiff_t>(end),
                                    [first = timestamp_identities[begin].second](
                                        const auto& entry) { return entry.second != first; });
        collisions += has_distinct_identity ? 1U : 0U;
        begin = end;
    }
    return collisions;
}

[[nodiscard]] callback_capture_analysis inspect_callback_capture(
    const std::span<const reading_view> records) {
    callback_capture_analysis result{};
    std::vector<std::pair<std::uint64_t, std::uintptr_t>> timestamp_identities;
    timestamp_identities.reserve(records.size());
    for (std::size_t index = 0U; index < records.size(); ++index) {
        const auto& record = records[index];
        const auto timestamp = record.data.get().timestamp;
        if (index > 0U && records[index - 1U].data.get().timestamp > timestamp) {
            ++result.timestamp_regressions;
        }
        result.identity_failures += record.canonical_identity == 0U ? 1U : 0U;
        timestamp_identities.emplace_back(timestamp, record.canonical_identity);
    }
    result.timestamp_collisions = count_timestamp_collisions(timestamp_identities);
    return result;
}

void count_raw_touch(const inputnext::input_qualification::dualsense_usb_touch_record& observation,
    raw_touch_capture_analysis& counts) noexcept {
    if (!observation.attempted) {
        return;
    }
    ++counts.reads_attempted;
    counts.reads_available += observation.available ? 1U : 0U;
    counts.reads_missing += observation.available ? 0U : 1U;
    counts.click_pressed +=
        observation.click_state_available && observation.click_pressed ? 1U : 0U;
    counts.frames_with_contacts +=
        observation.available && observation.contact_count != 0U ? 1U : 0U;
    counts.contacts += observation.available ? observation.contact_count : 0U;
}

void inspect_input_activity(const device_report& device,
    const report_context& report,
    capture_analysis& analysis) {
    std::array<std::int32_t, max_button_count> labels{};
    for (std::uint32_t index = 0U; index < device.labels_returned; ++index) {
        labels[index] = static_cast<std::int32_t>(device.labels[index]);
    }
    const std::span<const std::int32_t> label_view{labels.data(), device.labels_returned};
    const auto unlabeled_mask =
        inputnext::input_qualification::unlabeled_button_mask(device.button_count, label_view);
    const auto callback_index = index_callback_readings(report.callbacks.records);
    analysis.forward_overlap =
        compare_callback_native(report.native_forward, callback_index, unlabeled_mask);
    analysis.tail_overlap =
        compare_callback_native(report.native_tail, callback_index, unlabeled_mask);

    if (!report.callbacks.touch_diagnostics) {
        return;
    }

    std::vector<std::uint64_t> callback_button_states;
    callback_button_states.reserve(report.callbacks.records.size());
    for (const auto& callback : report.callbacks.records) {
        callback_button_states.push_back(callback.data.get().button_bits);
        count_raw_touch(callback.data.get().raw_touch, analysis.callback_raw_touch);
    }
    std::vector<std::uint64_t> native_button_states;
    native_button_states.reserve(report.native_forward.frames.size());
    for (const auto& native : report.native_forward.frames) {
        native_button_states.push_back(native.data.get().button_bits);
        count_raw_touch(native.data.get().raw_touch, analysis.native_raw_touch);
    }
    analysis.callback_unlabeled_activity =
        saw_unlabeled_button_transition(device.button_count, label_view, callback_button_states);
    analysis.native_unlabeled_activity =
        saw_unlabeled_button_transition(device.button_count, label_view, native_button_states);
}

[[nodiscard]] bool reading_fields_incomplete(const reading_sample& sample,
    const device_report& device) noexcept {
    return !inputnext::input_qualification::reading_fields_complete(sample,
        device.button_count,
        device.surface_count);
}

[[nodiscard]] bool device_fields_incomplete(const device_report& device) noexcept {
    if (device.button_count_truncated || device.surface_count_truncated) {
        return true;
    }
    for (std::uint32_t surface = 0U; surface < device.surface_count; ++surface) {
        if (!device.surface_info_available[surface]) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool has_touch_button_label(const device_report& device) noexcept {
    const auto labels_end =
        device.labels.begin() + static_cast<std::ptrdiff_t>(device.labels_returned);
    return std::ranges::find(device.labels.begin(),
               labels_end,
               gameinput::GameInputLabelTouchpadButton) != labels_end;
}

[[nodiscard]] qualification_capture_evidence make_qualification_evidence(
    const device_report& device,
    const report_context& report,
    const capture_analysis& analysis) {
    const auto& capture = report.callbacks;
    const auto& native_capture = report.native_forward;
    std::uint64_t callback_incomplete_records{};
    for (const auto& callback : capture.records) {
        callback_incomplete_records +=
            reading_fields_incomplete(callback.data.get(), device) ? 1U : 0U;
    }
    std::uint64_t native_incomplete_records{};
    for (const auto& native : native_capture.frames) {
        native_incomplete_records += reading_fields_incomplete(native.data.get(), device) ? 1U : 0U;
    }
    return qualification_capture_evidence{.raw_usb_requested = device.raw_usb_mode_requested,
        .raw_usb_enabled = device.raw_usb_mode_enabled,
        .has_touch_metadata = device.surface_count != 0U || has_touch_button_label(device),
        .button_labels_complete = device.labels_returned >= device.button_count,
        .descriptor_fields_complete = !device_fields_incomplete(device),
        .native_forward_complete = native_capture.forward_complete,
        .native_forward_truncated = native_capture.truncated,
        .callback_unlabeled_activity = analysis.callback_unlabeled_activity,
        .native_unlabeled_activity = analysis.native_unlabeled_activity,
        .callback_records = capture.records.size(),
        .callback_drops = capture.drops,
        .callback_incomplete_records = callback_incomplete_records,
        .callback_identity_failures = analysis.callbacks.identity_failures,
        .callback_timestamp_order_violations = analysis.callbacks.timestamp_regressions,
        .native_records = native_capture.frames.size(),
        .native_incomplete_records = native_incomplete_records,
        .native_identity_failures = native_capture.order.identity_failures,
        .native_timestamp_order_violations = native_capture.order.timestamp_order_violations,
        .identity_pairs = analysis.forward_overlap.identity_pairs,
        .payload_mismatches = analysis.forward_overlap.payload_mismatches,
        .gesture_payload_matches = analysis.forward_overlap.gesture_bearing_payload_matches,
        .callback_raw_reads_available = analysis.callback_raw_touch.reads_available,
        .callback_raw_reads_missing = analysis.callback_raw_touch.reads_missing,
        .native_raw_reads_available = analysis.native_raw_touch.reads_available,
        .native_raw_reads_missing = analysis.native_raw_touch.reads_missing,
        .raw_identity_pairs = analysis.forward_overlap.raw_touch_identity_pairs,
        .raw_payload_mismatches = analysis.forward_overlap.raw_touch_payload_mismatches};
}

} // namespace

capture_analysis analyze_capture(const report_context& report) {
    capture_analysis result{};
    if (report.device == nullptr) {
        result.qualification = report.status.initialized
                                   ? "inconclusive_no_matching_device_seen"
                                   : "inconclusive_gameinput_initialization_failed";
        return result;
    }

    result.callbacks = inspect_callback_capture(report.callbacks.records);
    if (report.callbacks.gyroscope_mode) {
        result.gyro_callbacks = inspect_gyro_callbacks(report.callbacks.records);
    }
    inspect_input_activity(*report.device, report, result);
    if (!report.callbacks.touch_diagnostics) {
        result.qualification = report.callbacks.records.empty()
                                   ? "inconclusive_gyro_callback_stream_empty"
                                   : "gyro_runtime_callback_observations_captured_manual_review_"
                                     "required_no_auto_qualification";
        return result;
    }
    result.qualification =
        classify_capture_qualification(make_qualification_evidence(*report.device, report, result));
    return result;
}

} // namespace inputnext::input_qualification::diagnostic
