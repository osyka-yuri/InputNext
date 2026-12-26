#include "gestures/types.hpp"
#include "gyro_settings.hpp"
#include "keyboard_key.hpp"
#include "program.hpp"
#include "program_internal.hpp"
#include "route_constraints.hpp"
#include "system_bindings.hpp"

#include <inputnext/gamepad_state.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace inputnext::input {
namespace {
using program_detail::index_of;
using program_detail::is_button_source;
using program_detail::left_trigger_bit;
using program_detail::ordinary_buttons;
using program_detail::right_trigger_bit;

[[nodiscard]] constexpr bool valid_target_button(const gamepad_button button) noexcept {
    return std::ranges::find(ordinary_buttons, button) != ordinary_buttons.end();
}

[[nodiscard]] constexpr bool valid_mouse_button(const mouse_button button) noexcept {
    return button >= mouse_button::left && button <= mouse_button::x2;
}

[[nodiscard]] constexpr bool identity_effect(const source input,
    const rule_effect& effect) noexcept {
    if (effect.action_count != 0U || effect.threshold != 0.5) {
        return false;
    }
    if (input == source::left_trigger) {
        return effect.virtual_buttons == 0U && effect.virtual_triggers == left_trigger_bit;
    }
    if (input == source::right_trigger) {
        return effect.virtual_buttons == 0U && effect.virtual_triggers == right_trigger_bit;
    }
    if (input == source::touch_left || input == source::touch_right ||
        input == source::touch_fallback || is_gesture_source(input)) {
        return effect.virtual_buttons == 0U && effect.virtual_triggers == 0U;
    }
    if (!is_button_source(input)) {
        return false;
    }
    const auto index = index_of(input);
    return effect.virtual_buttons == static_cast<button_mask>(ordinary_buttons[index]) &&
           effect.virtual_triggers == 0U;
}

[[nodiscard]] bool valid_destination(const route& mapping) noexcept {
    if ((mapping.kind != target_kind::button && mapping.button.has_value()) ||
        (mapping.kind != target_kind::trigger && mapping.right_trigger) ||
        (mapping.kind != target_kind::keyboard && mapping.key != 0U) ||
        (mapping.kind != target_kind::mouse && mapping.mouse != mouse_button::none) ||
        (mapping.kind != target_kind::wheel && mapping.wheel != wheel_direction::none)) {
        return false;
    }
    switch (mapping.kind) {
    case target_kind::disabled:
    case target_kind::trigger:
        return true;
    case target_kind::button:
        return mapping.button.has_value() && valid_target_button(*mapping.button);
    case target_kind::keyboard:
        return valid_keyboard_key(mapping.key);
    case target_kind::mouse:
        return valid_mouse_button(mapping.mouse);
    case target_kind::wheel:
        return mapping.wheel >= wheel_direction::up && mapping.wheel <= wheel_direction::right;
    }
    return false;
}

[[nodiscard]] bool valid_threshold(const double threshold, const bool customizable) noexcept {
    return customizable ? std::isfinite(threshold) && threshold > 0.0 && threshold <= 1.0
                        : threshold == 0.5;
}

[[nodiscard]] constexpr bool same_non_wheel_target(const route& left, const route& right) noexcept {
    if (left.kind != right.kind) {
        return false;
    }
    switch (left.kind) {
    case target_kind::disabled:
        return true;
    case target_kind::button:
        return left.button == right.button;
    case target_kind::trigger:
        return left.right_trigger == right.right_trigger;
    case target_kind::keyboard:
        return left.key == right.key;
    case target_kind::mouse:
        return left.mouse == right.mouse;
    case target_kind::wheel:
        return false;
    }
    return false;
}

[[nodiscard]] system_action to_system_action(const route& value) noexcept {
    switch (value.kind) {
    case target_kind::keyboard:
        return {.kind = system_action_kind::key, .value = value.key};
    case target_kind::mouse:
        return {.kind = system_action_kind::mouse,
            .value = static_cast<std::uint16_t>(value.mouse)};
    case target_kind::wheel:
        return {.kind = system_action_kind::wheel,
            .value = static_cast<std::uint16_t>(value.wheel)};
    case target_kind::disabled:
    case target_kind::button:
    case target_kind::trigger:
        return {};
    }
    return {};
}

[[nodiscard]] system_binding_kind gesture_binding_kind(const source input) noexcept {
    switch (input) {
    case source::swipe_left:
        return system_binding_kind::swipe_left;
    case source::swipe_right:
        return system_binding_kind::swipe_right;
    case source::swipe_up:
        return system_binding_kind::swipe_up;
    case source::swipe_down:
        return system_binding_kind::swipe_down;
    case source::tap:
        return system_binding_kind::tap;
    case source::two_finger_tap:
        return system_binding_kind::two_finger_tap;
    default:
        return system_binding_kind::none;
    }
}

struct output_plan final {
    double threshold;
    std::size_t system_action_count;
};

[[nodiscard]] std::optional<output_plan> validate_outputs(const std::span<const route> outputs,
    const bool customizable_threshold) noexcept {
    if (outputs.empty()) {
        return std::nullopt;
    }

    for (std::size_t index = 0U; index < outputs.size(); ++index) {
        const auto& output = outputs[index];
        if ((output.kind == target_kind::disabled && outputs.size() != 1U) ||
            !valid_destination(output)) {
            return std::nullopt;
        }
        for (std::size_t previous = 0U; previous < index; ++previous) {
            if (same_non_wheel_target(output, outputs[previous])) {
                return std::nullopt;
            }
        }
    }

    const double threshold = outputs.front().threshold;
    if (!std::ranges::all_of(outputs,
            [threshold](const route& output) { return output.threshold == threshold; }) ||
        !valid_threshold(threshold, customizable_threshold)) {
        return std::nullopt;
    }
    return output_plan{.threshold = threshold,
        .system_action_count = static_cast<std::size_t>(
            std::ranges::count_if(outputs, is_system_target, &route::kind))};
}

void store_outputs(rule_effect& effect,
    const std::span<const route> outputs,
    system_action* const actions,
    std::size_t& action_count) noexcept {
    effect.first_action = static_cast<std::uint8_t>(action_count);
    effect.action_count = 0U;
    for (const auto& output : outputs) {
        switch (output.kind) {
        case target_kind::button:
            effect.virtual_buttons |=
                static_cast<button_mask>(output.button.value_or(static_cast<gamepad_button>(0U)));
            break;
        case target_kind::trigger:
            effect.virtual_triggers |= output.right_trigger ? right_trigger_bit : left_trigger_bit;
            break;
        case target_kind::keyboard:
        case target_kind::mouse:
        case target_kind::wheel:
            actions[action_count++] = to_system_action(output);
            ++effect.action_count;
            break;
        case target_kind::disabled:
            break;
        }
    }
}

void update_singleton_order(std::array<source, physical_source_count>& order,
    const source input,
    const bool had_system_actions,
    const bool has_system_actions) noexcept {
    if (had_system_actions == has_system_actions) {
        return;
    }
    const auto position = std::ranges::find(order, had_system_actions ? input : source::count);
    assert(position != order.end());
    if (has_system_actions) {
        *position = input;
        return;
    }
    std::move(position + 1, order.end(), position);
    order.back() = source::count;
}
} // namespace

