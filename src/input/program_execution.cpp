#include "program.hpp"
#include "program_internal.hpp"

#include <inputnext/gamepad_state.hpp>

#include <algorithm>
#include <cstddef>

namespace inputnext::input {
namespace {
using program_detail::index_of;
using program_detail::left_trigger_bit;
using program_detail::ordinary_buttons;
using program_detail::right_trigger_bit;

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
} // namespace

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
