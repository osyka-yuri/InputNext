#include "program.hpp"
#include "gestures/types.hpp"
#include "program_internal.hpp"
#include "system_bindings.hpp"

#include <inputnext/gamepad_state.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace inputnext::input {
namespace {
using program_detail::index_of;
using program_detail::left_trigger_bit;
using program_detail::ordinary_buttons;
using program_detail::right_trigger_bit;
} // namespace

program::program() noexcept {
    singleton_order_.fill(source::count);
    for (std::size_t index = 0U; index < ordinary_buttons.size(); ++index) {
        rules_[index].virtual_buttons = static_cast<button_mask>(ordinary_buttons[index]);
    }
    rules_[index_of(source::left_trigger)].virtual_triggers = left_trigger_bit;
    rules_[index_of(source::right_trigger)].virtual_triggers = right_trigger_bit;
}

program program::identity() noexcept {
    return program{};
}

program program::defaults() noexcept {
    program value;
    value.rules_[index_of(source::touch_left)].virtual_buttons =
        static_cast<button_mask>(gamepad_button::view);
    value.rules_[index_of(source::touch_right)].virtual_buttons =
        static_cast<button_mask>(gamepad_button::menu);
    value.rules_[index_of(source::touch_fallback)].virtual_buttons =
        static_cast<button_mask>(gamepad_button::view);
    value.touch_routes_ = true;
    value.identity_ = false;
    value.ordinary_identity_ = true;
    return value;
}

bool program::has_touch_routes() const noexcept {
    return touch_routes_;
}

bool program::has_touch_chords() const noexcept {
    return touch_chords_;
}

bool program::has_system_routes() const noexcept {
    return discrete_system_routes_ || gesture_routes_ || gyro_.enabled;
}

bool program::has_discrete_system_routes() const noexcept {
    return discrete_system_routes_;
}

bool program::needs_system_input() const noexcept {
    return has_discrete_system_routes() || uses_pointer_input();
}

bool program::touchpad_cursor_enabled() const noexcept {
    return touchpad_cursor_enabled_;
}

bool program::touchpad_scroll_enabled() const noexcept {
    return touchpad_scroll_enabled_;
}

bool program::tap_drag_enabled() const noexcept {
    return tap_drag_enabled_;
}

bool program::uses_touchpad_contacts() const noexcept {
    return touchpad_cursor_enabled_ || touchpad_scroll_enabled_ || gesture_routes_;
}

bool program::uses_pointer_input() const noexcept {
    return uses_touchpad_contacts() || gyro_.enabled;
}

const gesture_motion_settings& program::swipes() const noexcept {
    return swipes_;
}

const gyro_settings& program::gyro() const noexcept {
    return gyro_;
}

bool program::needs_gesture_click_observation() const noexcept {
    if (touch_chords_ || touchpad_scroll_enabled_ || rule_for(source::tap).action_count != 0U ||
        rule_for(source::two_finger_tap).action_count != 0U) {
        return true;
    }
    return std::ranges::any_of(gestures(), [](const gesture_rule& rule) {
        return rule.effect.action_count != 0U && rule.selector.requires_click();
    });
}

bool program::is_identity() const noexcept {
    return identity_;
}

bool program::compiled_gestures::operator==(const compiled_gestures& other) const noexcept {
    return rules == other.rules || (rules && other.rules && *rules == *other.rules);
}

std::span<const gesture_rule> program::gestures() const noexcept {
    if (!gestures_.rules) {
        return {};
    }
    return *gestures_.rules;
}

std::span<const system_binding> program::system_bindings() const noexcept {
    return std::span<const system_binding>{system_bindings_.data(), system_binding_count_};
}

std::span<const system_action> program::system_actions() const noexcept {
    return std::span<const system_action>{system_actions_.data(), system_action_count_};
}

std::optional<std::uint8_t> program::system_binding_id(const source input) const noexcept {
    if (index_of(input) >= rules_.size()) {
        return std::nullopt;
    }
    return rule_for(input).system_binding_id;
}

bool program::has_system_binding(const source input) const noexcept {
    return system_binding_id(input).has_value();
}
} // namespace inputnext::input
