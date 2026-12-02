#include "source_cursor.hpp"

#include "capture.hpp"
#include "capture_log.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/native/history.hpp"
#include "gameinput/native/port.hpp"
#include "history/cursor.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <utility>

namespace inputnext::gameinput_detail {
namespace {

[[nodiscard]] history_failure to_history_failure(const native_failure& failure) noexcept {
    history_error code = history_error::provider_failure;
    switch (failure.cause) {
    case native_failure_cause::device_disconnected:
        code = history_error::disconnected;
        break;
    case native_failure_cause::no_current_reading:
        code = history_error::no_data;
        break;
    case native_failure_cause::resource_exhausted:
        code = history_error::capacity_exceeded;
        break;
    case native_failure_cause::clock_discontinuity:
        code = history_error::clock_discontinuity;
        break;
    case native_failure_cause::load_failed:
    case native_failure_cause::api_unavailable:
    case native_failure_cause::initialization_failed:
    case native_failure_cause::registration_failed:
    case native_failure_cause::native_failure:
        break;
    }
    return history_failure{.code = code, .native_code = failure.native_code};
}

[[nodiscard]] history_failure failure(history_error code, std::uint32_t native_code = 0U) noexcept {
    return history_failure{.code = code, .native_code = native_code};
}

} // namespace

history_result<history_detail::cursor_seed> source_history_cursor::start(
    history_time now) noexcept {
    static_cast<void>(now);
    reset_progress();
    if (!device_.valid()) {
        return std::unexpected(failure(history_error::invalid_argument));
    }

    const auto snapshot = capture_.snapshot();
    if (snapshot.closed) {
        return std::unexpected(failure(history_error::disconnected));
    }
    input_profile_ = snapshot.input_profile;
    touch_epoch_ = snapshot.touch.epoch;
    if (input_profile_.history == input_history_path::callback_capture) {
        return start_fallback(snapshot,
            native_failure{.cause = native_failure_cause::api_unavailable});
    }
    if (input_profile_.touch_enabled() &&
        (!snapshot.callback_coverage || !snapshot.touch.first_accepted_timestamp.has_value())) {
        return start_without_native(snapshot,
            native_failure{.cause = native_failure_cause::no_current_reading,
                .input_reason = input_fallback_reason::incomplete_replay});
    }

    auto created = create_native_cursor();
    if (!created.has_value()) {
        return start_without_native(capture_.snapshot(), created.error());
    }

    native_cursor_ = std::move(*created);
    const auto seed = native_cursor_->start();
    if (!seed.has_value()) {
        const auto native_failure_value = seed.error();
        native_cursor_.reset();
        return start_without_native(capture_.snapshot(), native_failure_value);
    }

    const auto after = capture_.snapshot();
    if (input_profile_.touch_enabled() &&
        (!same_touch_epoch(after) || !after.callback_coverage ||
            snapshot.coverage_generation != after.coverage_generation)) {
        native_cursor_.reset();
        return start_without_native(after,
            native_failure{.cause = native_failure_cause::no_current_reading,
                .input_reason = input_fallback_reason::epoch_changed});
    }
    return start_native(*seed, after);
}

native_result<std::unique_ptr<native_history_cursor>>
source_history_cursor::create_native_cursor() noexcept {
    try {
        const auto snapshot = capture_.snapshot();
        auto created =
            native_.create_history_cursor(device_, snapshot.input_profile, snapshot.touch);
        if (!created.has_value()) {
            return std::unexpected(created.error());
        }
        if (*created == nullptr) {
            return std::unexpected(native_failure{
                .cause = native_failure_cause::resource_exhausted,
            });
        }
        return created;
    } catch (const std::bad_alloc&) {
        return std::unexpected(native_failure{
            .cause = native_failure_cause::resource_exhausted,
        });
    } catch (...) {
        return std::unexpected(native_failure{});
    }
}

history_result<history_detail::cursor_seed> source_history_cursor::start_without_native(
    const capture_snapshot& snapshot,
    native_failure native_failure_value) noexcept {
    if (native_failure_value.cause == native_failure_cause::device_disconnected) {
        return std::unexpected(to_history_failure(native_failure_value));
    }
    capture_.record_fallback(native_failure_value.input_reason);
    return start_fallback(snapshot, native_failure_value);
}

history_result<history_detail::cursor_seed> source_history_cursor::start_native(
    const native_history_seed& seed,
    const capture_snapshot& snapshot) noexcept {
    if (snapshot.closed) {
        native_cursor_.reset();
        return std::unexpected(failure(history_error::disconnected));
    }
    if (seed.qpc_frequency == 0U || seed.baseline.observation_qpc == 0U) {
        native_cursor_.reset();
        return start_fallback(snapshot,
            native_failure{.cause = native_failure_cause::clock_discontinuity});
    }

    const auto guide_fact = snapshot.guide_fact.value_or(history_sample{});
    const bool has_fresh_guide =
        snapshot.guide_fresh && snapshot.guide_fact.has_value() && guide_fact.guide_known;
    guide_known_ = has_fresh_guide;
    guide_pressed_ = has_fresh_guide && guide_pressed(guide_fact.state);
    guide_fresh_ = snapshot.guide_fresh;
    callback_coverage_ = snapshot.callback_coverage;
    coverage_generation_ = snapshot.coverage_generation;
    current_pad_ = without_guide(seed.baseline.state);
    current_touch_ = input_profile_.touch_enabled() ? seed.touch : input::touch_source::none;
    auto baseline_qpc = seed.baseline.observation_qpc;
    auto baseline_source_timestamp = seed.baseline.source_timestamp_us;
    if (has_fresh_guide) {
        baseline_qpc = (std::max)(baseline_qpc, guide_fact.effective_qpc);
        baseline_source_timestamp =
            (std::max)(baseline_source_timestamp, guide_fact.source_timestamp_us);
    }
    timeline_floor_qpc_ = baseline_qpc;
    capture_position_ = snapshot.next_position;
    capture_position_exhausted_ = snapshot.exhausted;
    fallback_mode_ = false;
    initialized_ = true;
    capture_.record_selected_history(input_profile_.history);
    return history_detail::cursor_seed{
        .baseline =
            history_sample{
                .state = logical_state(guide_known_),
                .source_timestamp_us = baseline_source_timestamp,
                .effective_qpc = baseline_qpc,
                .guide_known = guide_known_,
            },
        .qpc_frequency = seed.qpc_frequency,
        .source = history_source_kind::native_history,
    };
}

history_result<history_detail::cursor_seed> source_history_cursor::start_fallback(
    const capture_snapshot& snapshot,
    native_failure native_failure_value) noexcept {
    if (snapshot.closed) {
        return std::unexpected(failure(history_error::disconnected));
    }
    const auto baseline = snapshot.fallback_baseline.value_or(history_sample{});
    if (!snapshot.fallback_baseline.has_value() || baseline.effective_qpc == 0U) {
        return std::unexpected(to_history_failure(native_failure_value));
    }

    const auto frequency = native_.performance_frequency();
    if (!frequency.has_value()) {
        return std::unexpected(to_history_failure(frequency.error()));
    }
    const auto qpc_frequency = *frequency;
    if (qpc_frequency == 0U) {
        return std::unexpected(failure(history_error::clock_discontinuity));
    }

    const auto current_snapshot = capture_.snapshot();
    if (current_snapshot.closed) {
        return std::unexpected(failure(history_error::disconnected));
    }
    if (!same_touch_epoch(current_snapshot)) {
        capture_.record_fallback(input_fallback_reason::epoch_changed);
    }
    const auto current_baseline = current_snapshot.fallback_baseline;
    if (!current_baseline.has_value() || current_baseline->effective_qpc == 0U) {
        return std::unexpected(to_history_failure(native_failure_value));
    }

    current_pad_ = without_guide(current_baseline->state);
    input_profile_ = current_snapshot.input_profile;
    current_touch_ =
        input_profile_.touch_enabled() ? current_snapshot.touch.source : input::touch_source::none;
    touch_epoch_ = current_snapshot.touch.epoch;
    guide_known_ = current_baseline->guide_known;
    guide_pressed_ = guide_known_ && guide_pressed(current_baseline->state);
    guide_fresh_ = current_snapshot.guide_fresh;
    callback_coverage_ = current_snapshot.callback_coverage;
    coverage_generation_ = current_snapshot.coverage_generation;
    timeline_floor_qpc_ = current_baseline->effective_qpc;
    capture_position_ = current_snapshot.next_position;
    capture_position_exhausted_ = current_snapshot.exhausted;
    fallback_mode_ = true;
    initialized_ = true;
    capture_.record_selected_history(input_history_path::callback_capture);
    if (!capture_position_exhausted_ &&
        input_profile_.history != input_history_path::callback_capture) {
        schedule_native_retry(current_time());
    }

    return history_detail::cursor_seed{
        .baseline = history_sample{.state = logical_state(guide_known_),
            .source_timestamp_us = current_baseline->source_timestamp_us,
            .effective_qpc = current_baseline->effective_qpc,
            .guide_known = current_baseline->guide_known},
        .qpc_frequency = qpc_frequency,
        .source = history_source_kind::callback_capture,
    };
}

} // namespace inputnext::gameinput_detail
