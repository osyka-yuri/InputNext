#include "pointer_tracker.hpp"

#include "gestures/motion.hpp"
#include "gestures/rotation_gap.hpp"
#include "pointer_intent.hpp"
#include "program.hpp"
#include "touch_resolver.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace inputnext::input {
namespace {

// Equal raw-count scale matches the spread measured on repeated X and Y calibration passes.
constexpr double pointer_units_per_sensor_unit{1.0};

// These bounds are in GameInput's microsecond timestamp domain and raw surface counts.
constexpr std::uint64_t tap_maximum_duration_us{180'000U};
constexpr std::uint64_t long_press_duration_us{500'000U};
constexpr double tap_maximum_excursion{32.0};
constexpr std::uint64_t second_contact_tap_join_us{32'000U};
constexpr double scroll_lock_distance{40.0};
constexpr double scroll_axis_dominance{2.0};
constexpr double scroll_counts_per_detent{240.0};
constexpr std::uint64_t drag_retouch_window_us{300'000U};
constexpr std::uint64_t drag_threshold_window_us{500'000U};
constexpr double drag_retouch_radius{80.0};
constexpr double double_tap_radius{80.0};

[[nodiscard]] bool observes_click(const pointer_tracking_options& options) noexcept {
    return options.tap_enabled || options.two_finger_tap_enabled || options.scroll_enabled ||
           options.drag_enabled ||
           std::ranges::any_of(options.gestures, [](const gesture_rule& rule) {
               return rule.effect.system_binding_id && rule.selector.requires_click();
           });
}

[[nodiscard]] double distance(const double first_x,
    const double first_y,
    const double second_x,
    const double second_y) noexcept {
    return std::hypot(first_x - second_x, first_y - second_y);
}

struct relative_motion final {
    double delta_x{};
    double delta_y{};
    std::uint64_t previous_stamp{};
};

struct finger_offset final {
    double x{};
    double y{};
};

[[nodiscard]] bool make_relative_move(const relative_motion& motion,
    double& residual_x,
    double& residual_y,
    pointer_intent& intent) noexcept {
    const double scaled_x = (motion.delta_x * pointer_units_per_sensor_unit) + residual_x;
    const double scaled_y = (motion.delta_y * pointer_units_per_sensor_unit) + residual_y;
    if (!std::isfinite(scaled_x) || !std::isfinite(scaled_y) ||
        scaled_x > static_cast<double>(std::numeric_limits<std::int32_t>::max()) ||
        scaled_x < static_cast<double>(std::numeric_limits<std::int32_t>::min()) ||
        scaled_y > static_cast<double>(std::numeric_limits<std::int32_t>::max()) ||
        scaled_y < static_cast<double>(std::numeric_limits<std::int32_t>::min())) {
        return false;
    }

    const auto movement_x = static_cast<std::int32_t>(std::trunc(scaled_x));
    const auto movement_y = static_cast<std::int32_t>(std::trunc(scaled_y));
    residual_x = scaled_x - static_cast<double>(movement_x);
    residual_y = scaled_y - static_cast<double>(movement_y);
    if (movement_x == 0 && movement_y == 0) {
        return true;
    }

    intent.kind = pointer_intent_kind::move;
    intent.dx = movement_x;
    intent.dy = movement_y;
    intent.previous_observation_stamp = motion.previous_stamp;
    return true;
}

[[nodiscard]] bool same_direction(const double first_delta, const double second_delta) noexcept {
    return (first_delta > 0.0 && second_delta > 0.0) || (first_delta < 0.0 && second_delta < 0.0);
}

[[nodiscard]] bool opposing_axis_motion(const double first, const double second) noexcept {
    return std::abs(first) > tap_maximum_excursion && std::abs(second) > tap_maximum_excursion &&
           !same_direction(first, second);
}

[[nodiscard]] bool opposing_purposeful_motion(const finger_offset first,
    const finger_offset second) noexcept {
    const auto horizontal_activity = std::abs(first.x) + std::abs(second.x);
    const auto vertical_activity = std::abs(first.y) + std::abs(second.y);
    return vertical_activity >= horizontal_activity ? opposing_axis_motion(first.y, second.y)
                                                    : opposing_axis_motion(first.x, second.x);
}

} // namespace

pointer_tracker::pointer_tracker(const pointer_surface_size surface_size,
    const pointer_tracking_options options) noexcept
    : surface_width_(surface_size.width),
      surface_height_(surface_size.height),
      options_(options),
      observes_click_(observes_click(options)),
      suppress_cursor_(options.swipes.exclusive && options.swipe_directions.any()) {
}

void pointer_tracker::reset(const std::uint64_t cut) noexcept {
    cut_ = cut;
    last_timestamp_ = cut;
    pending_tap_ = {};
    clear_contact();
    gesture_neutral_ready_ = false;
    phase_ = phase::awaiting_neutral;
}

pointer_intent pointer_tracker::invalidate() noexcept {
    return lose_pointer();
}

pointer_intent pointer_tracker::suppress_until(const std::uint64_t timestamp) noexcept {
    cut_ = std::max({cut_, last_timestamp_, timestamp});
    return phase_ == phase::awaiting_neutral ? pointer_intent{} : lose_pointer();
}

pointer_intent pointer_tracker::observe(const pointer_contacts_observation& observation) noexcept {
    if (observation.source_timestamp <= cut_ || observation.source_timestamp == last_timestamp_) {
        return {};
    }
    if (observation.source_timestamp < last_timestamp_) {
        return lose_pointer();
    }
    last_timestamp_ = observation.source_timestamp;

    if (!valid(observation)) {
        return lose_pointer();
    }

    pointer_intent intent{.observation_accepted = true};
    const bool click_released = !observation.click_pressed.value_or(true);
    if (!click_released && gestures_enabled()) {
        cancel_gesture_eligibility(intent);
    }
    intent.earlier_tap = advance_tap_on_reading(observation.source_timestamp);

    if (phase_ == phase::awaiting_neutral) {
        if (observation.contact_count == 0U) {
            phase_ = phase::ready;
            gesture_neutral_ready_ = click_released;
            intent.kind = pointer_intent_kind::ready;
        }
        return intent;
    }
    if (observation.contact_count == 0U) {
        return finish_contact_episode(observation, click_released, intent);
    }
    if (phase_ == phase::ready) {
        return start_contacts(observation, click_released, intent);
    }
    if (finger_count_ == 2U) {
        return observe_pair_contact(observation, intent);
    }
    if (observation.contact_count == 2U) {
        return join_second_contact(observation, intent);
    }
    return observe_single_contact(observation, intent);
}

pointer_intent pointer_tracker::observe_click(const std::uint64_t timestamp,
    const std::optional<bool> pressed) noexcept {
    if (!gestures_enabled() || timestamp <= cut_ || timestamp == last_timestamp_) {
        return {};
    }
    pointer_intent intent{};
    if (timestamp < last_timestamp_ || pressed.value_or(true)) {
        cancel_gesture_eligibility(intent);
    }
    last_timestamp_ = std::max(last_timestamp_, timestamp);
    return intent;
}

bool pointer_tracker::valid(const pointer_contacts_observation& observation) const noexcept {
    if (observation.status != observation_status::observed || !observation.complete ||
        observation.surface_width != static_cast<double>(surface_width_) ||
        observation.surface_height != static_cast<double>(surface_height_) ||
        observation.contact_count > observation.contacts.size()) {
        return false;
    }
    for (std::size_t index = 0U; index < observation.contact_count; ++index) {
        const auto& contact = observation.contacts[index];
        if (!contact.active || !std::isfinite(contact.x) || !std::isfinite(contact.y) ||
            contact.x < 0.0 || contact.y < 0.0 || contact.x >= observation.surface_width ||
            contact.y >= observation.surface_height) {
            return false;
        }
        for (std::size_t earlier = 0U; earlier < index; ++earlier) {
            if (observation.contacts[earlier].id == contact.id) {
                return false;
            }
        }
    }
    return true;
}

pointer_intent pointer_tracker::lose_pointer(const bool accepted) noexcept {
    const bool registered = phase_ != phase::awaiting_neutral;
    pending_tap_ = {};
    clear_contact();
    gesture_neutral_ready_ = false;
    phase_ = phase::awaiting_neutral;
    return {.kind = registered ? pointer_intent_kind::lost : pointer_intent_kind::none,
        .observation_accepted = accepted};
}

void pointer_tracker::clear_contact() noexcept {
    last_observation_stamp_ = 0U;
    residual_x_ = 0.0;
    residual_y_ = 0.0;
    fingers_ = {};
    finger_count_ = 0U;
    contact_start_timestamp_ = 0U;
    gesture_click_valid_ = false;
    tap_eligible_ = false;
    hold_eligible_ = false;
    scroll_ = {};
    drag_ = {};
}

bool pointer_tracker::gestures_enabled() const noexcept {
    return observes_click_;
}

void pointer_tracker::cancel_gesture_eligibility(pointer_intent& intent) noexcept {
    pending_tap_ = {};
    hold_eligible_ = false;
    gesture_neutral_ready_ = false;
    gesture_click_valid_ = false;
    tap_eligible_ = false;
    scroll_.eligible = false;
    cancel_drag(intent);
}

void pointer_tracker::cancel_drag(pointer_intent& intent) noexcept {
    if (drag_.stage == drag_stage::active) {
        intent.drag = pointer_drag_phase::cancel;
        intent.tap_token = drag_.token;
    }
    drag_ = {};
}

pointer_intent pointer_tracker::start_contacts(const pointer_contacts_observation& observation,
    const bool click_released,
    pointer_intent intent) noexcept {
    const bool pair = observation.contact_count == 2U;
    select_gestures(observation);
    if (pair && !accepts_pair()) {
        return lose_pointer(true);
    }

    gesture_click_valid_ = gesture_neutral_ready_ && click_released;
    gesture_neutral_ready_ = false;
    contact_start_timestamp_ = observation.source_timestamp;
    last_observation_stamp_ = observation.observation_stamp;
    phase_ = phase::tracking;

    const auto& first = observation.contacts[0U];
    fingers_[0U] = finger_state{first};
    finger_count_ = observation.contact_count;
    if (pending_tap_.double_tap != nullptr &&
        (pair || pending_tap_.double_tap != double_rule_ ||
            distance(first.x, first.y, pending_tap_.position.x, pending_tap_.position.y) >
                double_tap_radius)) {
        intent.earlier_tap = std::exchange(pending_tap_, {}).single;
    }
    if (drag_.stage == drag_stage::offered) {
        if (!pair && gesture_click_valid_ && tap_rule_ == nullptr && !suppress_cursor_ &&
            observation.source_timestamp - drag_.token <= drag_retouch_window_us &&
            distance(first.x, first.y, drag_.tap_x, drag_.tap_y) <= drag_retouch_radius) {
            drag_.stage = drag_stage::candidate;
        } else {
            drag_ = {};
        }
    }

    if (pair) {
        fingers_[1U] = finger_state{observation.contacts[1U]};
        tap_eligible_ = gesture_click_valid_ && pair_tap_enabled();
        prepare_pair();
    } else {
        // The first contact can start either kind of tap. Joining a second finger can only
        // narrow eligibility.
        tap_eligible_ = gesture_click_valid_ && (single_tap_enabled() || pair_tap_enabled());
        hold_eligible_ = gesture_click_valid_ && hold_rule_ != nullptr;
        if (routes_.tracks_path()) {
            path_.begin({.x = first.x, .y = first.y});
        }
    }
    return intent;
}

pointer_intent pointer_tracker::finish_contact_episode(
    const pointer_contacts_observation& observation,
    const bool click_released,
    pointer_intent intent) noexcept {
    gesture_neutral_ready_ = click_released;
    if (phase_ == phase::ready) {
        if (drag_.stage == drag_stage::offered &&
            observation.source_timestamp - drag_.token > drag_threshold_window_us) {
            drag_ = {};
        }
        return intent;
    }

    const auto& first = fingers_[0U];
    const bool single = finger_count_ == 1U;
    const auto duration = observation.source_timestamp - contact_start_timestamp_;
    tap_drag offer{};
    if (drag_.stage == drag_stage::active) {
        intent.drag = pointer_drag_phase::end;
        intent.tap_token = drag_.token;
    } else if (tap_eligible_ && duration <= tap_maximum_duration_us &&
               (!single || single_tap_enabled())) {
        complete_tap(observation, intent);
        if (intent.kind == pointer_intent_kind::tap && options_.drag_enabled && !suppress_cursor_) {
            offer = {.stage = drag_stage::offered,
                .token = intent.tap_token,
                .tap_x = first.last_x,
                .tap_y = first.last_y};
        }
    } else if (single && hold_eligible_ && duration >= long_press_duration_us &&
               hold_rule_->effect.system_binding_id) {
        intent.kind = pointer_intent_kind::mapped_gesture;
        intent.binding_id = *hold_rule_->effect.system_binding_id;
    } else {
        if (awaiting_second_tap()) {
            intent.earlier_tap = std::exchange(pending_tap_, {}).single;
        }
        complete_motion(duration, intent);
    }
    clear_contact();
    drag_ = offer;
    phase_ = phase::ready;
    return intent;
}

pointer_intent pointer_tracker::observe_single_contact(
    const pointer_contacts_observation& observation,
    pointer_intent intent) noexcept {
    const auto& contact = observation.contacts[0U];
    auto& finger = fingers_[0U];
    if (contact.id != finger.id) {
        return lose_pointer(true);
    }

    const auto previous_x = std::exchange(finger.last_x, contact.x);
    const auto previous_y = std::exchange(finger.last_y, contact.y);
    const auto previous_stamp =
        std::exchange(last_observation_stamp_, observation.observation_stamp);

    const auto elapsed = observation.source_timestamp - contact_start_timestamp_;
    const bool tap_in_time = tap_eligible_ && elapsed <= tap_maximum_duration_us;
    const bool defer_cursor_for_tap = (single_tap_enabled() && tap_in_time) || hold_eligible_;
    if (routes_.tracks_path()) {
        path_.update({.x = contact.x, .y = contact.y});
    }
    if (drag_.stage == drag_stage::candidate &&
        observation.source_timestamp - drag_.token > drag_threshold_window_us) {
        drag_ = {};
    }
    const bool drag_candidate = drag_.stage == drag_stage::candidate;
    const auto excursion = tap_in_time || drag_candidate || hold_eligible_
                               ? distance(contact.x, contact.y, finger.start_x, finger.start_y)
                               : 0.0;
    tap_eligible_ = tap_in_time && excursion <= tap_maximum_excursion;
    hold_eligible_ = hold_eligible_ && excursion <= tap_maximum_excursion;
    if (!tap_eligible_ && awaiting_second_tap()) {
        intent.earlier_tap = std::exchange(pending_tap_, {}).single;
    }

    const bool start_drag = drag_candidate && excursion > tap_maximum_excursion;
    if (start_drag) {
        drag_.stage = drag_stage::active;
        intent.drag = pointer_drag_phase::begin;
    } else if (drag_candidate || !options_.cursor_enabled || suppress_cursor_) {
        return intent;
    }
    if (drag_.stage == drag_stage::active) {
        intent.tap_token = drag_.token;
    }

    double delta_x = contact.x - previous_x;
    double delta_y = contact.y - previous_y;
    if (start_drag || defer_cursor_for_tap) {
        if (excursion <= tap_maximum_excursion) {
            return intent;
        }
        const auto ratio = tap_maximum_excursion / excursion;
        delta_x = contact.x - (finger.start_x + ((contact.x - finger.start_x) * ratio));
        delta_y = contact.y - (finger.start_y + ((contact.y - finger.start_y) * ratio));
        residual_x_ = 0.0;
        residual_y_ = 0.0;
    }

    if (!make_relative_move(
            {.delta_x = delta_x, .delta_y = delta_y, .previous_stamp = previous_stamp},
            residual_x_,
            residual_y_,
            intent)) {
        return lose_pointer(gestures_enabled());
    }
    return intent;
}

pointer_intent pointer_tracker::join_second_contact(const pointer_contacts_observation& observation,
    pointer_intent intent) noexcept {
    if (!accepts_pair()) {
        return lose_pointer(true);
    }

    auto& first = fingers_[0U];
    const std::size_t first_index = observation.contacts[0U].id == first.id ? 0U : 1U;
    const auto& continuing = observation.contacts[first_index];
    if (continuing.id != first.id) {
        return lose_pointer(true);
    }

    first.last_x = continuing.x;
    first.last_y = continuing.y;
    fingers_[1U] = finger_state{observation.contacts[1U - first_index]};
    finger_count_ = 2U;
    if (awaiting_second_tap()) {
        intent.earlier_tap = std::exchange(pending_tap_, {}).single;
    }
    const auto join_delay = observation.source_timestamp - contact_start_timestamp_;
    tap_eligible_ =
        tap_eligible_ && pair_tap_enabled() && join_delay <= second_contact_tap_join_us &&
        distance(first.start_x, first.start_y, first.last_x, first.last_y) <= tap_maximum_excursion;
    cancel_drag(intent);
    prepare_pair();
    last_observation_stamp_ = observation.observation_stamp;
    return intent;
}

void pointer_tracker::update_finger(finger_state& finger, const touch_contact& contact) noexcept {
    finger.last_x = contact.x;
    finger.last_y = contact.y;
    tap_eligible_ =
        tap_eligible_ && distance(finger.start_x, finger.start_y, finger.last_x, finger.last_y) <=
                             tap_maximum_excursion;
}

bool pointer_tracker::can_recover_rotation() const noexcept {
    const auto options = routes_.pair_options();
    return gesture_click_valid_ && (options.rotate_cw || options.rotate_ccw) &&
           !pair_motion_.rejoined() &&
           last_timestamp_ - last_pair_timestamp_ <= rotation_gap::maximum_duration_us;
}

bool pointer_tracker::observe_remaining(const touch_contact& contact) noexcept {
    const std::size_t index = contact.id == fingers_[0U].id ? 0U : 1U;
    auto& anchor = fingers_[index];
    auto& missing = fingers_[1U - index];
    if (anchor.id != contact.id || anchor.lifted) {
        return false;
    }

    // A staggered lift may still complete the original gesture. Keep its
    // paired geometry frozen until a replacement has actually been verified.
    if (can_recover_rotation()) {
        if (!missing.lifted) {
            rotation_gap_.begin(anchor.position(), missing.position());
        }
        rotation_gap_.observe({.x = contact.x, .y = contact.y});
    }
    missing.lifted = true;
    scroll_.eligible = false;
    update_finger(anchor, contact);
    return true;
}

bool pointer_tracker::restore_rotation(const pointer_contacts_observation& observation) noexcept {
    if (!can_recover_rotation()) {
        return false;
    }
    const std::size_t index = fingers_[0U].lifted ? 1U : 0U;
    const auto& anchor = fingers_[index];
    auto& missing = fingers_[1U - index];
    const std::size_t slot = observation.contacts[0U].id == anchor.id ? 0U : 1U;
    const auto& continuing = observation.contacts[slot];
    const auto& replacement = observation.contacts[1U - slot];
    if (continuing.id != anchor.id || replacement.id == missing.id ||
        !rotation_gap_.matches({.x = continuing.x, .y = continuing.y},
            {.x = replacement.x, .y = replacement.y},
            {.x = observation.surface_width, .y = observation.surface_height})) {
        return false;
    }
    missing.id = replacement.id;
    missing.lifted = false;
    tap_eligible_ = false;
    return true;
}

pointer_intent pointer_tracker::observe_pair_contact(
    const pointer_contacts_observation& observation,
    pointer_intent intent) noexcept {
    if (observation.contact_count == 1U) {
        return observe_remaining(observation.contacts[0U]) ? intent : lose_pointer(true);
    }

    const bool rejoining = fingers_[0U].lifted || fingers_[1U].lifted;
    if (rejoining && !restore_rotation(observation)) {
        return lose_pointer(true);
    }

    // Preserve logical order across native slot swaps and a verified return.
    const std::size_t first = observation.contacts[0U].id == fingers_[0U].id ? 0U : 1U;
    const auto& first_contact = observation.contacts[first];
    const auto& second_contact = observation.contacts[1U - first];
    if (first_contact.id != fingers_[0U].id || second_contact.id != fingers_[1U].id) {
        return lose_pointer(true);
    }
    update_finger(fingers_[0U], first_contact);
    update_finger(fingers_[1U], second_contact);
    if (scroll_.eligible) {
        update_scroll(observation.observation_stamp, intent);
    } else if (gesture_click_valid_ && routes_.pair_motion()) {
        using sample = gesture_pair_motion::sample;
        pair_motion_.update(fingers_[0U].position(),
            fingers_[1U].position(),
            rejoining ? sample::rejoined : sample::continuous);
        last_pair_timestamp_ = observation.source_timestamp;
    }
    return intent;
}

void pointer_tracker::begin_scroll_pair() noexcept {
    scroll_ = {
        .eligible = options_.scroll_enabled && !routes_.pair_motion() && gesture_click_valid_};
    reanchor_scroll_pair();
}

void pointer_tracker::reanchor_scroll_pair() noexcept {
    for (auto& finger : fingers_) {
        finger.scroll_start_x = finger.last_x;
        finger.scroll_start_y = finger.last_y;
    }
}

void pointer_tracker::update_scroll(const std::uint64_t observation_stamp,
    pointer_intent& intent) noexcept {
    if (scroll_.axis == pointer_scroll_axis::none) {
        consider_scroll_lock();
    } else {
        const bool vertical = scroll_.axis == pointer_scroll_axis::vertical;
        const auto axis_offset = [vertical](const finger_state& finger) {
            return vertical ? finger.last_y - finger.scroll_start_y
                            : finger.last_x - finger.scroll_start_x;
        };
        const auto first_offset = axis_offset(fingers_[0U]);
        const auto second_offset = axis_offset(fingers_[1U]);
        if (!same_direction(first_offset, second_offset)) {
            scroll_.eligible = !opposing_axis_motion(first_offset, second_offset);
            if (first_offset == 0.0 && second_offset == 0.0) {
                last_observation_stamp_ = observation_stamp;
            }
            return;
        }
        // Credit the net displacement only when both fingers move in the same direction.
        scroll_.remainder += (first_offset + second_offset) * 0.5;
        reanchor_scroll_pair();
    }

    const auto previous_stamp = std::exchange(last_observation_stamp_, observation_stamp);
    if (scroll_.axis == pointer_scroll_axis::none) {
        return;
    }

    const auto whole_steps =
        static_cast<std::int32_t>(std::trunc(scroll_.remainder / scroll_counts_per_detent));
    if (whole_steps == 0) {
        return;
    }

    scroll_.remainder -= static_cast<double>(whole_steps) * scroll_counts_per_detent;
    intent.kind = pointer_intent_kind::scroll;
    intent.scroll_steps = static_cast<std::int16_t>(
        scroll_.axis == pointer_scroll_axis::vertical ? whole_steps : -whole_steps);
    intent.axis = scroll_.axis;
    intent.previous_observation_stamp = previous_stamp;
}

void pointer_tracker::consider_scroll_lock() noexcept {
    const auto& first = fingers_[0U];
    const auto& second = fingers_[1U];
    const finger_offset first_offset{
        .x = first.last_x - first.scroll_start_x,
        .y = first.last_y - first.scroll_start_y,
    };
    const finger_offset second_offset{
        .x = second.last_x - second.scroll_start_x,
        .y = second.last_y - second.scroll_start_y,
    };
    if (opposing_purposeful_motion(first_offset, second_offset)) {
        scroll_.eligible = false;
        return;
    }

    const auto center_x = (first.last_x + second.last_x) * 0.5;
    const auto center_y = (first.last_y + second.last_y) * 0.5;
    const auto total_x = center_x - ((first.scroll_start_x + second.scroll_start_x) * 0.5);
    const auto total_y = center_y - ((first.scroll_start_y + second.scroll_start_y) * 0.5);
    const auto magnitude_x = std::abs(total_x);
    const auto magnitude_y = std::abs(total_y);
    if (magnitude_y >= scroll_lock_distance && magnitude_y >= scroll_axis_dominance * magnitude_x &&
        same_direction(first_offset.y, second_offset.y)) {
        scroll_.axis = pointer_scroll_axis::vertical;
        scroll_.remainder = std::copysign(magnitude_y - scroll_lock_distance, total_y);
        reanchor_scroll_pair();
    } else if (magnitude_x >= scroll_lock_distance &&
               magnitude_x >= scroll_axis_dominance * magnitude_y &&
               same_direction(first_offset.x, second_offset.x)) {
        scroll_.axis = pointer_scroll_axis::horizontal;
        scroll_.remainder = std::copysign(magnitude_x - scroll_lock_distance, total_x);
        reanchor_scroll_pair();
    }
}

} // namespace inputnext::input
