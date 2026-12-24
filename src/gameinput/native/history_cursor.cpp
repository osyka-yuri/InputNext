#include "history_cursor.hpp"

#include "gameinput/history/clock_mapping.hpp"
#include "gameinput/input_profile.hpp"
#include "history.hpp"
#include "history_api.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"
#include "port.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/input_sample.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <utility>

namespace inputnext::gameinput_detail {
namespace {

constexpr std::uint32_t bootstrap_limit = 256U;

[[nodiscard]] native_history_step clock_discontinuity() noexcept {
    return native_history_step{.kind = native_history_step_kind::clock_discontinuity};
}

[[nodiscard]] native_failure clock_failure(std::uint32_t native_code = 0U) noexcept {
    return native_failure{
        .cause = native_failure_cause::clock_discontinuity,
        .native_code = native_code,
    };
}

struct initial_clock_sample final {
    history_clock_anchor anchor{};
    std::uint64_t source_timestamp_us{};
    std::uint64_t qpc_frequency{};
};

[[nodiscard]] native_result<initial_clock_sample> sample_initial_clock(
    native_history_api& api) noexcept {
    const auto frequency = api.query_qpc_frequency();
    if (!frequency.has_value()) {
        return std::unexpected(clock_failure(frequency.error().native_code));
    }
    if (*frequency == 0U) {
        return std::unexpected(clock_failure());
    }

    const auto qpc_before = api.query_qpc();
    if (!qpc_before.has_value()) {
        return std::unexpected(clock_failure(qpc_before.error().native_code));
    }
    if (*qpc_before == 0U) {
        return std::unexpected(clock_failure());
    }

    const auto source_anchor = api.current_timestamp();
    const auto qpc_after = api.query_qpc();
    if (!qpc_after.has_value()) {
        return std::unexpected(clock_failure(qpc_after.error().native_code));
    }
    if (*qpc_after < *qpc_before) {
        return std::unexpected(clock_failure());
    }

    return initial_clock_sample{
        .anchor =
            history_clock_anchor{
                .source_timestamp_us = source_anchor,
                .qpc = *qpc_before,
                .qpc_frequency = *frequency,
            },
        .source_timestamp_us = source_anchor,
        .qpc_frequency = *frequency,
    };
}

[[nodiscard]] native_result<std::uint64_t> map_initial_reading(native_history_api& api,
    const initial_clock_sample& sample,
    const std::uint64_t reading_timestamp) noexcept {
    const auto mapped_reading = map_history_timestamp(sample.anchor, reading_timestamp);
    const auto capture_qpc = api.query_qpc();
    if (!mapped_reading.has_value()) {
        return std::unexpected(clock_failure());
    }
    if (!capture_qpc.has_value()) {
        return std::unexpected(clock_failure(capture_qpc.error().native_code));
    }
    if (*capture_qpc == 0U) {
        return std::unexpected(clock_failure());
    }

    return (std::max)(mapped_reading->qpc, *capture_qpc);
}

[[nodiscard]] native_failure bootstrap_failure(input_fallback_reason reason,
    native_failure_cause cause = native_failure_cause::native_failure,
    std::uint32_t native_code = 0U) noexcept {
    return native_failure{
        .cause = cause,
        .native_code = native_code,
        .input_reason = reason,
    };
}

[[nodiscard]] input_fallback_reason touch_fallback_reason(
    const input::touch_snapshot& snapshot) noexcept {
    switch (snapshot.reason) {
    case input::touch_loss_reason::none:
        return input_fallback_reason::none;
    case input::touch_loss_reason::initial_click_held:
        return input_fallback_reason::incomplete_replay;
    case input::touch_loss_reason::missing_click:
        return input_fallback_reason::missing_click;
    case input::touch_loss_reason::incoherent_reading:
        return input_fallback_reason::incoherent_reading;
    case input::touch_loss_reason::incomplete_contacts:
    case input::touch_loss_reason::invalid_coordinates:
        return input_fallback_reason::invalid_coordinates;
    case input::touch_loss_reason::unsupported_capability:
        return input_fallback_reason::unsupported_capability;
    }
    return input_fallback_reason::incoherent_reading;
}

} // namespace

native_history_cursor_impl::reading_reference::reading_reference(native_history_api& api,
    void* reading) noexcept
    : api_(&api),
      reading_(reading) {
}

native_history_cursor_impl::reading_reference::~reading_reference() {
    reset();
}

native_history_cursor_impl::reading_reference::reading_reference(reading_reference&& other) noexcept
    : api_(std::exchange(other.api_, nullptr)),
      reading_(std::exchange(other.reading_, nullptr)) {
}

native_history_cursor_impl::reading_reference&
native_history_cursor_impl::reading_reference::operator=(reading_reference&& other) noexcept {
    if (this != &other) {
        reset();
        api_ = std::exchange(other.api_, nullptr);
        reading_ = std::exchange(other.reading_, nullptr);
    }
    return *this;
}

void* native_history_cursor_impl::reading_reference::get() const noexcept {
    return reading_;
}

void native_history_cursor_impl::reading_reference::reset() noexcept {
    if (api_ != nullptr && reading_ != nullptr) {
        api_->release_reading(reading_);
    }
    api_ = nullptr;
    reading_ = nullptr;
}

void native_history_cursor_impl::reading_reference::reset(native_history_api& api,
    void* reading) noexcept {
    reset();
    if (reading != nullptr) {
        api_ = &api;
        reading_ = reading;
    }
}

native_history_cursor_impl::native_history_cursor_impl(std::unique_ptr<native_history_api> api,
    native_device_handle device,
    native_input_profile profile,
    input::touch_snapshot touch_context) noexcept
    : api_(std::move(api)),
      device_(device),
      profile_(profile),
      touch_context_(touch_context) {
    if (api_ != nullptr && device_.valid()) {
        api_->retain_session(device_);
        session_retained_ = true;
    }
}

native_history_cursor_impl::~native_history_cursor_impl() {
    reference_.reset();
    if (session_retained_) {
        api_->release_session(device_);
    }
}

std::uint32_t native_history_cursor_impl::bootstrap_transitions() const noexcept {
    return bootstrap_transitions_;
}

native_result<native_history_seed> native_history_cursor_impl::start() noexcept {
    return start(input::program::identity());
}

native_result<native_history_seed> native_history_cursor_impl::start(
    const input::program& mappings) noexcept {
    chord_mappings_ = mappings;
    return start_current();
}

native_result<native_history_seed> native_history_cursor_impl::start_current() noexcept {
    bootstrap_transitions_ = 0U;
    reference_.reset();
    initialized_ = false;
    checkpoint_qpc_ = 0U;
    chord_state_ = {};
    if (api_ == nullptr || !session_retained_) {
        return std::unexpected(native_failure{});
    }

    const auto composite = profile_.history == input_history_path::composite;
    if (composite && !profile_.touch_enabled()) {
        return std::unexpected(native_failure{
            .cause = native_failure_cause::api_unavailable,
            .input_reason = input_fallback_reason::unsupported_capability,
        });
    }
    const auto start_clock = sample_initial_clock(*api_);
    if (!start_clock.has_value()) {
        return std::unexpected(start_clock.error());
    }
    auto current = read_current(composite);
    if (!current.has_value()) {
        return std::unexpected(current.error());
    }
    const auto source_timestamp = current->timestamp;

    const auto mapped_reading = map_initial_reading(*api_, *start_clock, source_timestamp);
    if (!mapped_reading.has_value()) {
        return std::unexpected(mapped_reading.error());
    }
    const auto baseline_qpc = *mapped_reading;

    const auto replay_anchor = restore_start_state(*current);
    if (!replay_anchor.has_value()) {
        return std::unexpected(replay_anchor.error());
    }

    reference_ = std::move(current->reading);
    anchor_ = start_clock->anchor;
    last_observed_timestamp_us_ = start_clock->source_timestamp_us;
    last_reading_timestamp_us_ = source_timestamp;
    timeline_floor_qpc_ = baseline_qpc;
    initialized_ = baseline_qpc != 0U;
    if (!initialized_) {
        reference_.reset();
        return std::unexpected(clock_failure());
    }

    const auto touch = composite ? touch_resolver_.snapshot() : input::touch_snapshot{};
    return native_history_seed{
        .baseline =
            input_update{
                .state = current->frame.pad,
                .source_timestamp_us = source_timestamp,
                .observation_qpc = baseline_qpc,
            },
        .qpc_frequency = start_clock->qpc_frequency,
        .touch = touch.source,
        .resolved_touch = touch,
        .chords = chord_state_,
        .bootstrap_anchor_timestamp_us = *replay_anchor,
        .bootstrap_transitions = bootstrap_transitions_,
    };
}

native_result<native_history_cursor_impl::reading_sample> native_history_cursor_impl::read_current(
    const bool composite) noexcept {
    const auto current =
        composite ? api_->current_composite(device_, profile_) : api_->current_pad(device_);
    reading_reference reading{*api_, current.reading};
    if (current.kind != native_history_read_kind::reading || reading.get() == nullptr) {
        const auto cause = current.kind == native_history_read_kind::disconnected
                               ? native_failure_cause::device_disconnected
                               : native_failure_cause::no_current_reading;
        return std::unexpected(native_failure{.cause = cause, .native_code = current.native_code});
    }

    native_history_frame frame{};
    if (composite) {
        const auto sample = read_composite_frame(reading.get());
        if (!sample.has_value()) {
            return std::unexpected(bootstrap_failure(sample.error(),
                native_failure_cause::native_failure,
                current.native_code));
        }
        frame = *sample;
    } else {
        auto pad = api_->read_gamepad(reading.get());
        if (!pad.has_value()) {
            return std::unexpected(pad.error());
        }
        if (!is_valid_gamepad_state(*pad)) {
            return std::unexpected(native_failure{
                .cause = native_failure_cause::native_failure,
                .native_code = current.native_code,
            });
        }
        frame.pad = *pad;
    }

    return reading_sample{
        .reading = std::move(reading),
        .frame = frame,
        .timestamp = api_->reading_timestamp(current.reading),
    };
}

native_result<std::uint64_t> native_history_cursor_impl::restore_start_state(
    const reading_sample& current) noexcept {
    const bool composite = profile_.history == input_history_path::composite;
    if (chord_mappings_.has_touch_chords() && profile_.touch_enabled() && !composite) {
        return std::unexpected(bootstrap_failure(input_fallback_reason::unsupported_capability,
            native_failure_cause::api_unavailable));
    }

    static_cast<void>(touch_resolver_.reset());
    const bool click_held = composite && current.frame.touch.click_pressed;
    if (chord_mappings_.chords().empty() && !click_held) {
        static_cast<void>(observe_frame(current.frame));
        return 0U;
    }

    if (click_held &&
        (!touch_context_.first_accepted_timestamp.has_value() || touch_context_.awaiting_release)) {
        return std::unexpected(bootstrap_failure(input_fallback_reason::incomplete_replay));
    }
    const auto first_accepted_timestamp =
        click_held ? touch_context_.first_accepted_timestamp : std::nullopt;
    if (is_reset_frame(current.frame, current.timestamp, first_accepted_timestamp)) {
        static_cast<void>(observe_frame(current.frame));
        return current.timestamp;
    }

    auto anchor = find_released_reset(current, first_accepted_timestamp);
    if (!anchor.has_value()) {
        return std::unexpected(anchor.error());
    }
    return replay_from_reset(std::move(*anchor), current);
}

native_result<native_history_cursor_impl::reading_sample>
native_history_cursor_impl::find_released_reset(const reading_sample& current,
    const std::optional<std::uint64_t> first_accepted_timestamp) noexcept {
    const bool composite = profile_.history == input_history_path::composite;
    reading_reference walk_reading;
    auto* cursor = current.reading.get();
    auto newer_timestamp = current.timestamp;

    while (bootstrap_transitions_ < bootstrap_limit) {
        const auto previous = composite ? api_->previous_composite(device_, cursor, profile_)
                                        : api_->previous_pad(device_, cursor);
        reading_reference candidate{*api_, previous.reading};
        if (previous.kind != native_history_read_kind::reading || candidate.get() == nullptr) {
            if (previous.kind == native_history_read_kind::disconnected) {
                return std::unexpected(native_failure{
                    .cause = native_failure_cause::device_disconnected,
                    .native_code = previous.native_code,
                });
            }
            const auto reason = previous.kind == native_history_read_kind::reference_too_old ||
                                        previous.kind == native_history_read_kind::no_reading
                                    ? input_fallback_reason::history_lost
                                    : input_fallback_reason::incomplete_replay;
            return std::unexpected(bootstrap_failure(reason,
                native_failure_cause::native_failure,
                previous.native_code));
        }
        ++bootstrap_transitions_;

        if (api_->same_reading(candidate.get(), cursor)) {
            return std::unexpected(bootstrap_failure(input_fallback_reason::incomplete_replay));
        }
        const auto candidate_timestamp = api_->reading_timestamp(candidate.get());
        if (candidate_timestamp > newer_timestamp) {
            return std::unexpected(bootstrap_failure(input_fallback_reason::incomplete_replay,
                native_failure_cause::clock_discontinuity));
        }

        const auto frame = read_replay_frame(candidate.get());
        if (!frame.has_value()) {
            return std::unexpected(bootstrap_failure(frame.error()));
        }
        if (is_reset_frame(*frame, candidate_timestamp, first_accepted_timestamp)) {
            return reading_sample{
                .reading = std::move(candidate),
                .frame = *frame,
                .timestamp = candidate_timestamp,
            };
        }

        newer_timestamp = candidate_timestamp;
        walk_reading = std::move(candidate);
        cursor = walk_reading.get();
    }

    return std::unexpected(bootstrap_failure(input_fallback_reason::bootstrap_budget));
}

bool native_history_cursor_impl::is_reset_frame(const native_history_frame& frame,
    const std::uint64_t timestamp,
    const std::optional<std::uint64_t> first_accepted_timestamp) const noexcept {
    // The whole composite stream needs a released click to restore its latched side.
    if (frame.touch.click_pressed ||
        (first_accepted_timestamp.has_value() && timestamp <= *first_accepted_timestamp)) {
        return false;
    }
    return input::chords_neutral({.pad = frame.pad, .touch_known = true}, chord_mappings_);
}

native_result<std::uint64_t> native_history_cursor_impl::replay_from_reset(reading_sample anchor,
    const reading_sample& current) noexcept {
    const auto anchor_timestamp = anchor.timestamp;
    static_cast<void>(observe_frame(anchor.frame));
    while (!api_->same_reading(anchor.reading.get(), current.reading.get())) {
        if (bootstrap_transitions_ >= bootstrap_limit) {
            return std::unexpected(bootstrap_failure(input_fallback_reason::bootstrap_budget));
        }
        auto next = read_next_bootstrap(anchor, current);
        if (!next.has_value()) {
            return std::unexpected(next.error());
        }
        static_cast<void>(observe_frame(next->frame));
        anchor = std::move(*next);
    }
    return anchor_timestamp;
}

native_result<native_history_cursor_impl::reading_sample>
native_history_cursor_impl::read_next_bootstrap(const reading_sample& previous,
    const reading_sample& current) noexcept {
    const bool composite = profile_.history == input_history_path::composite;
    auto* const anchor = previous.reading.get();
    const auto next = composite ? api_->next_composite(device_, anchor, profile_)
                                : api_->next_pad(device_, anchor);
    reading_reference reading{*api_, next.reading};
    if (next.kind != native_history_read_kind::reading || reading.get() == nullptr) {
        if (next.kind == native_history_read_kind::disconnected) {
            return std::unexpected(native_failure{
                .cause = native_failure_cause::device_disconnected,
                .native_code = next.native_code,
            });
        }
        return std::unexpected(bootstrap_failure(input_fallback_reason::incomplete_replay,
            native_failure_cause::native_failure,
            next.native_code));
    }
    ++bootstrap_transitions_;
    if (api_->same_reading(anchor, reading.get())) {
        return std::unexpected(bootstrap_failure(input_fallback_reason::incomplete_replay));
    }
    const bool at_current = api_->same_reading(reading.get(), current.reading.get());
    const auto timestamp = at_current ? current.timestamp : api_->reading_timestamp(reading.get());
    if (timestamp < previous.timestamp || timestamp > current.timestamp) {
        return std::unexpected(bootstrap_failure(input_fallback_reason::incomplete_replay,
            native_failure_cause::clock_discontinuity));
    }

    // The current reading is already decoded. Reuse it so the seed and replay share one frame.
    const auto frame = at_current ? current.frame : read_replay_frame(reading.get());
    if (!frame.has_value()) {
        return std::unexpected(bootstrap_failure(frame.error()));
    }
    return reading_sample{
        .reading = std::move(reading),
        .frame = *frame,
        .timestamp = timestamp,
    };
}

std::expected<native_history_frame, input_fallback_reason>
native_history_cursor_impl::read_composite_frame(void* reading) const noexcept {
    const auto result = api_->read_composite(reading, profile_);
    if (!result.has_value() || !is_valid_gamepad_state(result->pad)) {
        return std::unexpected(input_fallback_reason::incoherent_reading);
    }
    if (result->touch.click_status != input::observation_status::observed) {
        return std::unexpected(input_fallback_reason::missing_click);
    }
    if (!result->touch.same_reading ||
        result->touch.source_timestamp != api_->reading_timestamp(reading)) {
        return std::unexpected(input_fallback_reason::incoherent_reading);
    }
    return *result;
}

std::expected<native_history_frame, input_fallback_reason>
native_history_cursor_impl::read_replay_frame(void* reading) const noexcept {
    if (profile_.history == input_history_path::composite) {
        return read_composite_frame(reading);
    }
    const auto pad = api_->read_gamepad(reading);
    if (!pad.has_value() || !is_valid_gamepad_state(*pad)) {
        return std::unexpected(input_fallback_reason::incoherent_reading);
    }
    return native_history_frame{.pad = *pad};
}

input::touch_snapshot native_history_cursor_impl::observe_frame(
    const native_history_frame& frame) noexcept {
    const auto touch = profile_.history == input_history_path::composite
                           ? touch_resolver_.observe(frame.touch)
                           : input::touch_snapshot{};
    if (!chord_mappings_.chords().empty()) {
        input::resolve_chords({.pad = frame.pad, .touch = touch.source, .touch_known = true},
            chord_mappings_,
            chord_state_);
    }
    return touch;
}

native_history_step native_history_cursor_impl::failure_step(native_history_read read) noexcept {
    if (read.reading != nullptr) {
        const reading_reference unexpected_reading{*api_, read.reading};
    }

    switch (read.kind) {
    case native_history_read_kind::reference_too_old:
        return native_history_step{
            .kind = native_history_step_kind::history_lost,
            .native_code = read.native_code,
            .fallback_reason = input_fallback_reason::history_lost,
        };
    case native_history_read_kind::disconnected:
        return native_history_step{
            .kind = native_history_step_kind::disconnected,
            .native_code = read.native_code,
        };
    case native_history_read_kind::reading:
    case native_history_read_kind::no_reading:
    case native_history_read_kind::failure:
        return native_history_step{
            .kind = native_history_step_kind::provider_failure,
            .native_code = read.native_code,
        };
    }
    return native_history_step{
        .kind = native_history_step_kind::provider_failure,
        .native_code = read.native_code,
    };
}

native_history_step native_history_cursor_impl::next() noexcept {
    if (!initialized_ || api_ == nullptr || reference_.get() == nullptr) {
        return native_history_step{.kind = native_history_step_kind::provider_failure};
    }

    const auto observed_timestamp = api_->current_timestamp();
    if (observed_timestamp < last_observed_timestamp_us_) {
        return clock_discontinuity();
    }
    last_observed_timestamp_us_ = observed_timestamp;

    const bool composite = profile_.history == input_history_path::composite;
    const auto next_reading = composite ? api_->next_composite(device_, reference_.get(), profile_)
                                        : api_->next_pad(device_, reference_.get());
    if (next_reading.kind == native_history_read_kind::no_reading) {
        return caught_up(next_reading, observed_timestamp);
    }
    if (next_reading.kind != native_history_read_kind::reading || next_reading.reading == nullptr) {
        return failure_step(next_reading);
    }

    return process_next_reading(next_reading);
}

native_history_step native_history_cursor_impl::caught_up(native_history_read read,
    const std::uint64_t observed_timestamp) noexcept {
    if (read.reading != nullptr) {
        const reading_reference unexpected_reading{*api_, read.reading};
    }
    const auto mapped_observation =
        map_history_timestamp(anchor_, observed_timestamp, timeline_floor_qpc_);
    if (!mapped_observation.has_value()) {
        return clock_discontinuity();
    }
    checkpoint_qpc_ = (std::max)(timeline_floor_qpc_, mapped_observation->qpc);
    timeline_floor_qpc_ = checkpoint_qpc_;
    return native_history_step{
        .kind = native_history_step_kind::caught_up,
        .checkpoint_qpc = checkpoint_qpc_,
    };
}

native_history_step native_history_cursor_impl::process_next_reading(
    const native_history_read read) noexcept {
    reading_reference reading{*api_, read.reading};
    const bool composite = profile_.history == input_history_path::composite;
    const auto source_timestamp = api_->reading_timestamp(reading.get());
    if (source_timestamp < last_reading_timestamp_us_) {
        return clock_discontinuity();
    }

    const auto mapped = map_history_timestamp(anchor_, source_timestamp, timeline_floor_qpc_);
    if (!mapped.has_value()) {
        return clock_discontinuity();
    }

    native_history_frame frame{};
    if (composite) {
        const auto sample = read_composite_frame(reading.get());
        if (!sample.has_value()) {
            return native_history_step{
                .kind = native_history_step_kind::incomplete_replay,
                .native_code = read.native_code,
                .fallback_reason = sample.error(),
            };
        }
        frame = *sample;
    } else {
        auto pad = api_->read_gamepad(reading.get());
        if (!pad.has_value() || !is_valid_gamepad_state(*pad)) {
            const auto failure = pad.has_value()
                                     ? native_failure{.cause = native_failure_cause::native_failure}
                                     : pad.error();
            return native_history_step{
                .kind = native_history_step_kind::provider_failure,
                .native_code = failure.native_code,
            };
        }
        frame.pad = *pad;
    }
    const auto resolved_touch = observe_frame(frame);

    last_reading_timestamp_us_ = source_timestamp;
    timeline_floor_qpc_ = mapped->qpc;
    reference_ = std::move(reading);
    return native_history_step{
        .kind = native_history_step_kind::reading,
        .reading =
            input_update{
                .state = frame.pad,
                .source_timestamp_us = source_timestamp,
                .observation_qpc = mapped->qpc,
            },
        .checkpoint_qpc = checkpoint_qpc_,
        .touch = resolved_touch.source,
        .resolved_touch = resolved_touch,
        .chords = chord_state_,
        .fallback_reason = touch_fallback_reason(resolved_touch),
    };
}

} // namespace inputnext::gameinput_detail
