#include "program.hpp"
#include "program_internal.hpp"

#include <inputnext/gamepad_state.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace inputnext::input {
namespace {
using program_detail::index_of;
using program_detail::left_trigger_bit;
using program_detail::ordinary_buttons;
using program_detail::ordinary_source_mask;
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

[[nodiscard]] constexpr bool touch_known_for_rule(const physical_frame& frame,
    const chord_rule& rule) noexcept {
    return (rule.members & touch_source_mask) == 0U || frame.touch_known;
}

[[nodiscard]] bool chord_members_held(const physical_frame& frame,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): preserves the source-mask/threshold call shape.
    const std::uint32_t members,
    const double threshold) noexcept {
    if ((members & ordinary_source_mask & ~frame.pad.buttons) != 0U) {
        return false;
    }
    auto remaining = members & ~ordinary_source_mask;
    while (remaining != 0U) {
        const auto index = static_cast<std::size_t>(std::countr_zero(remaining));
        if (!source_active(frame, static_cast<source>(index), threshold)) {
            return false;
        }
        remaining &= remaining - 1U;
    }
    return true;
}

[[nodiscard]] bool source_is_released(const physical_frame& frame,
    const source input,
    const rule_effect& effect) noexcept {
    if (is_trigger_source(input) && effect.virtual_triggers != 0U) {
        return value_of(frame, input) == 0.0F;
    }
    return !source_active(frame, input, effect.threshold);
}

[[nodiscard]] constexpr bool bit_is_set(const chord_rule_bits& bits,
    const std::size_t index) noexcept {
    return (bits[index / chord_word_bits] & (std::uint64_t{1U} << (index % chord_word_bits))) != 0U;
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

void project_chord(gamepad_state& result, const rule_effect& effect) noexcept {
    result.buttons |= effect.virtual_buttons;
    if ((effect.virtual_triggers & left_trigger_bit) != 0U) {
        result.left_trigger = (std::max)(result.left_trigger, 1.0F);
    }
    if ((effect.virtual_triggers & right_trigger_bit) != 0U) {
        result.right_trigger = (std::max)(result.right_trigger, 1.0F);
    }
}

constexpr void set_bit(chord_rule_bits& bits, const std::size_t index, const bool value) noexcept {
    const auto mask = std::uint64_t{1U} << (index % chord_word_bits);
    auto& word = bits[index / chord_word_bits];
    if (value) {
        word |= mask;
    } else {
        word &= ~mask;
    }
}
} // namespace

gamepad_state project(const physical_frame& frame,
    const program& mappings,
    const chord_state& chord_status) noexcept {
    if (mappings.is_ordinary_identity() && frame.touch == touch_source::none) {
        return frame.pad;
    }

    gamepad_state result{
        .buttons = frame.pad.buttons & static_cast<button_mask>(gamepad_button::guide),
        .left_stick = frame.pad.left_stick,
        .right_stick = frame.pad.right_stick,
    };
    for (auto available = physical_source_mask & ~chord_status.suppressed; available != 0U;
        available &= available - 1U) {
        project_source(result, frame, mappings, static_cast<source>(std::countr_zero(available)));
    }
    const auto rules = mappings.chords();
    for (std::size_t word = 0U; word < chord_status.selected_.size(); ++word) {
        const auto first_index = word * chord_word_bits;
        auto selected = chord_status.selected_[word];
        while (selected != 0U) {
            const auto index = first_index + static_cast<std::size_t>(std::countr_zero(selected));
            project_chord(result, rules[index].effect);
            selected &= selected - 1U;
        }
    }
    return result;
}

void resolve_chords(const physical_frame& frame,
    const program& mappings,
    chord_state& state) noexcept {
    if (frame.touch_known && frame.touch == touch_source::none) {
        state.suppressed &= ~touch_source_mask;
    }
    auto suppressed = state.suppressed & ~touch_source_mask;
    while (suppressed != 0U) {
        const auto index = static_cast<std::uint32_t>(std::countr_zero(suppressed));
        const auto member = static_cast<source>(index);
        const auto bit = std::uint32_t{1U} << index;
        if (source_is_released(frame, member, mappings.rule_for(member))) {
            state.suppressed &= ~bit;
        }
        suppressed &= suppressed - 1U;
    }

    const auto rules = mappings.chords();
    chord_rule_bits selected{};
    std::uint32_t claimed{};
    state.system_active = 0U;
    state.system_released = 0U;
    for (std::size_t index = 0U; index < rules.size(); ++index) {
        const auto& rule = rules[index];
        const bool all_known = touch_known_for_rule(frame, rule);
        const auto known_members = all_known ? rule.members : rule.members & ~touch_source_mask;
        const bool release_known = !chord_members_held(frame, known_members, rule.effect.threshold);
        const bool eligible =
            !bit_is_set(state.awaiting_break_, index) || bit_is_set(state.selected_, index);
        set_bit(state.awaiting_break_, index, !release_known);
        if (release_known) {
            if (rule.effect.system_binding_id.has_value()) {
                state.system_released |= std::uint64_t{1U} << *rule.effect.system_binding_id;
            }
            continue;
        }
        if (!all_known || !eligible || (claimed & rule.members) != 0U) {
            continue;
        }
        claimed |= rule.members;
        set_bit(selected, index, true);
        if (rule.effect.system_binding_id.has_value()) {
            state.system_active |= std::uint64_t{1U} << *rule.effect.system_binding_id;
        }
    }
    state.selected_ = selected;
    state.suppressed |= claimed;
    if ((claimed & touch_source_mask) != 0U) {
        state.suppressed |= touch_source_mask;
    }
}

bool chords_neutral(const physical_frame& frame, const program& mappings) noexcept {
    std::uint32_t members{};
    for (const auto& rule : mappings.chords()) {
        members |= rule.members;
    }
    while (members != 0U) {
        const auto index = static_cast<std::size_t>(std::countr_zero(members));
        const auto input = static_cast<source>(index);
        if (((touch_source_mask & (std::uint32_t{1U} << static_cast<std::uint32_t>(input))) != 0U &&
                !frame.touch_known) ||
            (is_trigger_source(input) ? value_of(frame, input) != 0.0F
                                      : is_pressed(frame, input))) {
            return false;
        }
        members &= members - 1U;
    }
    return true;
}

std::uint64_t chord_system_released(const physical_frame& frame, const program& mappings) noexcept {
    std::uint64_t released{};
    for (const auto& rule : mappings.chords()) {
        const auto known_members =
            touch_known_for_rule(frame, rule) ? rule.members : rule.members & ~touch_source_mask;
        if (rule.effect.system_binding_id.has_value() &&
            !chord_members_held(frame, known_members, rule.effect.threshold)) {
            released |= std::uint64_t{1U} << *rule.effect.system_binding_id;
        }
    }
    return released;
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
