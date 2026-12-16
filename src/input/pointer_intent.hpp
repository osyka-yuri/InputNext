#pragma once

#include <cstdint>

namespace inputnext::input {

enum class pointer_intent_kind : std::uint8_t {
    none,
    ready,
    lost,
    move,
    swipe,
    tap,
    two_finger_tap,
    mapped_gesture,
    scroll,
};
enum class swipe_direction : std::uint8_t { left, right, up, down, count };
enum class pointer_drag_phase : std::uint8_t { none, begin, end, cancel };
enum class pointer_scroll_axis : std::uint8_t { none, vertical, horizontal };

// A delayed tap keeps its own observation clock even if another event releases it.
struct deferred_tap final {
    pointer_intent_kind kind{pointer_intent_kind::none};
    std::uint8_t binding_id{};
    std::uint64_t tap_token{};
    std::uint64_t observation_stamp{};
};

struct pointer_intent final {
    pointer_intent_kind kind{pointer_intent_kind::none};
    // A valid observation may be consumed without emitting an event.
    bool observation_accepted{};
    std::int32_t dx{};
    std::int32_t dy{};
    std::uint64_t previous_observation_stamp{};
    swipe_direction swipe{swipe_direction::left};
    pointer_drag_phase drag{pointer_drag_phase::none};
    std::uint64_t tap_token{};
    std::int16_t scroll_steps{};
    pointer_scroll_axis axis{pointer_scroll_axis::none};
    std::uint8_t binding_id{};
    deferred_tap earlier_tap{};
};

} // namespace inputnext::input