program_builder::program_builder(program base) noexcept : value_(std::move(base)) {
    if (value_.gestures_.rules) {
        try {
            gestures_ = *value_.gestures_.rules;
            value_.gestures_.rules.reset();
        } catch (const std::bad_alloc&) {
            valid_ = false;
        }
    }
}

void program_builder::erase_actions(const std::uint8_t first, const std::uint8_t count) noexcept {
    if (count == 0U) {
        return;
    }
    const auto begin = static_cast<std::size_t>(first);
    const auto removed = static_cast<std::size_t>(count);
    const auto end = begin + removed;
    const auto tail = value_.system_action_count_ - end;
    std::move(value_.system_actions_.begin() + static_cast<std::ptrdiff_t>(end),
        value_.system_actions_.begin() + static_cast<std::ptrdiff_t>(end + tail),
        value_.system_actions_.begin() + static_cast<std::ptrdiff_t>(begin));
    value_.system_action_count_ -= removed;

    for (auto& effect : value_.rules_) {
        if (effect.action_count != 0U && effect.first_action >= end) {
            effect.first_action = static_cast<std::uint8_t>(effect.first_action - removed);
        }
    }
    for (std::size_t index = 0U; index < value_.chord_count_; ++index) {
        auto& effect = value_.chords_[index].effect;
        if (effect.action_count != 0U && effect.first_action >= end) {
            effect.first_action = static_cast<std::uint8_t>(effect.first_action - removed);
        }
    }
    for (auto& rule : gestures_) {
        auto& effect = rule.effect;
        if (effect.action_count != 0U && effect.first_action >= end) {
            effect.first_action = static_cast<std::uint8_t>(effect.first_action - removed);
        }
    }
}

