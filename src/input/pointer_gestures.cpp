#include "pointer_tracker.hpp"

#include "gestures/motion.hpp"
#include "gestures/types.hpp"
#include "pointer_intent.hpp"
#include "program.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace inputnext::input {
namespace {

// Readings decide the double tap by source time. Only idle clock service allows
// three nominal 4 ms maintenance periods for a callback already on its way.
// This leaves 38 ms of the 250 ms freshness budget before scheduling/transport costs.
constexpr std::uint64_t double_tap_window_us{200'000U};
constexpr std::uint64_t callback_grace_us{12'000U};

constexpr std::array cardinal_gestures{gesture_type::swipe_left,
    gesture_type::swipe_right,
    gesture_type::swipe_up,
    gesture_type::swipe_down};
static_assert(cardinal_gestures.size() == static_cast<std::size_t>(swipe_direction::count));

[[nodiscard]] const gesture_rule* enabled(const gesture_rule* rule) noexcept {
    return rule != nullptr && rule->effect.system_binding_id ? rule : nullptr;
}

void map_gesture(const gesture_rule& rule, pointer_intent& intent) noexcept {
    if (rule.effect.system_binding_id) {
        intent.kind = pointer_intent_kind::mapped_gesture;
        intent.binding_id = *rule.effect.system_binding_id;
    }
}

} // namespace

void pointer_tracker::select_gestures(const pointer_contacts_observation& observation) noexcept {
    if (options_.gestures.empty()) {
        return;
    }
    const auto& first = observation.contacts[0U];
    const auto& last = observation.contacts[observation.contact_count - 1U];
    // The midpoint avoids input-order dependence when two contacts arrive together.
    routes_.select(options_.gestures,
        {.x = (first.x + last.x) * 0.5 / observation.surface_width,
            .y = (first.y + last.y) * 0.5 / observation.surface_height},
        observation.buttons);
    tap_rule_ = routes_.find(gesture_type::tap);
    pair_tap_rule_ = routes_.find(gesture_type::tap, 2U);
    double_rule_ = enabled(routes_.find(gesture_type::double_tap));
    hold_rule_ = enabled(routes_.find(gesture_type::long_press));
    suppress_cursor_ = options_.swipes.exclusive && routes_.single_motion();
    if (options_.swipes.exclusive && !suppress_cursor_) {
        for (std::size_t index{}; index < cardinal_gestures.size(); ++index) {
            if (options_.swipe_directions[index] &&
                routes_.find(cardinal_gestures[index]) == nullptr) {
                suppress_cursor_ = true;
                break;
            }
        }
    }
}

bool pointer_tracker::single_tap_enabled() const noexcept {
    return double_rule_ != nullptr ||
           (tap_rule_ != nullptr ? enabled(tap_rule_) != nullptr : options_.tap_enabled);
}

bool pointer_tracker::pair_tap_enabled() const noexcept {
    return pair_tap_rule_ != nullptr ? enabled(pair_tap_rule_) != nullptr
                                     : options_.two_finger_tap_enabled;
}

bool pointer_tracker::accepts_pair() const noexcept {
    return pair_tap_enabled() || options_.scroll_enabled || routes_.pair_motion();
}

void pointer_tracker::prepare_pair() noexcept {
    if (gesture_click_valid_ && routes_.pair_motion()) {
        pair_motion_.begin(fingers_[0U].position(), fingers_[1U].position());
        last_pair_timestamp_ = last_timestamp_;
    }
    begin_scroll_pair();
}

bool pointer_tracker::awaiting_second_tap() const noexcept {
    return pending_tap_.double_tap != nullptr && !pending_tap_.settled;
}

deferred_tap pointer_tracker::expire_tap(const std::uint64_t timestamp) noexcept {
    if (!awaiting_second_tap() || timestamp <= pending_tap_.lift ||
        timestamp - pending_tap_.lift <= double_tap_window_us + callback_grace_us) {
        return {};
    }
    pending_tap_.settled = true;
    return std::exchange(pending_tap_.single, {});
}

deferred_tap pointer_tracker::advance_tap_on_reading(const std::uint64_t timestamp) noexcept {
    if (pending_tap_.double_tap == nullptr || timestamp <= pending_tap_.lift ||
        timestamp - pending_tap_.lift <= double_tap_window_us) {
        return {};
    }
    return std::exchange(pending_tap_, {}).single;
}

void pointer_tracker::complete_tap(const pointer_contacts_observation& observation,
    pointer_intent& intent) noexcept {
    if (finger_count_ == 2U) {
        if (pair_tap_rule_ != nullptr) {
            map_gesture(*pair_tap_rule_, intent);
        } else {
            intent.kind = pointer_intent_kind::two_finger_tap;
        }
        return;
    }
    if (pending_tap_.double_tap != nullptr) {
        if (!pending_tap_.settled) {
            map_gesture(*pending_tap_.double_tap, intent);
        }
        pending_tap_ = {};
        return;
    }
    if (tap_rule_ != nullptr) {
        map_gesture(*tap_rule_, intent);
    } else if (options_.tap_enabled) {
        intent.kind = pointer_intent_kind::tap;
        intent.tap_token = observation.source_timestamp;
    }
    if (double_rule_ != nullptr) {
        const auto& first = fingers_[0U];
        pending_tap_ = {.double_tap = double_rule_,
            .lift = observation.source_timestamp,
            .position = {.x = first.start_x, .y = first.start_y},
            .single = {.kind = intent.kind,
                .binding_id = intent.binding_id,
                .tap_token = intent.tap_token,
                .observation_stamp = observation.observation_stamp}};
        intent.kind = pointer_intent_kind::none;
        intent.tap_token = 0U;
        intent.binding_id = 0U;
    }
}

void pointer_tracker::complete_motion(const std::uint64_t duration,
    pointer_intent& intent) const noexcept {
    const auto& settings = options_.swipes;
    if (settings.maximum_duration_ms != 0U && duration > settings.maximum_duration_ms * 1000ULL) {
        return;
    }
    const auto minimum = static_cast<double>(settings.minimum_distance);
    if (finger_count_ == 2U) {
        if (gesture_click_valid_ && routes_.pair_motion()) {
            const auto options = routes_.pair_options();
            const auto sectors =
                options.swipe
                    ? routes_.sectors_for(pair_motion_.midpoint_delta(), 2U, settings.long_distance)
                    : swipe_sectors::legacy;
            const auto result = pair_motion_.finish(minimum, options, sectors);
            if (const auto* rule =
                    routes_.find(result.gesture, 2U, result.distance >= settings.long_distance)) {
                map_gesture(*rule, intent);
            }
        }
        return;
    }

    if (routes_.tracks_path()) {
        const auto path = path_.finish(minimum);
        // A masked shape cannot consume an independently mapped swipe.
        if (const auto* rule = enabled(routes_.find(path.gesture, 1U, false, path.then))) {
            map_gesture(*rule, intent);
            return;
        }
    }
    if (!routes_.single_motion() && options_.swipe_directions.none()) {
        return;
    }
    const auto& first = fingers_[0U];
    const gesture_point delta{.x = first.last_x - first.start_x, .y = first.last_y - first.start_y};
    const auto sectors = routes_.sectors_for(delta, 1U, settings.long_distance);
    const auto result = classify_swipe(delta, minimum, sectors);
    if (const auto* rule =
            routes_.find(result.gesture, 1U, result.distance >= settings.long_distance)) {
        map_gesture(*rule, intent);
        return;
    }
    // The four original swipe slots retain their binding kinds and axis thresholds.
    for (std::size_t index{}; index < cardinal_gestures.size(); ++index) {
        if (result.gesture == cardinal_gestures[index] && options_.swipe_directions[index]) {
            intent.kind = pointer_intent_kind::swipe;
            intent.swipe = static_cast<swipe_direction>(index);
            return;
        }
    }
}

} // namespace inputnext::input
