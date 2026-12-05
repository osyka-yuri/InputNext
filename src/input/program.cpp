#include "program.hpp"

#include "keyboard_key.hpp"
#include "remappable_buttons.hpp"
#include "system_bindings.hpp"

#include <inputnext/gamepad_state.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace inputnext::input {
namespace {

inline constexpr std::uint8_t left_trigger_bit{1U << 0U};
inline constexpr std::uint8_t right_trigger_bit{1U << 1U};

constexpr auto ordinary_buttons = []<std::size_t... Index>(std::index_sequence<Index...>) {
    return std::array{remappable_buttons[Index].button...};
}(std::make_index_sequence<remappable_buttons.size()>{});

static_assert([] {
    for (std::size_t index{}; index < ordinary_buttons.size(); ++index) {
        if (static_cast<button_mask>(ordinary_buttons[index]) != (button_mask{1U} << index)) {
            return false;
        }
    }
    return true;
}());

[[nodiscard]] constexpr std::size_t index_of(const source input) noexcept {
    return static_cast<std::size_t>(input);
}

[[nodiscard]] constexpr bool is_button_source(const source input) noexcept {
    return index_of(input) < ordinary_buttons.size() || input == source::touch_left ||
           input == source::touch_right || input == source::touch_fallback;
}

[[nodiscard]] constexpr bool valid_target_button(const gamepad_button button) noexcept {
    return std::ranges::find(ordinary_buttons, button) != ordinary_buttons.end();
}

[[nodiscard]] constexpr bool valid_mouse_button(const mouse_button button) noexcept {
    return button >= mouse_button::left && button <= mouse_button::x2;
}

[[nodiscard]] constexpr bool is_pressed(const physical_frame& frame, const source input) noexcept {
    if (input == source::touch_left) {
        return frame.touch == touch_source::left;
    }
    if (input == source::touch_right) {
        return frame.touch == touch_source::right;
    }
    if (input == source::touch_fallback) {
        return frame.touch == touch_source::fallback;
    }
    const auto position = index_of(input);
    return position < ordinary_buttons.size() &&
           (frame.pad.buttons & static_cast<button_mask>(ordinary_buttons[position])) != 0U;
}

[[nodiscard]] constexpr float value_of(const physical_frame& frame, const source input) noexcept {
    if (input == source::left_trigger) {
        return frame.pad.left_trigger;
    }
    if (input == source::right_trigger) {
        return frame.pad.right_trigger;
    }
    return is_pressed(frame, input) ? 1.0F : 0.0F;
}

[[nodiscard]] constexpr bool
source_active(const physical_frame& frame, const source input, const double threshold) noexcept {
    return is_trigger_source(input) ? static_cast<double>(value_of(frame, input)) >= threshold
                                    : is_pressed(frame, input);
}

void project_source(gamepad_state& result,
    const physical_frame& frame,
    const program& mappings,
    const source input) noexcept {
    const auto& effect = mappings.rule_for(input);
    if (effect.virtual_buttons != 0U && source_active(frame, input, effect.threshold)) {
        result.buttons |= effect.virtual_buttons;
    }
    if (effect.virtual_triggers == 0U) {
        return;
    }
    const float value = value_of(frame, input);
    if ((effect.virtual_triggers & left_trigger_bit) != 0U) {
        result.left_trigger = (std::max)(result.left_trigger, value);
    }
    if ((effect.virtual_triggers & right_trigger_bit) != 0U) {
        result.right_trigger = (std::max)(result.right_trigger, value);
    }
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

bool program::has_system_routes() const noexcept {
    return discrete_system_routes_ || gesture_routes_;
}

bool program::has_discrete_system_routes() const noexcept {
    return discrete_system_routes_;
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

bool program::needs_gesture_click_observation() const noexcept {
    return touchpad_scroll_enabled_ || rule_for(source::tap).action_count != 0U ||
           rule_for(source::two_finger_tap).action_count != 0U;
}

bool program::is_identity() const noexcept {
    return identity_;
}

bool program::is_ordinary_identity() const noexcept {
    return ordinary_identity_;
}

const rule_effect& program::rule_for(const source input) const noexcept {
    const auto index = index_of(input);
    return rules_[index < rules_.size() ? index : 0U];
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

program_builder::program_builder(program base) noexcept : value_(base) {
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
        (is_gesture_source(input) && std::ranges::any_of(outputs, [](const route& output) {
            return output.kind != target_kind::disabled && !is_system_target(output.kind);
        }))) {
        valid_ = false;
        return false;
    }
    const bool customizable_threshold =
        is_trigger_source(input) && std::ranges::any_of(outputs, [](const route& output) {
            return output.kind == target_kind::button || is_system_target(output.kind);
        });
    return replace_actions(value_.rules_[index],
        outputs,
        customizable_threshold,
        index < physical_source_count ? std::optional{index} : std::nullopt);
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
    if (!valid_ ||
        (value_.tap_drag_enabled_ && (!value_.touchpad_cursor_enabled_ || !tap_has_left_mouse))) {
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
    if (!compile_singleton_bindings(result) || !compile_gesture_bindings(result)) {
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

bool program_builder::compile_singleton_bindings(program& result) const noexcept {
    for (const auto input : result.singleton_order_) {
        if (input == source::count) {
            break;
        }
        const auto index = index_of(input);
        if (!append_binding(result,
                result.rules_[index],
                system_binding_kind::physical,
                input == source::touch_left || input == source::touch_right ||
                    input == source::touch_fallback)) {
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
    result.touch_routes_ = std::ranges::any_of(touch_rules, [](const rule_effect& effect) {
        return effect.virtual_buttons != 0U || effect.virtual_triggers != 0U ||
               effect.action_count != 0U;
    });
    result.discrete_system_routes_ = std::ranges::any_of(physical_rules,
        [](const rule_effect& effect) { return effect.action_count != 0U; });
    result.gesture_routes_ = std::ranges::any_of(gesture_rules,
        [](const rule_effect& effect) { return effect.action_count != 0U; });
}

void program_builder::update_identity_flags(program& result) noexcept {
    result.identity_ = true;
    result.ordinary_identity_ = true;
    for (std::size_t index = 0U; index < result.rules_.size(); ++index) {
        const auto input = static_cast<source>(index);
        const bool identity = identity_effect(input, result.rules_[index]);
        result.identity_ &= identity;
        if (index < index_of(source::touch_left)) {
            result.ordinary_identity_ &= identity;
        }
    }
    result.identity_ &= !result.touchpad_cursor_enabled_ && !result.touchpad_scroll_enabled_;
}

gamepad_state project(const physical_frame& frame, const program& mappings) noexcept {
    if (mappings.is_ordinary_identity() && frame.touch == touch_source::none) {
        return frame.pad;
    }

    gamepad_state result{
        .buttons = frame.pad.buttons & static_cast<button_mask>(gamepad_button::guide),
        .left_stick = frame.pad.left_stick,
        .right_stick = frame.pad.right_stick,
    };
    for (std::size_t index = 0U; index < physical_source_count; ++index) {
        project_source(result, frame, mappings, static_cast<source>(index));
    }
    return result;
}

bool system_source_active(const physical_frame& frame,
    const source input,
    const program& mappings) noexcept {
    if (index_of(input) >= physical_source_count) {
        return false;
    }
    const auto& effect = mappings.rule_for(input);
    return effect.action_count != 0U && source_active(frame, input, effect.threshold);
}

} // namespace inputnext::input
