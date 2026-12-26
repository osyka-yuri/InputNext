#pragma once

#include "gameinput/reading_capture.hpp"

#include <GameInput.h>

#include <bit>
#include <cstdint>

namespace inputnext::gameinput_detail {

namespace gameinput = GameInput::v4;

inline constexpr std::uint32_t gyroscope_sensor_kind =
    static_cast<std::uint32_t>(gameinput::GameInputKindSensors);
inline constexpr std::uint32_t runtime_discrete_state_kinds =
    static_cast<std::uint32_t>(gameinput::GameInputKindGamepad) |
    static_cast<std::uint32_t>(gameinput::GameInputKindSystemButton) |
    static_cast<std::uint32_t>(gameinput::GameInputKindControllerButton) |
    static_cast<std::uint32_t>(gameinput::GameInputKindTouch);

[[nodiscard]] constexpr bool is_sensor_only_gyro_reading(const std::uint32_t input_kind) noexcept {
    return (input_kind & gyroscope_sensor_kind) != 0U &&
           (input_kind & runtime_discrete_state_kinds) == 0U;
}

[[nodiscard]] constexpr gameinput::GameInputKind reading_callback_kinds(
    const reading_capture capture) noexcept {
    auto kinds = static_cast<std::uint32_t>(gameinput::GameInputKindGamepad) |
                 static_cast<std::uint32_t>(gameinput::GameInputKindSystemButton);
    if (capture.touch_click) {
        kinds |= static_cast<std::uint32_t>(gameinput::GameInputKindControllerButton) |
                 static_cast<std::uint32_t>(gameinput::GameInputKindTouch);
    } else if (capture.pointer_contacts) {
        kinds |= static_cast<std::uint32_t>(gameinput::GameInputKindTouch);
    }
    if (capture.gyro) {
        kinds |= gyroscope_sensor_kind;
    }
    return std::bit_cast<gameinput::GameInputKind>(kinds);
}

} // namespace inputnext::gameinput_detail
