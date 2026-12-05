#pragma once

#include <cstddef>
#include <cstdint>

namespace inputnext::input {

inline constexpr std::size_t system_binding_capacity{64U};
inline constexpr std::size_t system_action_capacity{255U};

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