bool program_builder::replace_actions(rule_effect& effect,
    const std::span<const route> outputs,
    const bool customizable_threshold,
    const std::optional<std::size_t> singleton_index) noexcept {
    const auto plan = validate_outputs(outputs, customizable_threshold);
    if (!plan.has_value()) {
        valid_ = false;
        return false;
    }
    const auto old_count = static_cast<std::size_t>(effect.action_count);
    if (value_.system_action_count_ - old_count + plan->system_action_count >
        system_action_capacity) {
        valid_ = false;
        return false;
    }

    const bool had_system_actions = effect.action_count != 0U;
    erase_actions(effect.first_action, effect.action_count);
    effect.virtual_buttons = 0U;
    effect.virtual_triggers = 0U;
    effect.threshold = plan->threshold;
    effect.system_binding_id.reset();
    store_outputs(effect, outputs, value_.system_actions_.data(), value_.system_action_count_);
    if (singleton_index.has_value()) {
        update_singleton_order(value_.singleton_order_,
            static_cast<source>(*singleton_index),
            had_system_actions,
            effect.action_count != 0U);
    }
    return true;
}

bool program_builder::set(const source input, const route output) noexcept {
    return set(input, std::span<const route>{&output, 1U});
}

bool program_builder::set(const source input, const std::span<const route> outputs) noexcept {
    const auto index = index_of(input);
    if (index >= index_of(source::count) ||
        (is_gesture_source(input) && !allows_gesture_targets(outputs))) {
        valid_ = false;
        return false;
    }
    const bool customizable_threshold = allows_trigger_threshold(input, outputs);
    return replace_actions(value_.rules_[index],
        outputs,
        customizable_threshold,
        index < physical_source_count ? std::optional{index} : std::nullopt);
}

bool program_builder::add_chord(const std::uint32_t members, const route destination) noexcept {
    return add_chord(members, std::span<const route>{&destination, 1U});
}

bool program_builder::add_chord(const std::uint32_t members,
    const std::span<const route> outputs) noexcept {
    const auto member_count = std::popcount(members);
    const auto chord_count = value_.chord_count_;
    if (member_count < 2 || (members & ~physical_source_mask) != 0U ||
        std::popcount(members & touch_source_mask) > 1 || chord_count >= compiled_chord_capacity ||
        std::ranges::any_of(value_.chords(),
            [members](const chord_rule& rule) { return rule.members == members; })) {
        valid_ = false;
        return false;
    }

    const auto first_action = static_cast<std::uint8_t>(value_.system_action_count_);
    rule_effect effect{};
    if (!replace_actions(effect, outputs, (members & trigger_source_mask) != 0U)) {
        return false;
    }
    effect.first_action = first_action;

    const auto end = value_.chords_.begin() + static_cast<std::ptrdiff_t>(chord_count);
    const auto insertion =
        std::ranges::find_if(value_.chords_.begin(), end, [member_count](const chord_rule& rule) {
            return std::popcount(rule.members) < member_count;
        });
    std::ranges::move_backward(insertion, end, end + 1);
    *insertion = {.effect = effect, .members = members};
    ++value_.chord_count_;
    return true;
}

