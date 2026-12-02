#include "pointer_tracker.hpp"

#include "touch_resolver.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

namespace inputnext::input {
namespace {

// Equal raw-count scale matches the spread measured on repeated X and Y calibration passes.
constexpr double pointer_units_per_sensor_unit{1.0};

// Recorded low-motion contacts ended within 61 counts. A complete prompted swipe
// displaced 626 counts on its main axis and 136 on the other.
constexpr double swipe_minimum_distance{80.0};
constexpr double swipe_axis_dominance{2.0};

// These bounds are in GameInput's microsecond timestamp domain and raw surface counts.
constexpr std::uint64_t tap_maximum_duration_us{180'000U};
constexpr double tap_maximum_excursion{32.0};
constexpr std::uint64_t second_contact_tap_join_us{32'000U};
constexpr double scroll_lock_distance{40.0};
constexpr double scroll_axis_dominance{2.0};
constexpr double scroll_counts_per_detent{240.0};
constexpr std::uint64_t drag_retouch_window_us{300'000U};
constexpr std::uint64_t drag_threshold_window_us{500'000U};
constexpr double drag_retouch_radius{80.0};

[[nodiscard]] std::optional<swipe_direction> classify_swipe(const double delta_x,
    const double delta_y) noexcept {
    const auto magnitude_x = std::abs(delta_x);
    const auto magnitude_y = std::abs(delta_y);
    if (magnitude_x >= swipe_minimum_distance &&
        magnitude_x >= swipe_axis_dominance * magnitude_y) {
        return delta_x < 0.0 ? swipe_direction::left : swipe_direction::right;
    }
    if (magnitude_y >= swipe_minimum_distance &&
        magnitude_y >= swipe_axis_dominance * magnitude_x) {
        return delta_y < 0.0 ? swipe_direction::up : swipe_direction::down;
    }
    return std::nullopt;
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
      options_(options) {
}

void pointer_tracker::reset(const std::uint64_t cut) noexcept {
    cut_ = cut;
    last_timestamp_ = cut;
    clear_contact();
    gesture_neutral_ready_ = false;
    phase_ = phase::awaiting_neutral;
}

pointer_intent pointer_tracker::invalidate() noexcept {
    return lose_pointer();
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
    scroll_ = {};
    drag_ = {};
}

bool pointer_tracker::gestures_enabled() const noexcept {
    return options_.tap_enabled || options_.two_finger_tap_enabled || options_.scroll_enabled ||
           options_.drag_enabled;
}

void pointer_tracker::cancel_gesture_eligibility(pointer_intent& intent) noexcept {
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
    if (pair && !options_.two_finger_tap_enabled && !options_.scroll_enabled) {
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
    if (drag_.stage == drag_stage::offered) {
        if (!pair && gesture_click_valid_ &&
            observation.source_timestamp - drag_.token <= drag_retouch_window_us &&
            distance(first.x, first.y, drag_.tap_x, drag_.tap_y) <= drag_retouch_radius) {
            drag_.stage = drag_stage::candidate;
        } else {
            drag_ = {};
        }
    }

    if (pair) {
        fingers_[1U] = finger_state{observation.contacts[1U]};
        tap_eligible_ = gesture_click_valid_ && options_.two_finger_tap_enabled;
        begin_scroll_pair();
    } else {
        // The first contact can start either kind of tap. Joining a second finger can only
        // narrow eligibility.
        tap_eligible_ =
            gesture_click_valid_ && (options_.tap_enabled || options_.two_finger_tap_enabled);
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
               (!single || options_.tap_enabled)) {
        intent.kind = single ? pointer_intent_kind::tap : pointer_intent_kind::two_finger_tap;
        if (single) {
            intent.tap_token = observation.source_timestamp;
            if (options_.drag_enabled) {
                offer = {.stage = drag_stage::offered,
                    .token = intent.tap_token,
                    .tap_x = first.last_x,
                    .tap_y = first.last_y};
            }
        }
    } else if (single && options_.swipe_directions.any()) {
        const auto direction =
            classify_swipe(first.last_x - first.start_x, first.last_y - first.start_y);
        if (direction.has_value() &&
            options_.swipe_directions[static_cast<std::size_t>(*direction)]) {
            intent.kind = pointer_intent_kind::swipe;
            intent.swipe = *direction;
        }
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
    const bool defer_cursor_for_tap = options_.tap_enabled && tap_in_time;
    if (drag_.stage == drag_stage::candidate &&
        observation.source_timestamp - drag_.token > drag_threshold_window_us) {
        drag_ = {};
    }
    const bool drag_candidate = drag_.stage == drag_stage::candidate;
    const auto excursion = tap_in_time || drag_candidate
                               ? distance(contact.x, contact.y, finger.start_x, finger.start_y)
                               : 0.0;
    tap_eligible_ = tap_in_time && excursion <= tap_maximum_excursion;

    const bool start_drag = drag_candidate && excursion > tap_maximum_excursion;
    if (start_drag) {
        drag_.stage = drag_stage::active;
        intent.drag = pointer_drag_phase::begin;
    } else if (drag_candidate || !options_.cursor_enabled) {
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
    if (!options_.two_finger_tap_enabled && !options_.scroll_enabled) {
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
    const auto join_delay = observation.source_timestamp - contact_start_timestamp_;
    tap_eligible_ =
        tap_eligible_ && options_.two_finger_tap_enabled &&
        join_delay <= second_contact_tap_join_us &&
        distance(first.start_x, first.start_y, first.last_x, first.last_y) <= tap_maximum_excursion;
    cancel_drag(intent);
    begin_scroll_pair();
    last_observation_stamp_ = observation.observation_stamp;
    return intent;
}

pointer_intent pointer_tracker::observe_pair_contact(
    const pointer_contacts_observation& observation,
    pointer_intent intent) noexcept {
    const auto contacts = std::span{observation.contacts}.first(observation.contact_count);
    std::size_t matched{};
    for (auto& finger : fingers_) {
        const auto contact = std::ranges::find(contacts, finger.id, &touch_contact::id);
        if (contact == contacts.end()) {
            finger.lifted = true;
            continue;
        }
        if (finger.lifted) {
            return lose_pointer(true);
        }

        ++matched;
        finger.last_x = contact->x;
        finger.last_y = contact->y;
        tap_eligible_ = tap_eligible_ &&
                        distance(finger.start_x, finger.start_y, finger.last_x, finger.last_y) <=
                            tap_maximum_excursion;
    }
    if (matched != contacts.size()) {
        return lose_pointer(true);
    }
    if (matched == 1U) {
        // Keep the episode for a staggered tap, and stop scrolling at the first lift.
        scroll_.eligible = false;
        return intent;
    }

    if (scroll_.eligible) {
        update_scroll(observation.observation_stamp, intent);
    }
    return intent;
}

void pointer_tracker::begin_scroll_pair() noexcept {
    scroll_ = {.eligible = options_.scroll_enabled && gesture_click_valid_};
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
