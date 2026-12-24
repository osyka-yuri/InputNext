#pragma once

#include <cstddef>
#include <cstdint>

namespace inputnext::input {

enum class source : std::uint8_t {
    dpad_up,
    dpad_down,
    dpad_left,
    dpad_right,
    menu,
    select,
    left_stick_click,
    right_stick_click,
    left_shoulder,
    right_shoulder,
    face_bottom,
    face_right,
    face_left,
    face_top,
    left_trigger,
    right_trigger,
    touch_left,
    touch_right,
    touch_fallback,
    swipe_left,
    swipe_right,
    swipe_up,
    swipe_down,
    tap,
    two_finger_tap,
    count,
};

inline constexpr std::size_t physical_source_count{static_cast<std::size_t>(source::swipe_left)};
inline constexpr std::uint32_t physical_source_mask{
    (std::uint32_t{1U} << static_cast<std::uint32_t>(physical_source_count)) - 1U};
inline constexpr std::uint32_t touch_source_mask{
    std::uint32_t{0b111U} << static_cast<std::uint32_t>(source::touch_left)};
inline constexpr std::uint32_t trigger_source_mask{
    (std::uint32_t{1U} << static_cast<std::uint32_t>(source::left_trigger)) |
    (std::uint32_t{1U} << static_cast<std::uint32_t>(source::right_trigger))};
inline constexpr std::size_t compiled_chord_capacity{126U};

static_assert(static_cast<std::uint8_t>(source::dpad_up) == 0U);
static_assert(static_cast<std::uint8_t>(source::touch_fallback) == 18U);
static_assert(physical_source_count == 19U);
static_assert(static_cast<std::uint8_t>(source::count) == 25U);

[[nodiscard]] constexpr bool is_trigger_source(const source input) noexcept {
    return input == source::left_trigger || input == source::right_trigger;
}

[[nodiscard]] constexpr bool is_gesture_source(const source input) noexcept {
    return input >= source::swipe_left && input < source::count;
}

} // namespace inputnext::input
