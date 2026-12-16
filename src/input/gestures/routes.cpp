#include "routes.hpp"

#include "geometry.hpp"
#include "input/program.hpp"
#include "motion.hpp"
#include "types.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <span>

namespace inputnext::input {
namespace {

[[nodiscard]] bool precedes(const gesture_selector& candidate,
    const gesture_selector& current) noexcept {
    const auto candidate_count = std::popcount(candidate.modifiers);
    const auto current_count = std::popcount(current.modifiers);
    if (candidate_count != current_count) {
        return candidate_count > current_count;
    }
    if (candidate.long_swipe != current.long_swipe) {
        return candidate.long_swipe;
    }
    return current.zone != candidate.zone && current.zone.encloses(candidate.zone);
}

} // namespace

void gesture_routes::select(const std::span<const gesture_rule> rules,
    const gesture_point origin,
    const std::uint32_t buttons) noexcept {
    rules_ = rules;
    origin_ = origin;
    buttons_ = buttons;
    single_motion_ = false;
    pair_ = {};
    path_ = false;
    const bool has_masks = std::ranges::any_of(rules_, [this](const gesture_rule& rule) {
        return !rule.effect.system_binding_id && eligible(rule.selector);
    });
    for (const auto& rule : rules_) {
        const auto& selector = rule.selector;
        if (!rule.effect.system_binding_id || !eligible(selector)) {
            continue;
        }
        const auto type = selector.gesture;
        // A disabled zone may restore cursor or scrolling inside a broader mapping.
        if (has_masks &&
            find(type, selector.fingers, selector.long_swipe, selector.then) != &rule) {
            continue;
        }
        if (selector.fingers == 2U) {
            pair_.pinch_in |= type == gesture_type::pinch_in;
            pair_.pinch_out |= type == gesture_type::pinch_out;
            pair_.rotate_cw |= type == gesture_type::rotate_cw;
            pair_.rotate_ccw |= type == gesture_type::rotate_ccw;
            pair_.swipe |= is_swipe(type);
        } else if (type == gesture_type::circle_cw || type == gesture_type::circle_ccw ||
                   selector.then != gesture_type::none) {
            single_motion_ = true;
            path_ = true;
        } else {
            single_motion_ |= is_swipe(type);
        }
    }
}

swipe_sectors gesture_routes::sectors_for(const gesture_point delta,
    const std::uint8_t fingers,
    const double long_distance) const noexcept {
    // Widen only the diagonal that can actually claim this stroke. A masked
    // or short stroke keeps the original four-direction boundary.
    if (rules_.empty() || delta.x == 0.0 || delta.y == 0.0) {
        return swipe_sectors::legacy;
    }
    const auto* rule =
        find(swipe_diagonal(delta), fingers, gesture_detail::length(delta) >= long_distance);
    return rule != nullptr && rule->effect.system_binding_id ? swipe_sectors::equal
                                                             : swipe_sectors::legacy;
}

bool gesture_routes::eligible(const gesture_selector& selector) const noexcept {
    return (buttons_ & selector.modifiers) == selector.modifiers &&
           selector.zone.contains(origin_.x, origin_.y);
}

const gesture_rule* gesture_routes::find(const gesture_type type,
    const std::uint8_t fingers,
    const bool long_swipe,
    const gesture_type then) const noexcept {
    const gesture_rule* best{};
    for (const auto& rule : rules_) {
        const auto& selector = rule.selector;
        if (selector.gesture != type || selector.fingers != fingers || selector.then != then ||
            (selector.long_swipe && !long_swipe) || !eligible(selector)) {
            continue;
        }
        if (best == nullptr || precedes(selector, best->selector)) {
            best = &rule;
        }
    }
    return best;
}

} // namespace inputnext::input
