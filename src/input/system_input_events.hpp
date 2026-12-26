#pragma once

#include "system_bindings.hpp"

#include <chrono>
#include <cstdint>

namespace inputnext::system_input {

inline constexpr std::int32_t maximum_move_delta{1920};
inline constexpr std::chrono::milliseconds motion_maximum_age{20};

enum class frame_kind : std::uint8_t {
    baseline,
    observation,
    retire,
    pointer_ready,
    pointer_lost,
    move,
    scroll,
    drag,
};

enum class held_update : std::uint8_t { unchanged, replace, drop_touch };
enum class wheel_axis : std::uint8_t { none, vertical, horizontal };
enum class drag_phase : std::uint8_t { none, begin, end, cancel };

struct frame final {
    frame_kind kind{};
    std::uint64_t generation{};
    std::uint64_t connection{};
    std::uint64_t observation_qpc{};
    std::uint64_t active{};
    std::uint64_t wheel_edges{};
    std::uint64_t tap_token{};
    std::int32_t dx{};
    std::int32_t dy{};
    std::int16_t scroll_steps{};
    held_update held{held_update::unchanged};
    input::system_binding_kind gesture{input::system_binding_kind::none};
    wheel_axis axis{wheel_axis::none};
    drag_phase drag{drag_phase::none};
};

[[nodiscard]] constexpr bool has_gesture(const frame& event) noexcept {
    return event.gesture != input::system_binding_kind::none;
}

[[nodiscard]] constexpr bool has_observation_effects(const frame& event) noexcept {
    return event.held != held_update::unchanged || event.wheel_edges != 0U || has_gesture(event);
}

[[nodiscard]] constexpr frame without_gesture(frame event) noexcept {
    event.gesture = input::system_binding_kind::none;
    event.tap_token = 0U;
    if (event.held == held_update::drop_touch) {
        event.observation_qpc = 0U;
    }
    return event;
}

[[nodiscard]] constexpr bool is_contact_action(const frame& event) noexcept {
    switch (event.kind) {
    case frame_kind::observation:
        return has_gesture(event);
    case frame_kind::move:
    case frame_kind::scroll:
        return true;
    case frame_kind::drag:
        return event.drag == drag_phase::begin;
    default:
        return false;
    }
}

[[nodiscard]] constexpr bool is_expendable(const frame& event) noexcept {
    if (event.kind == frame_kind::observation) {
        return event.held == held_update::unchanged;
    }
    return is_contact_action(event);
}

[[nodiscard]] constexpr bool is_motion(const frame& event) noexcept {
    return event.kind == frame_kind::move || event.kind == frame_kind::scroll;
}

[[nodiscard]] constexpr bool invalidates_contact_actions(const frame& event) noexcept {
    return event.kind == frame_kind::pointer_lost ||
           (event.kind == frame_kind::drag && event.drag == drag_phase::cancel);
}

// Implementations must keep submit and reset bounded and nonblocking. They run inline on
// GameInput callback paths as well as during runtime maintenance.
class input_sink {
public:
    input_sink() = default;
    virtual ~input_sink() = default;

    input_sink(const input_sink&) = delete;
    input_sink& operator=(const input_sink&) = delete;
    input_sink(input_sink&&) = delete;
    input_sink& operator=(input_sink&&) = delete;

    [[nodiscard]] virtual std::uint64_t grant() const noexcept = 0;
    virtual void submit(const frame& event) noexcept = 0;
    virtual void reset(std::uint64_t generation) noexcept = 0;
};

} // namespace inputnext::system_input
