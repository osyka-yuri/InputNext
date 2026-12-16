#pragma once

#include "remappable_buttons.hpp"
#include "sources.hpp"

#include <inputnext/gamepad_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace inputnext::input::program_detail {

inline constexpr std::uint8_t left_trigger_bit{1U << 0U};
inline constexpr std::uint8_t right_trigger_bit{1U << 1U};

inline constexpr auto ordinary_buttons = []<std::size_t... Index>(std::index_sequence<Index...>) {
    return std::array{remappable_buttons[Index].button...};
}(std::make_index_sequence<remappable_buttons.size()>{});

inline constexpr auto ordinary_source_mask = (std::uint32_t{1U} << ordinary_buttons.size()) - 1U;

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

} // namespace inputnext::input::program_detail