bool program_builder::add_gesture(const gesture_selector selector,
    const std::span<const route> outputs) noexcept {
    if (!valid_gesture_selector(selector) || legacy_gesture_source(selector).has_value() ||
        gestures_.size() >= gesture_rule_capacity || !allows_gesture_targets(outputs) ||
        std::ranges::any_of(gestures_, [&selector](const gesture_rule& rule) {
            return rule.selector == selector || conflicting_gestures(rule.selector, selector);
        })) {
        valid_ = false;
        return false;
    }

    try {
        gestures_.push_back({.selector = selector});
    } catch (const std::bad_alloc&) {
        valid_ = false;
        return false;
    }
    return replace_actions(gestures_.back().effect, outputs, false);
}

void program_builder::set_touchpad_cursor_enabled(const bool enabled) noexcept {
    value_.touchpad_cursor_enabled_ = enabled;
}

void program_builder::set_touchpad_scroll_enabled(const bool enabled) noexcept {
    value_.touchpad_scroll_enabled_ = enabled;
}

void program_builder::set_tap_drag_enabled(const bool enabled) noexcept {
    value_.tap_drag_enabled_ = enabled;
}

void program_builder::set_swipe_settings(const gesture_motion_settings settings) noexcept {
    value_.swipes_ = settings;
}

void program_builder::set_gyro(const gyro_settings settings) noexcept {
    value_.gyro_ = settings;
}

std::optional<program> program_builder::build() const noexcept {
    const auto& tap = value_.rule_for(source::tap);
    const auto tap_actions =
        std::span<const system_action>{value_.system_actions_.data() + tap.first_action,
            tap.action_count};
    const bool tap_has_left_mouse =
        std::ranges::any_of(tap_actions, [](const system_action& action) {
            return action.kind == system_action_kind::mouse &&
                   action.value == static_cast<std::uint16_t>(mouse_button::left);
        });
    const bool has_double_tap = std::ranges::any_of(gestures_, [](const gesture_rule& rule) {
        return rule.effect.action_count != 0U && rule.selector.gesture == gesture_type::double_tap;
    });
    if (!valid_ || !valid_gyro_settings(value_.gyro_) || !valid_swipe_settings(value_.swipes_) ||
        (value_.tap_drag_enabled_ &&
            (!value_.touchpad_cursor_enabled_ || !tap_has_left_mouse || has_double_tap))) {
        return std::nullopt;
    }

    program result = value_;
    result.system_bindings_.fill({});
    result.system_actions_.fill({});
    result.system_binding_count_ = 0U;
    result.system_action_count_ = 0U;
    for (auto& effect : result.rules_) {
        effect.system_binding_id.reset();
    }
    for (auto& rule : result.chords_) {
        rule.effect.system_binding_id.reset();
    }
    if (!compile_chord_bindings(result) || !compile_singleton_bindings(result) ||
        !compile_gesture_bindings(result)) {
        return std::nullopt;
    }

    update_route_flags(result);
    update_identity_flags(result);
    return result;
}

bool program_builder::append_binding(program& result,
    rule_effect& effect,
    const system_binding_kind kind,
    const bool touch_dependent) const noexcept {
    if (effect.action_count == 0U) {
        return true;
    }
    if (result.system_binding_count_ >= system_binding_capacity ||
        result.system_action_count_ + effect.action_count > system_action_capacity) {
        return false;
    }

    const auto binding_id = static_cast<std::uint8_t>(result.system_binding_count_);
    const auto first_action = static_cast<std::uint8_t>(result.system_action_count_);
    const auto source_actions =
        std::span<const system_action>{value_.system_actions_.data() + effect.first_action,
            effect.action_count};
    std::ranges::copy(source_actions,
        result.system_actions_.begin() + static_cast<std::ptrdiff_t>(result.system_action_count_));
    result.system_bindings_[result.system_binding_count_++] = system_binding{
        .kind = kind,
        .touch_dependent = touch_dependent,
        .first = first_action,
        .count = effect.action_count,
    };
    effect.first_action = first_action;
    effect.system_binding_id = binding_id;
    result.system_action_count_ += source_actions.size();
    return true;
}

