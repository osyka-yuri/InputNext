#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>

namespace inputnext::input {

inline constexpr std::size_t system_binding_capacity{64U};
inline constexpr std::size_t system_action_capacity{255U};
inline constexpr std::uint8_t indexed_gesture_id_base{0x80U};
inline constexpr std::uint8_t indexed_gesture_id_last{
    static_cast<std::uint8_t>(indexed_gesture_id_base + system_binding_capacity - 1U)};
static_assert(system_binding_capacity ==
              static_cast<std::size_t>(indexed_gesture_id_last - indexed_gesture_id_base) + 1U);

enum class system_binding_kind : std::uint8_t {
    none = 0U,
    physical = 1U,
    swipe_left = 2U,
    swipe_right = 3U,
    swipe_up = 4U,
    swipe_down = 5U,
    tap = 6U,
    two_finger_tap = 7U,
};

[[nodiscard]] constexpr system_binding_kind indexed_gesture_kind(std::size_t index) noexcept {
    return index < system_binding_capacity
               ? std::bit_cast<system_binding_kind>(
                     static_cast<std::uint8_t>(indexed_gesture_id_base + index))
               : system_binding_kind::none;
}

[[nodiscard]] constexpr bool is_indexed_gesture(system_binding_kind kind) noexcept {
    const auto value = static_cast<std::uint8_t>(kind);
    return value >= indexed_gesture_id_base && value <= indexed_gesture_id_last;
}

enum class system_action_kind : std::uint8_t {
    none = 0U,
    key = 1U,
    mouse = 2U,
    wheel = 3U,
};

struct system_binding final {
    system_binding_kind kind{system_binding_kind::none};
    bool touch_dependent{};
    std::uint8_t first{};
    std::uint8_t count{};

    friend constexpr bool operator==(const system_binding&,
        const system_binding&) noexcept = default;
};

struct system_action final {
    system_action_kind kind{system_action_kind::none};
    std::uint16_t value{};

    friend constexpr bool operator==(const system_action&, const system_action&) noexcept = default;
};

} // namespace inputnext::input
