#include "publication_source.hpp"

#include "gameinput/core/discrete_input_tracker.hpp"
#include "gameinput/history/capture.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/reading_capture.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/pointer_intent.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
#include "input/system_input_events.hpp"
#include "input/touch_resolver.hpp"
#include <inputnext/error.hpp>
#include <inputnext/gamepad_state.hpp>
#include <inputnext/input_binding.hpp>
#include <inputnext/input_sample.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <optional>

namespace inputnext::gameinput_detail {
namespace {

constexpr button_mask guide_mask = static_cast<button_mask>(gamepad_button::guide);

struct lane_selection final {
    bool pad{};
    bool guide{};
    bool stale_seed{};
};

[[nodiscard]] gamepad_state
merge_state(gamepad_state pad, bool guide_known, bool guide_pressed) noexcept {
    pad.buttons &= ~guide_mask;
    if (guide_known && guide_pressed) {
        pad.buttons |= guide_mask;
    }
    return pad;
}

[[nodiscard]] lane_selection select_lanes(const reading_parts& parts,
    seed_ticket ticket,
    bool is_seed,
    seed_ticket current_epochs) noexcept {
    const bool pad_stale =
        is_seed && parts.pad.has_value() && ticket.pad_epoch != current_epochs.pad_epoch;
    const bool guide_stale =
        is_seed && parts.guide.has_value() && ticket.guide_epoch != current_epochs.guide_epoch;
    return lane_selection{
        .pad = parts.pad.has_value() && is_valid_gamepad_state(*parts.pad) && !pad_stale,
        .guide = parts.guide.has_value() && !guide_stale,
        .stale_seed = pad_stale || guide_stale,
    };
}

void observe_remapped_touch(input::touch_resolver& resolver,
    const reading_parts& parts,
    bool accept_pad) noexcept {
    auto observation = parts.touch.value_or(input::touch_observation{});
    // A claimed touch observation without its required pad view cannot create a source.
    if ((!accept_pad || observation.source_timestamp != parts.source_timestamp_us) &&
        observation.click_status == input::observation_status::observed) {
        observation.click_status = input::observation_status::unavailable;
    }
    observation.source_timestamp = parts.source_timestamp_us;
    static_cast<void>(resolver.observe(observation));
}

} // namespace

publication_source::publication_source(publication_epoch_seed seed,
    const input::program& mappings,
    native_input_profile profile,
    system_input::input_sink* system_input) noexcept
    : history_(mappings, profile),
      pad_epoch_(seed.pad_epoch),
      guide_epoch_(seed.guide_epoch),
      touch_epoch_(seed.touch_epoch),
      system_input_sink_(system_input),
      touch_enabled_(mappings.has_touch_routes() && profile.touch_enabled()) {
    const auto capture = select_reading_capture(mappings, profile);
    if (system_input != nullptr &&
        (mappings.has_discrete_system_routes() || capture.pointer_contacts || capture.gyro)) {
        discrete_input_tracker_.reset(
            new (std::nothrow) discrete_input_tracker{*system_input, history_.projection()});
    }
    if (discrete_input_tracker_ != nullptr && capture.gyro) {
        gyro_tracker_.emplace(mappings.gyro());
    }
    if (discrete_input_tracker_ != nullptr && capture.pointer_contacts) {
        const auto& system_routes = history_.projection();
        input::pointer_tracking_options options{
            .cursor_enabled = mappings.touchpad_cursor_enabled(),
            .swipe_directions = {},
            .tap_enabled = system_routes.system_binding_id(input::source::tap).has_value(),
            .two_finger_tap_enabled =
                system_routes.system_binding_id(input::source::two_finger_tap).has_value(),
            .scroll_enabled = mappings.touchpad_scroll_enabled(),
            .drag_enabled = mappings.tap_drag_enabled(),
            .swipes = system_routes.swipes(),
            .gestures = system_routes.gestures(),
        };
        for (std::size_t index = 0U; index < swipe_sources.size(); ++index) {
            options.swipe_directions[index] =
                system_routes.system_binding_id(swipe_sources[index]).has_value();
        }
        pointer_tracker_.emplace(input::pointer_surface_size{.width = profile.surface_width,
                                     .height = profile.surface_height},
            options);
    }
}

bind_outcome publication_source::bind(producer_binding binding) {
    std::scoped_lock lock{mutex_};
    if (closed_) {
        return bind_outcome::closed;
    }
    if (producer_.has_value()) {
        return bind_outcome::already_bound;
    }
    producer_.emplace(binding);
    return bind_outcome::bound;
}

seed_ticket publication_source::before_seed() const {
    std::scoped_lock lock{mutex_};
    return seed_ticket{.pad_epoch = pad_epoch_,
        .guide_epoch = guide_epoch_,
        .touch_epoch = touch_epoch_,
        .touch_generation = touch_.snapshot().epoch};
}

publication_outcome publication_source::on_callback(const reading_parts& parts,
    const bool accept_pointer) {
    std::scoped_lock lock{mutex_};
    accepted_capture capture{};
    const auto outcome = apply_locked(parts, {}, false, {}, capture);
    if (discrete_input_tracker_ && parts.pad && !capture.pad) {
        discrete_input_tracker_->invalidate_gesture_modifiers();
    }
    input::pointer_intent intent{};
    bool pointer_observed{};
    if (accept_pointer && outcome != publication_outcome::closed &&
        outcome != publication_outcome::revision_exhausted &&
        outcome != publication_outcome::epoch_exhausted) {
        // A callback may contain only pointer input. Observe it after any discrete baseline.
        pointer_observed = observe_pointer_locked(parts, capture.pad, intent);
    }
    publish_pointer_intent(intent, parts.observation_qpc);
    if (capture.pending) {
        capture_accepted(parts,
            capture.pad,
            capture.guide,
            capture.touch,
            capture.seed,
            capture.projected_pad);
    }
    if (pointer_observed && outcome == publication_outcome::invalid) {
        return publication_outcome::partial_only;
    }
    return outcome;
}

publication_outcome publication_source::on_seed(seed_ticket ticket,
    const reading_parts& parts,
    const system_input_seed_ticket system_input_ticket) {
    std::scoped_lock lock{mutex_};
    accepted_capture capture{};
    const auto outcome = apply_locked(parts, ticket, true, system_input_ticket, capture);
    publish_pointer_intent({}, 0U);
    if (capture.pending) {
        capture_accepted(parts,
            capture.pad,
            capture.guide,
            capture.touch,
            capture.seed,
            capture.projected_pad);
    }
    return outcome;
}

history_capture& publication_source::history() noexcept {
    return history_;
}

bool publication_source::invalidate_touch_locked(input_fallback_reason reason,
    bool revoke_profile) {
    if (!touch_enabled_) {
        return true;
    }
    auto candidate = touch_;
    const auto resolved = candidate.invalidate(input::touch_loss_reason::missing_click);
    auto next_chords = chords_;
    std::optional<gamepad_state> projected_pad;
    if (pad_known_ && resolved.source != touch_.snapshot().source) {
        const input::physical_frame physical{
            .pad = merge_state(pad_state_, guide_known_, guide_pressed_),
            .touch = resolved.source,
        };
        const auto& mappings = history_.projection();
        const bool has_chords = !mappings.chords().empty();
        if (has_chords) {
            input::resolve_chords(physical, mappings, next_chords);
        }
        const auto state = input::project(physical, mappings, next_chords);
        const auto result = producer_.value_or(producer_binding{})
                                .publish(input_update{
                                    .state = state,
                                    .source_timestamp_us = last_source_timestamp_us_,
                                    .observation_qpc = last_observation_qpc_,
                                });
        if (!result.has_value()) {
            // The old snapshot cannot be neutralized. End the stream without committing
            // a touch state that was never published.
            close_locked();
            return false;
        }
        if (has_chords) {
            projected_pad = state;
        }
    }
    touch_ = candidate;
    chords_ = next_chords;
    if (revoke_profile) {
        touch_enabled_ = false;
    }
    if (discrete_input_tracker_ != nullptr) {
        pad_touch_observation_.reset();
        pad_touch_observation_accepted_ = false;
        discrete_input_tracker_->invalidate_touch();
        publish_pointer_intent({}, 0U);
    }
    history_.invalidate_touch(resolved, reason, revoke_profile, projected_pad);
    return true;
}

void publication_source::set_callback_coverage(bool active) {
    std::scoped_lock lock{mutex_};
    if (closed_) {
        return;
    }
    callbacks_suspended_ = !active;
    if (!active) {
        if (discrete_input_tracker_) {
            discrete_input_tracker_->invalidate_gesture_modifiers();
        }
        invalidate_pointer_locked();
        if (!invalidate_touch_locked(input_fallback_reason::epoch_changed, false)) {
            return;
        }
    }
    history_.set_callback_coverage(active);
}

publication_outcome publication_source::apply_locked(const reading_parts& parts,
    seed_ticket ticket,
    bool is_seed,
    const system_input_seed_ticket system_input_ticket,
    accepted_capture& capture) {
    if (closed_) {
        return publication_outcome::closed;
    }
    if (fault_ != publication_fault::none) {
        return publication_outcome::epoch_exhausted;
    }
    if (!producer_.has_value()) {
        close_locked();
        return publication_outcome::closed;
    }
    if (parts.observation_qpc == 0U) {
        return publication_outcome::invalid;
    }

    const auto lanes = select_lanes(parts,
        ticket,
        is_seed,
        seed_ticket{.pad_epoch = pad_epoch_, .guide_epoch = guide_epoch_});
    const bool touch_applicable =
        touch_enabled_ && !callbacks_suspended_ &&
        ((parts.touch.has_value() &&
             parts.touch->click_status != input::observation_status::not_applicable) ||
            lanes.pad);
    const bool stale_touch =
        is_seed && touch_applicable &&
        (ticket.touch_epoch != touch_epoch_ || ticket.touch_generation != touch_.snapshot().epoch);
    bool accept_touch = touch_applicable && !stale_touch;
    if (!is_seed && accept_touch && touch_epoch_ == std::numeric_limits<std::uint64_t>::max()) {
        if (!invalidate_touch_locked(input_fallback_reason::epoch_changed, true)) {
            return publication_outcome::closed;
        }
        accept_touch = false;
    }
    if (!lanes.pad && !lanes.guide && !accept_touch) {
        return is_seed && (lanes.stale_seed || stale_touch) ? publication_outcome::stale_seed
                                                            : publication_outcome::invalid;
    }
    if (!is_seed && !advance_callback_epochs(lanes.pad, lanes.guide, accept_touch)) {
        return publication_outcome::epoch_exhausted;
    }
    return publish_selected(parts,
        lanes.pad,
        lanes.guide,
        accept_touch,
        is_seed,
        system_input_ticket,
        capture);
}

bool publication_source::advance_callback_epochs(bool accept_pad,
    bool accept_guide,
    bool accept_touch) noexcept {
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    if (accept_pad && pad_epoch_ == maximum) {
        fault_ = publication_fault::pad_epoch_exhausted;
        return false;
    }
    if (accept_guide && guide_epoch_ == maximum) {
        fault_ = publication_fault::guide_epoch_exhausted;
        return false;
    }
    if (accept_pad) {
        ++pad_epoch_;
    }
    if (accept_guide) {
        ++guide_epoch_;
    }
    if (accept_touch) {
        ++touch_epoch_;
    }
    return true;
}

void publication_source::commit_lanes(const reading_parts& parts,
    bool accept_pad,
    bool accept_guide) noexcept {
    if (accept_pad) {
        pad_state_ = parts.pad.value_or(pad_state_);
        pad_known_ = true;
    }
    if (accept_guide) {
        guide_pressed_ = parts.guide.value_or(guide_pressed_);
        guide_known_ = true;
    }
}

publication_outcome publication_source::publish_selected(const reading_parts& parts,
    bool accept_pad,
    bool accept_guide,
    bool accept_touch,
    bool is_seed,
    const system_input_seed_ticket system_input_ticket,
    accepted_capture& capture) {
    const auto& mappings = history_.projection();
    auto next_touch = touch_;
    if (accept_touch) {
        observe_remapped_touch(next_touch, parts, accept_pad);
    }
    const bool coherent_click = accept_pad && accept_touch && has_coherent_click(parts);
    const bool lost_chord_click = mappings.has_touch_chords() && touch_enabled_ &&
                                  (accept_pad || accept_touch) && !coherent_click;
    if (lost_chord_click && !next_touch.snapshot().awaiting_release) {
        static_cast<void>(next_touch.invalidate(input::touch_loss_reason::missing_click));
    }
    const bool capture_touch = accept_touch || lost_chord_click;
    if (!pad_known_ && !accept_pad) {
        commit_lanes(parts, false, accept_guide);
        touch_ = next_touch;
        if (lost_chord_click && discrete_input_tracker_ != nullptr) {
            discrete_input_tracker_->invalidate_touch(parts);
        }
        capture = {.pending = true,
            .pad = false,
            .guide = accept_guide,
            .touch = capture_touch,
            .seed = is_seed,
            .projected_pad = std::nullopt};
        return publication_outcome::partial_only;
    }

    const auto next_pad = accept_pad ? parts.pad.value_or(pad_state_) : pad_state_;
    const bool next_guide_known = guide_known_ || accept_guide;
    const bool next_guide_pressed =
        accept_guide ? parts.guide.value_or(guide_pressed_) : guide_pressed_;
    const auto resolved_touch = next_touch.snapshot();
    const input::physical_frame physical{
        .pad = merge_state(next_pad, next_guide_known, next_guide_pressed),
        .touch = resolved_touch.source,
        .touch_known =
            coherent_click && !resolved_touch.awaiting_release && !resolved_touch.epoch_exhausted,
    };
    const bool has_chords = !mappings.chords().empty();
    auto next_chords = chords_;
    if (has_chords && (accept_pad || capture_touch)) {
        input::resolve_chords(physical, mappings, next_chords);
    }
    const input_update update{
        .state = input::project(physical, mappings, next_chords),
        .source_timestamp_us = parts.source_timestamp_us,
        .observation_qpc = parts.observation_qpc,
    };
    const auto published = producer_.value_or(producer_binding{}).publish(update);
    if (!published.has_value()) {
        return map_publication_failure(published.error());
    }

    commit_lanes(parts, accept_pad, accept_guide);
    touch_ = next_touch;
    chords_ = next_chords;
    last_source_timestamp_us_ = parts.source_timestamp_us;
    last_observation_qpc_ = parts.observation_qpc;
    if (discrete_input_tracker_ != nullptr) {
        commit_system_input(parts,
            accept_pad,
            accept_touch,
            lost_chord_click,
            is_seed,
            system_input_ticket);
    }
    capture = {.pending = true,
        .pad = accept_pad,
        .guide = accept_guide,
        .touch = capture_touch,
        .seed = is_seed,
        .projected_pad = has_chords ? std::optional{update.state} : std::nullopt};
    return publication_outcome::published;
}

void publication_source::capture_accepted(const reading_parts& parts,
    bool accept_pad,
    bool accept_guide,
    bool accept_touch,
    bool is_seed,
    std::optional<gamepad_state> projected_pad) {
    auto accepted = parts;
    if (!accept_pad) {
        accepted.pad.reset();
    }
    if (!accept_guide) {
        accepted.guide.reset();
    }
    accepted.resolved_touch = accept_touch ? std::optional{touch_.snapshot()} : std::nullopt;
    if (accept_touch) {
        const auto reason = touch_.snapshot().reason;
        const bool incoherent =
            reason == input::touch_loss_reason::incoherent_reading ||
            (parts.touch.has_value() &&
                parts.touch->click_status == input::observation_status::observed &&
                (!accept_pad || parts.touch->source_timestamp != parts.source_timestamp_us));
        if (incoherent) {
            history_.record_fallback(input_fallback_reason::incoherent_reading);
        } else if (reason == input::touch_loss_reason::missing_click) {
            history_.record_fallback(input_fallback_reason::missing_click);
        } else if (reason == input::touch_loss_reason::invalid_coordinates ||
                   reason == input::touch_loss_reason::incomplete_contacts) {
            history_.record_fallback(input_fallback_reason::invalid_coordinates);
        } else if (reason == input::touch_loss_reason::unsupported_capability) {
            history_.record_fallback(input_fallback_reason::unsupported_capability);
        }
    }
    if (is_seed) {
        history_.on_seed(accepted, projected_pad);
    } else {
        history_.on_callback(accepted, projected_pad);
    }
}

publication_outcome publication_source::map_publication_failure(error failure) noexcept {
    if (failure == error::revision_exhausted) {
        return publication_outcome::revision_exhausted;
    }
    if (failure == error::not_connected) {
        close_locked();
        return publication_outcome::closed;
    }
    return publication_outcome::invalid;
}

void publication_source::close() {
    std::scoped_lock lock{mutex_};
    close_locked();
}

void publication_source::close_locked() {
    invalidate_pointer_locked();
    pointer_generation_ = 0U;
    if (discrete_input_tracker_ != nullptr) {
        discrete_input_tracker_->close();
    }
    closed_ = true;
    history_.close();
}

source_status publication_source::status() const {
    std::scoped_lock lock{mutex_};
    return source_status{
        .closed = closed_,
        .pad_known = pad_known_,
        .guide_known = guide_known_,
        .fault = fault_,
        .pad_epoch = pad_epoch_,
        .guide_epoch = guide_epoch_,
        .touch = touch_.snapshot(),
    };
}

} // namespace inputnext::gameinput_detail
