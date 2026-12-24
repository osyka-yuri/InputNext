#include "source_cursor.hpp"

#include "capture.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/native/history.hpp"
#include "gameinput/native/port.hpp"
#include "history/cursor.hpp"
#include "input/program.hpp"
#include <inputnext/history.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <optional>
#include <utility>

namespace inputnext::gameinput_detail {
namespace {

using history_detail::cursor_step_kind;

constexpr auto native_retry_delay = std::chrono::seconds{1};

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

[[nodiscard]] bool native_anchor_follows_cut(const native_history_seed& seed,
    const capture_snapshot& snapshot,
    const input::program& mappings) noexcept {
    const auto anchor = seed.bootstrap_anchor_timestamp_us;
    const auto follows = [anchor](const std::optional<capture_boundary>& boundary) noexcept {
        const auto timestamp = boundary.value_or(capture_boundary{}).source_timestamp_us;
        return !boundary.has_value() || (timestamp != 0U && anchor > timestamp);
    };
    if (anchor == 0U || !snapshot.first_pad.has_value() || !follows(snapshot.first_pad) ||
        !follows(snapshot.last_pad_cut)) {
        return false;
    }
    if (!mappings.has_touch_chords() || !snapshot.input_profile.touch_enabled()) {
        return true;
    }
    const auto first_touch = snapshot.touch.first_accepted_timestamp.value_or(0U);
    // Loss can be stamped with the last accepted pad. Fresh click evidence places the anchor
    // inside the current touch epoch even when the loss itself had no native timestamp.
    return !snapshot.touch.awaiting_release && !snapshot.touch.epoch_exhausted &&
           first_touch != 0U && anchor > first_touch && follows(snapshot.last_touch_cut);
}

[[nodiscard]] bool native_replay_context_matches(const capture_snapshot& before,
    const capture_snapshot& after) noexcept {
    return before.first_pad == after.first_pad && before.last_pad_cut == after.last_pad_cut &&
           before.last_touch_cut == after.last_touch_cut &&
           before.input_profile == after.input_profile && before.touch.epoch == after.touch.epoch &&
           before.coverage_generation == after.coverage_generation &&
           before.callback_coverage == after.callback_coverage;
}

} // namespace

history_result<history_detail::cursor_seed> source_history_cursor::start(
    history_time now) noexcept {
    static_cast<void>(now);
    reset_progress();
    if (!device_.valid()) {
        return std::unexpected(failure(history_error::invalid_argument));
    }

    // A chord fallback starts at this position even if native recovery takes time.
    const auto snapshot = capture_.snapshot();
    if (snapshot.closed) {
        return std::unexpected(failure(history_error::disconnected));
    }
    input_profile_ = snapshot.input_profile;
    touch_epoch_ = snapshot.touch.epoch;
    const auto& mappings = capture_.projection();
    const bool chord_profile = !mappings.chords().empty();
    if ((prefer_capture_restart_ && chord_profile) ||
        input_profile_.history == input_history_path::callback_capture) {
        return start_fallback(snapshot,
            native_failure{.cause = native_failure_cause::api_unavailable});
    }
    if (input_profile_.touch_enabled() &&
        (!snapshot.callback_coverage || !snapshot.touch.first_accepted_timestamp.has_value())) {
        return start_without_native(snapshot,
            native_failure{.cause = native_failure_cause::no_current_reading,
                .input_reason = input_fallback_reason::incomplete_replay});
    }

    auto created = create_native_cursor(snapshot);
    if (!created.has_value()) {
        return start_without_native(chord_profile ? snapshot : capture_.snapshot(),
            created.error());
    }

    native_cursor_ = std::move(*created);
    const auto seed = native_cursor_->start(mappings);
    if (!seed.has_value()) {
        const auto native_failure_value = seed.error();
        native_cursor_.reset();
        return start_without_native(chord_profile ? snapshot : capture_.snapshot(),
            native_failure_value);
    }

    const auto after = capture_.snapshot();
    if (chord_profile && (!native_anchor_follows_cut(*seed, snapshot, mappings) ||
                             !native_replay_context_matches(snapshot, after))) {
        native_cursor_.reset();
        return start_without_native(snapshot,
            native_failure{.cause = native_failure_cause::no_current_reading,
                .input_reason = input_fallback_reason::history_lost});
    }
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

native_result<std::unique_ptr<native_history_cursor>> source_history_cursor::create_native_cursor(
    const capture_snapshot& snapshot) noexcept {
    try {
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
    if (!capture_.projection().chords().empty()) {
        input_profile_ = snapshot.input_profile;
        touch_epoch_ = snapshot.touch.epoch;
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
    native_pad_cut_ = snapshot.last_pad_cut;
    current_pad_ = without_guide(seed.baseline.state);
    current_chords_ = seed.chords;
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
    auto baseline = snapshot.fallback_baseline.value_or(history_sample{});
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
    const auto chord_profile = !capture_.projection().chords().empty();
    const capture_snapshot* selected_snapshot = &snapshot;
    if (chord_profile) {
        if (!same_touch_epoch(current_snapshot) ||
            current_snapshot.coverage_generation != snapshot.coverage_generation ||
            current_snapshot.callback_coverage != snapshot.callback_coverage) {
            capture_.record_fallback(input_fallback_reason::epoch_changed);
            return std::unexpected(failure(history_error::history_lost));
        }
        if (current_snapshot.oldest_position > snapshot.next_position) {
            return std::unexpected(failure(history_error::history_lost));
        }
    } else {
        if (!same_touch_epoch(current_snapshot)) {
            capture_.record_fallback(input_fallback_reason::epoch_changed);
        }
        if (!current_snapshot.fallback_baseline.has_value() ||
            current_snapshot.fallback_baseline->effective_qpc == 0U) {
            return std::unexpected(to_history_failure(native_failure_value));
        }
        baseline = *current_snapshot.fallback_baseline;
        selected_snapshot = &current_snapshot;
    }

    current_pad_ = without_guide(baseline.state);
    current_chords_ = {};
    input_profile_ = selected_snapshot->input_profile;
    current_touch_ = input_profile_.touch_enabled() ? selected_snapshot->touch.source
                                                    : input::touch_source::none;
    touch_epoch_ = selected_snapshot->touch.epoch;
    guide_known_ = baseline.guide_known;
    guide_pressed_ = guide_known_ && guide_pressed(baseline.state);
    guide_fresh_ = selected_snapshot->guide_fresh;
    callback_coverage_ = selected_snapshot->callback_coverage;
    coverage_generation_ = selected_snapshot->coverage_generation;
    timeline_floor_qpc_ = baseline.effective_qpc;
    capture_position_ = selected_snapshot->next_position;
    capture_position_exhausted_ = selected_snapshot->exhausted;
    fallback_mode_ = true;
    initialized_ = true;
    prefer_capture_restart_ = false;
    capture_.record_selected_history(input_history_path::callback_capture);
    if (!capture_position_exhausted_ &&
        input_profile_.history != input_history_path::callback_capture) {
        schedule_native_retry(current_time());
    }

    if (!chord_profile) {
        baseline.state = logical_state(guide_known_);
    }
    return history_detail::cursor_seed{
        .baseline = baseline,
        .qpc_frequency = qpc_frequency,
        .source = history_source_kind::callback_capture,
    };
}

history_detail::cursor_step source_history_cursor::try_native_promotion() noexcept {
    const auto before = capture_.snapshot();
    auto created = create_native_cursor(before);
    auto native_failure_value = native_failure{};
    if (!created.has_value()) {
        native_failure_value = created.error();
    } else {
        const auto probe = std::move(*created);
        const auto started = probe->start(capture_.projection());
        if (!started.has_value()) {
            native_failure_value = started.error();
        } else {
            const auto snapshot = capture_.snapshot();
            if (snapshot.closed) {
                return make_step(cursor_step_kind::disconnected);
            }
            if (snapshot.exhausted) {
                native_retry_at_.reset();
                return make_step(cursor_step_kind::progress);
            }
            if (!capture_.projection().chords().empty() &&
                (!native_anchor_follows_cut(*started, before, capture_.projection()) ||
                    !native_replay_context_matches(before, snapshot))) {
                capture_.record_fallback(input_fallback_reason::history_lost);
                schedule_native_retry(current_time());
                return make_step(cursor_step_kind::progress);
            }
            if (before.input_profile.touch_enabled() &&
                (!same_touch_epoch(snapshot) || !snapshot.callback_coverage ||
                    before.coverage_generation != snapshot.coverage_generation)) {
                capture_.record_fallback(input_fallback_reason::epoch_changed);
                schedule_native_retry(current_time());
                return make_step(cursor_step_kind::progress);
            }
            promotion_end_position_ = snapshot.next_position;
            promotion_pending_ = true;
            native_retry_at_.reset();
            return make_step(cursor_step_kind::progress);
        }
    }
    if (native_failure_value.cause == native_failure_cause::device_disconnected) {
        return failure_step(native_failure_value);
    }
    capture_.record_fallback(native_failure_value.input_reason);

    schedule_native_retry(current_time());
    return make_step(cursor_step_kind::progress,
        native_diagnostic{.code = native_failure_value.native_code});
}

history_detail::cursor_step source_history_cursor::failure_step(
    const native_failure& failure_value) noexcept {
    auto kind = cursor_step_kind::provider_failure;
    if (failure_value.cause == native_failure_cause::device_disconnected) {
        kind = cursor_step_kind::disconnected;
    } else if (failure_value.cause == native_failure_cause::clock_discontinuity) {
        kind = cursor_step_kind::clock_discontinuity;
    }
    return make_step(kind, native_diagnostic{.code = failure_value.native_code});
}

void source_history_cursor::schedule_native_retry(history_time completion) noexcept {
    constexpr auto maximum = history_time::max();
    if (completion > maximum - native_retry_delay) {
        native_retry_at_.reset();
        return;
    }
    native_retry_at_ = completion + native_retry_delay;
}

history_time source_history_cursor::current_time() const noexcept {
    return clock_ != nullptr ? clock_() : steady_clock_now();
}

history_time source_history_cursor::steady_clock_now() noexcept {
    return std::chrono::steady_clock::now();
}

} // namespace inputnext::gameinput_detail
