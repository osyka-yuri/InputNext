#include "publication_source.hpp"

#include "gameinput/core/discrete_input_tracker.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/gyro_tracker.hpp"
#include "input/pointer_intent.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
#include "input/sources.hpp"
#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"
#include "input/touch_resolver.hpp"
#include <inputnext/gamepad_state.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

namespace inputnext::gameinput_detail {
namespace {

constexpr std::array swipe_binding_kinds{
    input::system_binding_kind::swipe_left,
    input::system_binding_kind::swipe_right,
    input::system_binding_kind::swipe_up,
    input::system_binding_kind::swipe_down,
};
constexpr std::array system_swipe_sources{
    input::source::swipe_left,
    input::source::swipe_right,
    input::source::swipe_up,
    input::source::swipe_down,
};

static_assert(
    swipe_binding_kinds.size() == static_cast<std::size_t>(input::swipe_direction::count));
static_assert(system_swipe_sources.size() == swipe_binding_kinds.size());

[[nodiscard]] input::system_binding_kind system_gesture(const input::pointer_intent& intent,
    const input::program& mappings) noexcept {
    switch (intent.kind) {
    case input::pointer_intent_kind::mapped_gesture: {
        const auto bindings = mappings.system_bindings();
        if (intent.binding_id < bindings.size() &&
            bindings[intent.binding_id].kind == input::indexed_gesture_kind(intent.binding_id)) {
            return bindings[intent.binding_id].kind;
        }
        return input::system_binding_kind::none;
    }
    case input::pointer_intent_kind::swipe: {
        const auto index = static_cast<std::size_t>(intent.swipe);
        if (index < system_swipe_sources.size() &&
            mappings.system_binding_id(system_swipe_sources[index]).has_value()) {
            return swipe_binding_kinds[index];
        }
        return input::system_binding_kind::none;
    }
    case input::pointer_intent_kind::tap:
        return mappings.system_binding_id(input::source::tap).has_value()
                   ? input::system_binding_kind::tap
                   : input::system_binding_kind::none;
    case input::pointer_intent_kind::two_finger_tap:
        return mappings.system_binding_id(input::source::two_finger_tap).has_value()
                   ? input::system_binding_kind::two_finger_tap
                   : input::system_binding_kind::none;
    default:
        return input::system_binding_kind::none;
    }
}

void submit_drag(system_input::input_sink& sink,
    const std::uint64_t generation,
    const std::uint64_t connection,
    const input::pointer_intent& intent,
    const std::uint64_t observation_qpc) noexcept {
    if (intent.drag == input::pointer_drag_phase::none) {
        return;
    }
    const system_input::frame event{
        .kind = system_input::frame_kind::drag,
        .generation = generation,
        .connection = connection,
        .observation_qpc = intent.drag == input::pointer_drag_phase::begin ? observation_qpc : 0U,
        .tap_token = intent.tap_token,
        .drag = static_cast<system_input::drag_phase>(intent.drag),
    };
    sink.submit(event);
}

void submit_pointer_control(system_input::input_sink& sink,
    const std::uint64_t generation,
    const std::uint64_t connection,
    const input::pointer_intent& intent,
    const std::uint64_t observation_qpc) noexcept {
    system_input::frame event{
        .generation = generation,
        .connection = connection,
    };
    switch (intent.kind) {
    case input::pointer_intent_kind::none:
    case input::pointer_intent_kind::mapped_gesture:
    case input::pointer_intent_kind::swipe:
    case input::pointer_intent_kind::tap:
    case input::pointer_intent_kind::two_finger_tap:
        return;
    case input::pointer_intent_kind::ready:
        if (observation_qpc == 0U) {
            return;
        }
        event.kind = system_input::frame_kind::pointer_ready;
        event.observation_qpc = observation_qpc;
        break;
    case input::pointer_intent_kind::lost:
        event.kind = system_input::frame_kind::pointer_lost;
        break;
    case input::pointer_intent_kind::move:
        event.kind = system_input::frame_kind::move;
        event.dx = intent.dx;
        event.dy = intent.dy;
        event.tap_token = intent.drag == input::pointer_drag_phase::cancel ? 0U : intent.tap_token;
        break;
    case input::pointer_intent_kind::scroll:
        event.kind = system_input::frame_kind::scroll;
        event.scroll_steps = intent.scroll_steps;
        event.axis = intent.axis == input::pointer_scroll_axis::vertical
                         ? system_input::wheel_axis::vertical
                         : system_input::wheel_axis::horizontal;
        break;
    }
    if (system_input::is_motion(event)) {
        if (observation_qpc == 0U || intent.previous_observation_stamp == 0U) {
            return;
        }
        event.observation_qpc = std::min(observation_qpc, intent.previous_observation_stamp);
    }
    sink.submit(event);
}

} // namespace

void publication_source::set_system_input_connection(const std::uint64_t connection) noexcept {
    if (discrete_input_tracker_ == nullptr) {
        return;
    }
    std::scoped_lock lock{mutex_};
    if (!closed_) {
        system_connection_ = connection;
        discrete_input_tracker_->set_connection(connection);
    }
}

bool publication_source::has_discrete_input_tracker() const noexcept {
    return discrete_input_tracker_ != nullptr;
}

bool publication_source::has_pointer_tracker() const noexcept {
    return pointer_tracker_.has_value() || gyro_tracker_.has_value();
}

bool publication_source::gyro_aim_active(const std::uint64_t generation) const noexcept {
    std::scoped_lock lock{mutex_};
    return !closed_ && !callbacks_suspended_ && generation != 0U &&
           pointer_generation_ == generation && gyro_tracker_ && gyro_tracker_->ready();
}

bool publication_source::needs_pointer_clock(const std::uint64_t generation) const noexcept {
    std::scoped_lock lock{mutex_};
    return pointer_generation_ != generation || (gyro_tracker_ && gyro_tracker_->engaged()) ||
           (pointer_tracker_ && pointer_tracker_->awaiting_second_tap());
}

bool publication_source::service_pointer_clock(const pointer_clock_sample sample) noexcept {
    std::scoped_lock lock{mutex_};
    if (closed_ || !has_pointer_tracker() || sample.generation == 0U || sample.timestamp_us == 0U ||
        system_connection_ == 0U || discrete_input_tracker_->generation() != sample.generation) {
        return false;
    }
    if (pointer_generation_ != sample.generation) {
        if (pointer_tracker_) {
            pointer_tracker_->reset(sample.timestamp_us);
        }
        if (gyro_tracker_) {
            gyro_tracker_->reset(sample.timestamp_us);
        }
        pointer_generation_ = sample.generation;
    } else if (gyro_tracker_ && gyro_tracker_->sensor_overdue(sample.timestamp_us)) {
        // The clock was sampled outside the source lock. Recheck against the latest reading.
        publish_pointer_intent(gyro_tracker_->invalidate(sample.timestamp_us), 0U);
        if (pointer_tracker_) {
            static_cast<void>(pointer_tracker_->suppress_until(sample.timestamp_us));
        }
    } else if (pointer_tracker_ && !callbacks_suspended_) {
        publish_deferred_tap(pointer_tracker_->expire_tap(sample.timestamp_us));
    }
    return true;
}

std::uint64_t publication_source::system_input_generation() const noexcept {
    if (discrete_input_tracker_ == nullptr) {
        return 0U;
    }
    std::scoped_lock lock{mutex_};
    return discrete_input_tracker_->generation();
}

bool publication_source::begin_system_input_generation(
    const system_input_generation_seed seed) noexcept {
    if (discrete_input_tracker_ == nullptr) {
        return false;
    }
    std::scoped_lock lock{mutex_};
    if (closed_ || !discrete_input_tracker_->begin_generation(seed)) {
        return false;
    }
    if (pad_known_ && pad_source_timestamp_us_ > seed.cut && pad_observation_qpc_ != 0U) {
        const reading_parts accepted_pad{
            .pad = pad_state_,
            .source_timestamp_us = pad_source_timestamp_us_,
            .observation_qpc = pad_observation_qpc_,
            .touch = pad_touch_observation_,
        };
        const auto ticket = discrete_input_tracker_->before_seed();
        const bool accept_touch =
            touch_enabled_ && !callbacks_suspended_ && pad_touch_observation_accepted_;
        discrete_input_tracker_->seed(ticket, accepted_pad, true, accept_touch);
    }
    return true;
}

bool publication_source::system_input_baseline_established() const noexcept {
    if (discrete_input_tracker_ == nullptr) {
        return false;
    }
    std::scoped_lock lock{mutex_};
    return discrete_input_tracker_->baseline_established();
}

void publication_source::revoke_system_input_generation() noexcept {
    if (discrete_input_tracker_ == nullptr) {
        return;
    }
    std::scoped_lock lock{mutex_};
    discrete_input_tracker_->revoke_generation();
    pointer_generation_ = 0U;
    if (pointer_tracker_.has_value()) {
        pointer_tracker_->reset(0U);
    }
    if (gyro_tracker_.has_value()) {
        gyro_tracker_->reset(0U);
    }
}

system_input_seed_ticket publication_source::before_system_input_seed() const noexcept {
    if (discrete_input_tracker_ == nullptr) {
        return {};
    }
    std::scoped_lock lock{mutex_};
    return discrete_input_tracker_->before_seed();
}

void publication_source::seed_system_input(const system_input_seed_ticket ticket,
    const reading_parts& parts) noexcept {
    if (discrete_input_tracker_ == nullptr) {
        return;
    }
    std::scoped_lock lock{mutex_};
    if (closed_ || parts.observation_qpc == 0U || !parts.pad.has_value() ||
        !is_valid_gamepad_state(*parts.pad)) {
        return;
    }
    const bool touch_applicable =
        touch_enabled_ && !callbacks_suspended_ &&
        ((parts.touch.has_value() &&
             parts.touch->click_status != input::observation_status::not_applicable) ||
            parts.pad.has_value());
    discrete_input_tracker_->seed(ticket, parts, true, touch_applicable);
    publish_pointer_intent({}, 0U);
}

bool publication_source::observe_pointer_locked(const reading_parts& parts,
    const bool accept_pad,
    input::pointer_intent& intent) noexcept {
    if (callbacks_suspended_ || pointer_generation_ == 0U ||
        discrete_input_tracker_->generation() != pointer_generation_ ||
        !discrete_input_tracker_->baseline_established()) {
        return false;
    }
    if (const auto gyro_intent = observe_gyro_locked(parts, accept_pad)) {
        intent = *gyro_intent;
        return intent.observation_accepted;
    }
    return pointer_tracker_.has_value() &&
           observe_touch_pointer_locked(*pointer_tracker_, parts, intent);
}

std::optional<input::pointer_intent> publication_source::observe_gyro_locked(
    const reading_parts& parts,
    const bool accept_pad) noexcept {
    if (!gyro_tracker_.has_value()) {
        return std::nullopt;
    }
    const bool was_engaged = gyro_tracker_->engaged();
    input::pointer_intent intent{};
    if (parts.pad.has_value() || parts.gyro.has_value() || parts.gyro_failed) {
        intent = gyro_tracker_->observe(input::gyro_observation{
            .timestamp_us = parts.source_timestamp_us,
            .observation_qpc = parts.observation_qpc,
            .pad = accept_pad ? &pad_state_ : nullptr,
            .velocity = parts.gyro.has_value() ? &*parts.gyro : nullptr,
            .sensor_failed = parts.gyro_failed || (parts.pad.has_value() && !accept_pad),
        });
    } else if (gyro_tracker_->sensor_overdue(parts.source_timestamp_us)) {
        // A touch-only reading can establish fresh neutral before the next maintenance pass.
        publish_pointer_intent(gyro_tracker_->invalidate(parts.source_timestamp_us), 0U);
        return std::nullopt;
    }
    if (!was_engaged && !gyro_tracker_->engaged()) {
        return std::nullopt;
    }
    if (pointer_tracker_.has_value()) {
        // A delayed release must not reopen the touch stream before the last gyro sample.
        const auto touch = pointer_tracker_->suppress_until(parts.source_timestamp_us);
        if (touch.kind == input::pointer_intent_kind::lost) {
            publish_pointer_intent(touch, 0U);
        }
    }
    return intent;
}

void publication_source::invalidate_pointer_locked() noexcept {
    if (gyro_tracker_.has_value()) {
        publish_pointer_intent(gyro_tracker_->invalidate(), 0U);
    }
    if (pointer_tracker_.has_value()) {
        publish_pointer_intent(pointer_tracker_->invalidate(), 0U);
    }
}

bool publication_source::observe_touch_pointer_locked(input::pointer_tracker& tracker,
    const reading_parts& parts,
    input::pointer_intent& intent) const noexcept {
    const bool contacts_observed = parts.pointer_contacts.has_value();
    if (!contacts_observed &&
        (!parts.touch.has_value() ||
            parts.touch->click_status == input::observation_status::not_applicable ||
            parts.touch->click_status == input::observation_status::unchanged)) {
        return false;
    }
    if (parts.observation_qpc == 0U) {
        if (contacts_observed) {
            intent = tracker.invalidate();
        } else {
            intent = tracker.observe_click(parts.source_timestamp_us, std::nullopt);
        }
        return false;
    }
    std::optional<bool> click_pressed;
    if (parts.touch.has_value() &&
        parts.touch->click_status == input::observation_status::observed &&
        parts.touch->same_reading && parts.touch->source_timestamp == parts.source_timestamp_us &&
        (!contacts_observed ||
            parts.touch->source_timestamp == parts.pointer_contacts->source_timestamp)) {
        click_pressed = parts.touch->click_pressed;
    }
    if (!contacts_observed) {
        intent = tracker.observe_click(parts.source_timestamp_us, click_pressed);
        return intent.observation_accepted;
    }
    auto observation = *parts.pointer_contacts;
    observation.buttons = discrete_input_tracker_->gesture_modifiers(observation.source_timestamp);
    observation.click_pressed = click_pressed;
    observation.observation_stamp = parts.observation_qpc;
    intent = tracker.observe(observation);
    return intent.observation_accepted;
}

void publication_source::commit_system_input(const reading_parts& parts,
    bool accept_pad,
    bool accept_touch,
    bool lost_chord_click,
    bool is_seed,
    system_input_seed_ticket ticket) noexcept {
    if (accept_pad) {
        pad_source_timestamp_us_ = parts.source_timestamp_us;
        pad_observation_qpc_ = parts.observation_qpc;
    }
    if (accept_pad || accept_touch) {
        // A touch-only lane cannot establish the click state of the cached pad frame.
        pad_touch_observation_accepted_ =
            accept_pad && accept_touch && parts.touch.has_value() &&
            parts.touch->click_status == input::observation_status::observed &&
            parts.touch->source_timestamp == parts.source_timestamp_us;
        pad_touch_observation_ = pad_touch_observation_accepted_ ? parts.touch : std::nullopt;
    }
    if (lost_chord_click && !accept_pad) {
        discrete_input_tracker_->invalidate_touch(parts);
    } else if (is_seed) {
        discrete_input_tracker_->seed(ticket, parts, accept_pad, accept_touch, &chords_);
    } else {
        discrete_input_tracker_->observe(parts, accept_pad, accept_touch, chords_);
    }
}

void publication_source::publish_deferred_tap(const input::deferred_tap& tap) const noexcept {
    if (tap.kind == input::pointer_intent_kind::none || tap.observation_stamp == 0U ||
        system_input_sink_ == nullptr || pointer_generation_ == 0U || system_connection_ == 0U) {
        return;
    }
    const auto gesture =
        system_gesture({.kind = tap.kind, .binding_id = tap.binding_id}, history_.projection());
    if (gesture != input::system_binding_kind::none) {
        system_input_sink_->submit({.kind = system_input::frame_kind::observation,
            .generation = pointer_generation_,
            .connection = system_connection_,
            .observation_qpc = tap.observation_stamp,
            .tap_token = tap.tap_token,
            .held = system_input::held_update::unchanged,
            .gesture = gesture});
    }
}

void publication_source::publish_pointer_intent(const input::pointer_intent& intent,
    const std::uint64_t observation_qpc) noexcept {
    publish_deferred_tap(intent.earlier_tap);
    std::optional<system_input::frame> pending;
    if (discrete_input_tracker_ != nullptr) {
        pending = discrete_input_tracker_->take_pending_observation();
    }
    auto* const sink = system_input_sink_;
    if (sink == nullptr || pointer_generation_ == 0U || system_connection_ == 0U) {
        if (pending.has_value() && sink != nullptr) {
            sink->submit(*pending);
        }
        return;
    }
    const auto gesture = system_gesture(intent, history_.projection());
    if (gesture != input::system_binding_kind::none && observation_qpc != 0U) {
        system_input::frame event{
            .kind = system_input::frame_kind::observation,
            .generation = pointer_generation_,
            .connection = system_connection_,
            .observation_qpc = observation_qpc,
            .tap_token = gesture == input::system_binding_kind::tap ? intent.tap_token : 0U,
            .held = system_input::held_update::unchanged,
            .gesture = gesture,
        };
        if (intent.drag == input::pointer_drag_phase::none && pending.has_value() &&
            pending->kind == system_input::frame_kind::observation &&
            pending->generation == pointer_generation_ &&
            pending->connection == system_connection_ &&
            (pending->held == system_input::held_update::drop_touch ||
                pending->observation_qpc == observation_qpc)) {
            event.held = pending->held;
            event.active = pending->active;
            event.wheel_edges = pending->wheel_edges;
            if (pending->held == system_input::held_update::drop_touch) {
                // The gesture supplies the timestamped part of this release observation.
                event.observation_qpc = observation_qpc;
            }
            *pending = event;
        } else {
            if (pending.has_value()) {
                sink->submit(*pending);
            }
            submit_drag(*sink, pointer_generation_, system_connection_, intent, observation_qpc);
            sink->submit(event);
            return;
        }
    }
    if (pending.has_value()) {
        sink->submit(*pending);
    }
    submit_drag(*sink, pointer_generation_, system_connection_, intent, observation_qpc);
    submit_pointer_control(*sink, pointer_generation_, system_connection_, intent, observation_qpc);
}

} // namespace inputnext::gameinput_detail
