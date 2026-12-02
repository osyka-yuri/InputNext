#include "source_cursor.hpp"

#include "capture.hpp"
#include "capture_log.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/native/history.hpp"
#include "gameinput/native/port.hpp"
#include "history/cursor.hpp"
#include "input/program.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <utility>

namespace inputnext::gameinput_detail {
namespace {

using history_detail::cursor_step_kind;

constexpr auto native_retry_delay = std::chrono::seconds{1};

[[nodiscard]] std::uint64_t max_qpc(std::uint64_t left, std::uint64_t right) noexcept {
    return (std::max)(left, right);
}

[[nodiscard]] bool guide_precedes_step(const capture_record& guide,
    const native_history_step& native_step) noexcept {
    const auto guide_qpc = guide.sample.effective_qpc;
    const auto native_qpc = native_step.kind == native_history_step_kind::reading
                                ? native_step.reading.observation_qpc
                                : native_step.checkpoint_qpc;
    const bool inclusive = guide.kind == capture_record_kind::guide_cut ||
                           guide.kind == capture_record_kind::touch_cut ||
                           native_step.kind == native_history_step_kind::caught_up;
    return inclusive ? guide_qpc <= native_qpc : guide_qpc < native_qpc;
}

} // namespace

source_history_cursor::source_history_cursor(native_gameinput& native,
    native_device_handle device,
    history_capture& capture)
    : native_(native),
      device_(device),
      capture_(capture) {
}

history_detail::cursor_step source_history_cursor::next(history_time now) noexcept {
    if (!initialized_) {
        return make_step(cursor_step_kind::provider_failure);
    }
    if (capture_position_exhausted_) {
        return make_step(cursor_step_kind::exhausted);
    }
    capture_snapshot snapshot{};
    const auto context = read_capture_context(snapshot);
    if (context != capture_context_status::current) {
        return make_step(context == capture_context_status::closed
                             ? cursor_step_kind::disconnected
                             : cursor_step_kind::history_lost);
    }
    return fallback_mode_ ? next_fallback(now) : next_native();
}

history_detail::cursor_step source_history_cursor::next_native() noexcept {
    if (!pending_guide_.has_value()) {
        const auto capture_step = read_native_capture();
        if (capture_step.has_value()) {
            return *capture_step;
        }
    }

    if (capture_position_exhausted_ && !pending_guide_.has_value()) {
        return make_step(cursor_step_kind::exhausted);
    }
    return merge_native_step();
}

std::optional<history_detail::cursor_step> source_history_cursor::read_native_capture() noexcept {
    const auto captured = capture_.read(capture_position_);
    switch (captured.kind) {
    case capture_read_kind::record:
        advance_capture_position();
        if (captured.record.kind == capture_record_kind::guide ||
            captured.record.kind == capture_record_kind::guide_cut ||
            captured.record.kind == capture_record_kind::touch_cut) {
            pending_guide_ = captured.record;
            return std::nullopt;
        }
        return make_step(cursor_step_kind::progress);
    case capture_read_kind::end:
        return std::nullopt;
    case capture_read_kind::overwritten:
        if (captured.overwritten_control_position >= capture_position_) {
            return make_step(cursor_step_kind::history_lost);
        }
        if (captured.oldest_position > capture_position_) {
            capture_position_ = captured.oldest_position;
            return make_step(cursor_step_kind::progress);
        }
        return make_step(cursor_step_kind::history_lost);
    case capture_read_kind::closed:
        return make_step(cursor_step_kind::disconnected);
    case capture_read_kind::exhausted:
        capture_position_exhausted_ = true;
        return make_step(cursor_step_kind::exhausted);
    }
    return make_step(cursor_step_kind::provider_failure);
}

std::optional<history_detail::cursor_step> source_history_cursor::prepare_native_step() noexcept {
    if (!pending_native_.has_value()) {
        if (native_cursor_ == nullptr) {
            return make_step(cursor_step_kind::provider_failure);
        }
        capture_snapshot before{};
        const auto before_context = read_capture_context(before);
        if (before_context != capture_context_status::current) {
            return make_step(before_context == capture_context_status::closed
                                 ? cursor_step_kind::disconnected
                                 : cursor_step_kind::history_lost);
        }
        pending_native_ = native_cursor_->next();
        capture_snapshot after{};
        const auto after_context = read_capture_context(after);
        if (after_context != capture_context_status::current) {
            return make_step(after_context == capture_context_status::closed
                                 ? cursor_step_kind::disconnected
                                 : cursor_step_kind::history_lost);
        }
        if (before.callback_coverage != after.callback_coverage ||
            before.coverage_generation != after.coverage_generation) {
            return make_step(cursor_step_kind::progress);
        }
    } else {
        capture_snapshot snapshot{};
        const auto context = read_capture_context(snapshot);
        if (context != capture_context_status::current) {
            return make_step(context == capture_context_status::closed
                                 ? cursor_step_kind::disconnected
                                 : cursor_step_kind::history_lost);
        }
    }
    return std::nullopt;
}

history_detail::cursor_step source_history_cursor::merge_native_step() noexcept {
    const auto prepared = prepare_native_step();
    if (prepared.has_value()) {
        return *prepared;
    }

    const auto native_step = pending_native_.value_or(native_history_step{});
    const auto native_kind = native_step.kind;
    if (native_kind != native_history_step_kind::reading &&
        native_kind != native_history_step_kind::caught_up) {
        if (pending_guide_.has_value()) {
            return emit_guide();
        }
        capture_.record_fallback(native_step.fallback_reason);
        const auto step = failure_step(native_step);
        pending_native_.reset();
        return step;
    }

    if (pending_guide_.has_value() && guide_precedes_step(*pending_guide_, native_step)) {
        return emit_guide();
    }

    if (native_kind == native_history_step_kind::reading) {
        const auto step = emit_native(native_step);
        pending_native_.reset();
        return step;
    }

    const auto checkpoint = native_step.checkpoint_qpc;
    pending_native_.reset();
    if (checkpoint < timeline_floor_qpc_ || !caught_up_is_qualified()) {
        auto step = make_step(cursor_step_kind::progress);
        step.checkpoint_qpc = 0U;
        return step;
    }

    timeline_floor_qpc_ = max_qpc(timeline_floor_qpc_, checkpoint);
    return history_detail::cursor_step{
        .kind = cursor_step_kind::caught_up,
        .checkpoint_qpc = timeline_floor_qpc_,
    };
}

history_detail::cursor_step source_history_cursor::next_fallback(history_time now) noexcept {
    if (promotion_pending_) {
        if (capture_position_ >= promotion_end_position_) {
            return make_step(cursor_step_kind::history_lost);
        }
    } else if (native_retry_at_.has_value() && now >= *native_retry_at_) {
        return try_native_promotion();
    }

    const auto captured = capture_.read(capture_position_);
    capture_snapshot snapshot{};
    const auto context = read_capture_context(snapshot);
    if (context != capture_context_status::current) {
        return make_step(context == capture_context_status::closed
                             ? cursor_step_kind::disconnected
                             : cursor_step_kind::history_lost);
    }
    switch (captured.kind) {
    case capture_read_kind::record:
        if (promotion_pending_ && captured.record.position >= promotion_end_position_) {
            return make_step(cursor_step_kind::history_lost);
        }
        advance_capture_position();
        return emit_fallback(captured.record);
    case capture_read_kind::end:
        return fallback_checkpoint();
    case capture_read_kind::overwritten: {
        if (captured.oldest_position <= capture_position_) {
            return make_step(cursor_step_kind::history_lost);
        }
        capture_position_ = captured.oldest_position;
        return make_step(cursor_step_kind::history_lost);
    }
    case capture_read_kind::closed:
        return make_step(cursor_step_kind::disconnected);
    case capture_read_kind::exhausted:
        capture_position_exhausted_ = true;
        return make_step(cursor_step_kind::exhausted);
    }
    return make_step(cursor_step_kind::provider_failure);
}

history_detail::cursor_step source_history_cursor::fallback_checkpoint() noexcept {
    const auto snapshot = capture_.snapshot();
    if (snapshot.closed) {
        return make_step(cursor_step_kind::disconnected);
    }
    if (snapshot.exhausted) {
        capture_position_exhausted_ = true;
        return make_step(cursor_step_kind::exhausted);
    }
    if (!promotion_pending_ && snapshot.next_position > capture_position_) {
        return make_step(cursor_step_kind::progress);
    }
    callback_coverage_ = snapshot.callback_coverage;
    guide_fresh_ = snapshot.guide_fresh;
    coverage_generation_ = snapshot.coverage_generation;
    if (promotion_pending_) {
        return make_step(cursor_step_kind::progress);
    }
    if (!callback_coverage_ || !guide_fresh_) {
        auto step = make_step(cursor_step_kind::progress);
        step.checkpoint_qpc = 0U;
        return step;
    }
    return history_detail::cursor_step{
        .kind = cursor_step_kind::caught_up,
        .checkpoint_qpc = timeline_floor_qpc_,
    };
}

history_detail::cursor_step source_history_cursor::try_native_promotion() noexcept {
    const auto before = capture_.snapshot();
    auto created = create_native_cursor();
    auto native_failure_value = native_failure{};
    if (!created.has_value()) {
        native_failure_value = created.error();
    } else {
        const auto probe = std::move(*created);
        const auto started = probe->start();
        if (!started.has_value()) {
            native_failure_value = started.error();
        }
        if (started.has_value()) {
            const auto snapshot = capture_.snapshot();
            if (snapshot.closed) {
                return make_step(cursor_step_kind::disconnected);
            }
            if (snapshot.exhausted) {
                native_retry_at_.reset();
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

history_detail::cursor_step source_history_cursor::emit_guide() noexcept {
    if (!pending_guide_.has_value()) {
        return make_step(cursor_step_kind::progress);
    }
    const auto record = *pending_guide_;
    pending_guide_.reset();
    if (record.kind == capture_record_kind::guide_cut ||
        record.kind == capture_record_kind::touch_cut) {
        return make_step(cursor_step_kind::history_lost);
    }

    guide_pressed_ = guide_pressed(record.sample.state);
    guide_known_ = record.sample.guide_known;
    guide_fresh_ = guide_known_;
    callback_coverage_ = true;
    return emit_reading(record.sample, history_record_origin::callback_guide, guide_known_);
}

history_detail::cursor_step source_history_cursor::emit_native(
    const native_history_step& step) noexcept {
    const auto reading = step.reading;
    current_pad_ = without_guide(reading.state);
    current_touch_ = input_profile_.touch_enabled() ? step.touch : input::touch_source::none;
    const bool guide_is_current = callback_coverage_ && guide_fresh_ && guide_known_;
    return emit_reading({.source_timestamp_us = reading.source_timestamp_us,
                            .effective_qpc = reading.observation_qpc},
        history_record_origin::native_pad,
        guide_is_current);
}

history_detail::cursor_step source_history_cursor::emit_fallback(
    const capture_record& record) noexcept {
    if (record.kind == capture_record_kind::guide_cut ||
        record.kind == capture_record_kind::fallback_cut ||
        record.kind == capture_record_kind::touch_cut) {
        return make_step(cursor_step_kind::history_lost);
    }
    current_touch_ = record.touch;

    if (record.kind == capture_record_kind::guide) {
        guide_known_ = record.sample.guide_known;
        guide_pressed_ = guide_known_ && guide_pressed(record.sample.state);
        guide_fresh_ = guide_known_;
        callback_coverage_ = true;
    } else {
        current_pad_ = without_guide(record.sample.state);
        guide_known_ = record.sample.guide_known;
        guide_pressed_ = guide_known_ && guide_pressed(record.sample.state);
    }
    const auto origin = record.kind == capture_record_kind::guide
                            ? history_record_origin::callback_guide
                            : history_record_origin::callback_pad;
    return emit_reading(record.sample, origin, guide_known_);
}

history_detail::cursor_step source_history_cursor::emit_reading(history_sample reading,
    history_record_origin origin,
    bool guide_known) noexcept {
    timeline_floor_qpc_ = max_qpc(reading.effective_qpc, timeline_floor_qpc_);
    reading.state = logical_state(guide_known);
    reading.effective_qpc = timeline_floor_qpc_;
    reading.guide_known = guide_known;
    return history_detail::cursor_step{
        .kind = cursor_step_kind::reading,
        .reading = reading,
        .origin = origin,
    };
}

history_detail::cursor_step source_history_cursor::make_step(cursor_step_kind kind) noexcept {
    return make_step(kind, native_diagnostic{});
}

history_detail::cursor_step source_history_cursor::make_step(cursor_step_kind kind,
    native_diagnostic diagnostic) noexcept {
    auto step = history_detail::cursor_step{
        .kind = kind,
        .native_code = diagnostic.code,
    };
    if (kind == cursor_step_kind::history_lost) {
        step.loss = history_loss::unknown;
    }
    return step;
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

history_detail::cursor_step source_history_cursor::failure_step(
    const native_history_step& step) noexcept {
    switch (step.kind) {
    case native_history_step_kind::provider_failure:
        return make_step(cursor_step_kind::provider_failure,
            native_diagnostic{.code = step.native_code});
    case native_history_step_kind::clock_discontinuity:
        return make_step(cursor_step_kind::clock_discontinuity,
            native_diagnostic{.code = step.native_code});
    case native_history_step_kind::disconnected:
        return make_step(cursor_step_kind::disconnected,
            native_diagnostic{.code = step.native_code});
    case native_history_step_kind::history_lost:
    case native_history_step_kind::incomplete_replay:
    case native_history_step_kind::bootstrap_budget:
        return make_step(cursor_step_kind::history_lost,
            native_diagnostic{.code = step.native_code});
    case native_history_step_kind::exhausted:
        return make_step(cursor_step_kind::exhausted, native_diagnostic{.code = step.native_code});
    case native_history_step_kind::reading:
    case native_history_step_kind::caught_up:
        break;
    }
    return make_step(cursor_step_kind::provider_failure,
        native_diagnostic{.code = step.native_code});
}

void source_history_cursor::advance_capture_position() noexcept {
    if (capture_position_ == std::numeric_limits<std::uint64_t>::max()) {
        capture_position_exhausted_ = true;
        return;
    }
    ++capture_position_;
}

bool source_history_cursor::caught_up_is_qualified() const noexcept {
    if (!callback_coverage_ || !guide_fresh_ || !guide_known_ || capture_position_exhausted_) {
        return false;
    }
    const auto snapshot = capture_.snapshot();
    return !snapshot.closed && same_touch_epoch(snapshot) && snapshot.callback_coverage &&
           snapshot.guide_fresh && snapshot.coverage_generation == coverage_generation_ &&
           snapshot.next_position == capture_position_;
}

source_history_cursor::capture_context_status source_history_cursor::read_capture_context(
    capture_snapshot& snapshot) noexcept {
    snapshot = capture_.snapshot();
    if (snapshot.closed) {
        return capture_context_status::closed;
    }
    if (same_touch_epoch(snapshot)) {
        return capture_context_status::current;
    }
    capture_.record_fallback(input_fallback_reason::epoch_changed);
    pending_native_.reset();
    pending_guide_.reset();
    return capture_context_status::epoch_changed;
}

gamepad_state source_history_cursor::logical_state(bool guide_known) const noexcept {
    auto pad = without_guide(current_pad_);
    if (guide_known && guide_pressed_) {
        pad.buttons |= guide_mask;
    }
    return input::project({.pad = pad, .touch = current_touch_}, capture_.projection());
}

bool source_history_cursor::same_touch_epoch(const capture_snapshot& snapshot) const noexcept {
    return snapshot.input_profile == input_profile_ && snapshot.touch.epoch == touch_epoch_;
}

void source_history_cursor::reset_progress() noexcept {
    native_cursor_.reset();
    pending_native_.reset();
    pending_guide_.reset();
    native_retry_at_.reset();
    capture_position_ = 1U;
    promotion_end_position_ = 0U;
    coverage_generation_ = 0U;
    timeline_floor_qpc_ = 0U;
    current_pad_ = {};
    current_touch_ = input::touch_source::none;
    input_profile_ = {};
    touch_epoch_ = 0U;
    fallback_mode_ = false;
    callback_coverage_ = false;
    guide_fresh_ = false;
    guide_known_ = false;
    guide_pressed_ = false;
    initialized_ = false;
    promotion_pending_ = false;
    capture_position_exhausted_ = false;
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
