#include "capture.hpp"

#include "capture_log.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

namespace inputnext::gameinput_detail {
namespace {

constexpr button_mask guide_mask = static_cast<button_mask>(gamepad_button::guide);

[[nodiscard]] gamepad_state
merge_guide(gamepad_state pad, bool guide_known, bool guide_pressed) noexcept {
    pad.buttons &= ~guide_mask;
    if (guide_known && guide_pressed) {
        pad.buttons |= guide_mask;
    }
    return pad;
}

} // namespace

history_capture::history_capture(input::program mappings, native_input_profile profile) noexcept
    : mappings_(std::move(mappings)),
      input_profile_(profile) {
    if (!mappings_.has_touch_routes()) {
        input_profile_ = {};
        input_profile_.reason = input_fallback_reason::none;
    }
    diagnostics_.configured_path = input_profile_.history;
    diagnostics_.profile = input_profile_;
    record_reason(input_profile_.reason);
}

const input::program& history_capture::projection() const noexcept {
    return mappings_;
}

void history_capture::record_reason(input_fallback_reason reason) noexcept {
    if (reason == input_fallback_reason::none) {
        return;
    }
    diagnostics_.last_reason = reason;
    const auto index = static_cast<std::size_t>(reason);
    if (index < diagnostics_.counts.size() &&
        diagnostics_.counts[index] != std::numeric_limits<std::uint64_t>::max()) {
        ++diagnostics_.counts[index];
    }
}

void history_capture::record_fallback(input_fallback_reason reason) noexcept {
    std::scoped_lock lock{mutex_};
    record_reason(reason);
}

void history_capture::record_selected_history(input_history_path path) noexcept {
    std::scoped_lock lock{mutex_};
    diagnostics_.last_selected_history = path;
}

input_diagnostics history_capture::diagnostics() const noexcept {
    std::scoped_lock lock{mutex_};
    return diagnostics_;
}

void history_capture::update_touch(const input::touch_snapshot& touch) noexcept {
    const bool cut = touch.epoch != touch_.epoch;
    touch_ = touch;
    if (cut) {
        append_cut(capture_record_kind::touch_cut, pad_timestamp_us_, pad_qpc_);
    }
    refresh_fallback_baseline(pad_timestamp_us_, pad_qpc_);
}

void history_capture::invalidate_touch(const input::touch_snapshot& touch,
    input_fallback_reason reason,
    bool revoke_profile,
    std::optional<gamepad_state> projected_pad) noexcept {
    std::scoped_lock lock{mutex_};
    if (closed_) {
        return;
    }
    if (revoke_profile) {
        input_profile_.callback_coherent = false;
        input_profile_.coordinates = touch_coordinate_source::none;
        input_profile_.history = input_history_path::gamepad;
        input_profile_.reason = reason;
        diagnostics_.profile = input_profile_;
    }
    record_reason(reason);
    if (!mappings_.chords().empty() && projected_pad.has_value() &&
        is_valid_gamepad_state(*projected_pad)) {
        auto frame = projected_frame_.value_or(history_sample{
            .source_timestamp_us = pad_timestamp_us_,
            .effective_qpc = pad_qpc_,
        });
        frame.state = *projected_pad;
        projected_frame_ = frame;
    }
    update_touch(touch);
}

void history_capture::append(capture_record_kind kind,
    const gamepad_state& pad,
    bool guide_known,
    bool guide_pressed,
    std::uint64_t source_timestamp_us,
    std::uint64_t qpc) noexcept {
    const auto& state = projected_frame_.has_value() ? projected_frame_->state : pad;
    const auto sample = history_sample{
        .state = merge_guide(state, guide_known, guide_pressed),
        .source_timestamp_us = source_timestamp_us,
        .effective_qpc = qpc,
        .guide_known = guide_known,
    };
    const auto position = log_.append(kind, sample, touch_.source, projected_frame_.has_value());
    if (position == 0U) {
        return;
    }
    const auto cut = capture_boundary{
        .position = position,
        .source_timestamp_us = source_timestamp_us,
    };
    if (kind == capture_record_kind::fallback_cut) {
        last_pad_cut_ = cut;
    } else if (kind == capture_record_kind::touch_cut) {
        last_touch_cut_ = cut;
    }
}

void history_capture::refresh_fallback_baseline(std::uint64_t source_timestamp_us,
    std::uint64_t qpc) noexcept {
    if (!mappings_.chords().empty()) {
        if (!projected_frame_.has_value() || projected_frame_->effective_qpc == 0U) {
            fallback_baseline_.reset();
            return;
        }
        const bool known_guide = guide_fact_.has_value() && guide_fresh_;
        fallback_baseline_ = history_sample{
            .state = merge_guide(projected_frame_->state, known_guide, guide_pressed_),
            .source_timestamp_us = projected_frame_->source_timestamp_us,
            .effective_qpc = projected_frame_->effective_qpc,
            .guide_known = known_guide,
        };
        return;
    }
    if (!pad_known_) {
        fallback_baseline_.reset();
        return;
    }

    const bool known_guide = guide_fact_.has_value() && guide_fresh_;
    std::uint64_t baseline_qpc = (std::max)(pad_qpc_, qpc);
    std::uint64_t baseline_source_timestamp = (std::max)(pad_timestamp_us_, source_timestamp_us);
    if (known_guide) {
        baseline_qpc = (std::max)(baseline_qpc, guide_fact_->effective_qpc);
        baseline_source_timestamp =
            (std::max)(baseline_source_timestamp, guide_fact_->source_timestamp_us);
    }
    fallback_baseline_ = history_sample{
        .state = merge_guide(pad_, known_guide, guide_pressed_),
        .source_timestamp_us = baseline_source_timestamp,
        .effective_qpc = baseline_qpc,
        .guide_known = known_guide,
    };
}

void history_capture::append_cut(capture_record_kind kind,
    std::uint64_t source_timestamp_us,
    std::uint64_t qpc) noexcept {
    append(kind,
        pad_known_ ? pad_ : gamepad_state{},
        guide_fact_.has_value() && guide_fresh_,
        guide_pressed_,
        source_timestamp_us,
        qpc);
}

void history_capture::update_pad(const reading_parts& accepted, bool fallback_cut) noexcept {
    if (!accepted.pad.has_value() || !is_valid_gamepad_state(*accepted.pad)) {
        return;
    }

    if (!pad_known_ && !mappings_.chords().empty()) {
        first_pad_ = capture_boundary{
            .position = log_.next_position(),
            .source_timestamp_us = accepted.source_timestamp_us,
        };
    }
    const bool changed =
        !pad_known_ || pad_ != *accepted.pad || pad_timestamp_us_ != accepted.source_timestamp_us;
    pad_ = *accepted.pad;
    pad_.buttons &= ~guide_mask;
    pad_known_ = true;
    pad_timestamp_us_ = accepted.source_timestamp_us;
    pad_qpc_ = accepted.observation_qpc;
    refresh_fallback_baseline(accepted.source_timestamp_us, accepted.observation_qpc);

    if (fallback_cut && changed) {
        append(capture_record_kind::fallback_cut,
            pad_,
            guide_fact_.has_value() && guide_fresh_,
            guide_pressed_,
            accepted.source_timestamp_us,
            accepted.observation_qpc);
    }
}

void history_capture::update_guide_callback(const reading_parts& accepted) noexcept {
    if (!accepted.guide.has_value()) {
        return;
    }

    guide_pressed_ = *accepted.guide;
    guide_fresh_ = callback_coverage_;
    guide_fact_ = history_sample{
        .state = merge_guide(pad_known_ ? pad_ : gamepad_state{}, true, guide_pressed_),
        .source_timestamp_us = accepted.source_timestamp_us,
        .effective_qpc = accepted.observation_qpc,
        .guide_known = true,
    };

    if (callback_coverage_) {
        append(capture_record_kind::guide,
            pad_known_ ? pad_ : gamepad_state{},
            true,
            guide_pressed_,
            accepted.source_timestamp_us,
            accepted.observation_qpc);
    }
    refresh_fallback_baseline(accepted.source_timestamp_us, accepted.observation_qpc);
}

void history_capture::update_guide_seed(const reading_parts& accepted) noexcept {
    if (!accepted.guide.has_value()) {
        return;
    }

    const bool changed = !guide_fact_.has_value() || guide_pressed_ != *accepted.guide;
    const bool needs_cut = changed || !guide_fresh_;
    guide_pressed_ = *accepted.guide;
    guide_fresh_ = true;
    guide_fact_ = history_sample{
        .state = merge_guide(pad_known_ ? pad_ : gamepad_state{}, true, guide_pressed_),
        .source_timestamp_us = accepted.source_timestamp_us,
        .effective_qpc = accepted.observation_qpc,
        .guide_known = true,
    };

    if (needs_cut) {
        append_cut(capture_record_kind::guide_cut,
            accepted.source_timestamp_us,
            accepted.observation_qpc);
    }
    refresh_fallback_baseline(accepted.source_timestamp_us, accepted.observation_qpc);
}

void history_capture::update_projection(const reading_parts& accepted,
    const std::optional<gamepad_state>& projected_pad) noexcept {
    if (mappings_.chords().empty()) {
        return;
    }
    if (!projected_pad.has_value() || !is_valid_gamepad_state(*projected_pad)) {
        // This position has no projection. An earlier frame cannot stand in for it.
        projected_frame_.reset();
        fallback_baseline_.reset();
        return;
    }
    projected_frame_ = history_sample{
        .state = *projected_pad,
        .source_timestamp_us = accepted.source_timestamp_us,
        .effective_qpc = accepted.observation_qpc,
    };
}

void history_capture::on_callback(const reading_parts& accepted,
    std::optional<gamepad_state> projected_pad) noexcept {
    std::scoped_lock lock{mutex_};
    if (closed_ || log_.exhausted() || accepted.observation_qpc == 0U) {
        return;
    }

    update_projection(accepted, projected_pad);

    const bool has_pad = accepted.pad.has_value() && is_valid_gamepad_state(*accepted.pad);
    const auto old_touch = touch_.source;
    if (has_pad) {
        update_pad(accepted, false);
    }
    if (accepted.resolved_touch.has_value()) {
        update_touch(*accepted.resolved_touch);
    }
    if (callback_coverage_ && pad_known_ && (has_pad || old_touch != touch_.source)) {
        append(capture_record_kind::pad,
            pad_,
            guide_fact_.has_value() && guide_fresh_,
            guide_pressed_,
            accepted.source_timestamp_us,
            accepted.observation_qpc);
    }

    update_guide_callback(accepted);
    if (!callback_coverage_) {
        refresh_fallback_baseline(accepted.source_timestamp_us, accepted.observation_qpc);
    }
}

void history_capture::on_seed(const reading_parts& accepted,
    std::optional<gamepad_state> projected_pad) noexcept {
    std::scoped_lock lock{mutex_};
    if (closed_ || log_.exhausted() || accepted.observation_qpc == 0U) {
        return;
    }

    update_projection(accepted, projected_pad);

    if (accepted.pad.has_value() && is_valid_gamepad_state(*accepted.pad)) {
        update_pad(accepted, true);
    }
    if (accepted.resolved_touch.has_value()) {
        const auto old_touch = touch_;
        update_touch(*accepted.resolved_touch);
        if (old_touch.source != touch_.source && old_touch.epoch == touch_.epoch) {
            append_cut(capture_record_kind::touch_cut,
                accepted.source_timestamp_us,
                accepted.observation_qpc);
        }
    }
    update_guide_seed(accepted);
    refresh_fallback_baseline(accepted.source_timestamp_us, accepted.observation_qpc);
}

void history_capture::set_callback_coverage(bool active) noexcept {
    std::scoped_lock lock{mutex_};
    if (closed_ || callback_coverage_ == active) {
        return;
    }

    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    if (coverage_generation_ == maximum) {
        callback_coverage_ = active;
        guide_fresh_ = false;
        fallback_baseline_.reset();
        log_.exhaust();
        return;
    }

    callback_coverage_ = active;
    ++coverage_generation_;
    guide_fresh_ = false;

    const auto cut = guide_fact_.value_or(history_sample{});
    append(capture_record_kind::guide_cut,
        pad_known_ ? pad_ : gamepad_state{},
        false,
        guide_pressed_,
        cut.source_timestamp_us,
        cut.effective_qpc);
    refresh_fallback_baseline(cut.source_timestamp_us, cut.effective_qpc);
}

void history_capture::close() noexcept {
    std::scoped_lock lock{mutex_};
    if (closed_) {
        return;
    }
    callback_coverage_ = false;
    guide_fresh_ = false;
    closed_ = true;
    log_.close();
}

capture_snapshot history_capture::snapshot() const noexcept {
    std::scoped_lock lock{mutex_};
    return capture_snapshot{
        .fallback_baseline = fallback_baseline_,
        .first_pad = first_pad_,
        .last_pad_cut = last_pad_cut_,
        .last_touch_cut = last_touch_cut_,
        .guide_fact = guide_fact_,
        .next_position = log_.next_position(),
        .oldest_position = log_.oldest_position(),
        .tail_position = log_.tail_position(),
        .overwritten_control_position = log_.overwritten_control_position(),
        .coverage_generation = coverage_generation_,
        .callback_coverage = callback_coverage_,
        .guide_fresh = guide_fresh_,
        .closed = closed_,
        .exhausted = log_.exhausted(),
        .touch = touch_,
        .input_profile = input_profile_,
    };
}

capture_read history_capture::read(std::uint64_t position) const noexcept {
    std::scoped_lock lock{mutex_};
    return log_.read(position);
}

} // namespace inputnext::gameinput_detail