bool program_builder::compile_chord_bindings(program& result) const noexcept {
    for (std::size_t index = 0U; index < result.chord_count_; ++index) {
        auto& rule = result.chords_[index];
        if (!append_binding(result,
                rule.effect,
                system_binding_kind::physical,
                (rule.members & touch_source_mask) != 0U)) {
            return false;
        }
    }
    return true;
}

bool program_builder::compile_singleton_bindings(program& result) const noexcept {
    for (const auto input : result.singleton_order_) {
        if (input == source::count) {
            break;
        }
        const auto index = index_of(input);
        const auto touch_bit = std::uint32_t{1U} << static_cast<std::uint32_t>(index);
        if (!append_binding(result,
                result.rules_[index],
                system_binding_kind::physical,
                (touch_bit & touch_source_mask) != 0U)) {
            return false;
        }
    }
    return true;
}

bool program_builder::compile_gesture_bindings(program& result) const noexcept {
    for (auto index = static_cast<std::size_t>(source::swipe_left);
        index < static_cast<std::size_t>(source::count);
        ++index) {
        if (!append_binding(result,
                result.rules_[index],
                gesture_binding_kind(static_cast<source>(index)),
                false)) {
            return false;
        }
    }
    if (gestures_.empty()) {
        return true;
    }

    try {
        auto compiled = std::make_shared<std::vector<gesture_rule>>(gestures_);
        for (auto& rule : *compiled) {
            rule.effect.system_binding_id.reset();
            if (!append_binding(result,
                    rule.effect,
                    indexed_gesture_kind(result.system_binding_count_),
                    false)) {
                return false;
            }
        }
        result.gestures_.rules = std::move(compiled);
    } catch (const std::bad_alloc&) {
        return false;
    }
    return true;
}

void program_builder::update_route_flags(program& result) noexcept {
    const auto physical_rules =
        std::span<const rule_effect>{result.rules_.data(), physical_source_count};
    const auto touch_rules = physical_rules.subspan(index_of(source::touch_left),
        index_of(source::swipe_left) - index_of(source::touch_left));
    const auto gesture_rules =
        std::span<const rule_effect>{result.rules_.data() + index_of(source::swipe_left),
            result.rules_.size() - index_of(source::swipe_left)};
    result.touch_chords_ = std::ranges::any_of(result.chords(),
        [](const chord_rule& rule) { return (rule.members & touch_source_mask) != 0U; });
    result.touch_routes_ =
        result.touch_chords_ || std::ranges::any_of(touch_rules, [](const rule_effect& effect) {
            return effect.virtual_buttons != 0U || effect.virtual_triggers != 0U ||
                   effect.action_count != 0U;
        });
    result.discrete_system_routes_ =
        std::ranges::any_of(result.chords(),
            [](const chord_rule& rule) { return rule.effect.action_count != 0U; }) ||
        std::ranges::any_of(physical_rules,
            [](const rule_effect& effect) { return effect.action_count != 0U; });
    result.gesture_routes_ = std::ranges::any_of(gesture_rules, [](const rule_effect& effect) {
        return effect.action_count != 0U;
    }) || std::ranges::any_of(result.gestures(), [](const gesture_rule& rule) {
        return rule.effect.action_count != 0U;
    });
}

void program_builder::update_identity_flags(program& result) noexcept {
    result.identity_ = result.chords().empty();
    result.ordinary_identity_ = result.identity_;
    for (std::size_t index = 0U; index < result.rules_.size(); ++index) {
        const auto input = static_cast<source>(index);
        const bool identity = identity_effect(input, result.rules_[index]);
        result.identity_ &= identity;
        if (index < index_of(source::touch_left)) {
            result.ordinary_identity_ &= identity;
        }
    }
    result.identity_ &= !result.touchpad_cursor_enabled_ && !result.touchpad_scroll_enabled_ &&
                        !result.gyro_.enabled && !result.gesture_routes_;
}

} // namespace inputnext::input
