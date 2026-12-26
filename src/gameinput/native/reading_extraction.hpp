#pragma once

#include "gameinput/native/port.hpp"
#include "gameinput/native/reading_callback_kinds.hpp"
#include "gameinput/native/touch_reading.hpp"
#include "gameinput/native/value_mapping.hpp"
#include "gameinput/reading_capture.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/gyro_velocity.hpp"

#include <GameInput.h>

#include <cstdint>
#include <optional>

namespace inputnext::gameinput_detail {

namespace gameinput = GameInput::v4;

namespace reading_detail {

template <typename Reading>
void capture_gyro_state(Reading& reading,
    const std::uint32_t input_kind,
    const reading_capture capture,
    reading_parts& result) noexcept {
    if (!capture.gyro || (input_kind & gyroscope_sensor_kind) == 0U) {
        return;
    }
    gameinput::GameInputSensorsState state{};
    if (!reading.GetSensorsState(&state)) {
        result.gyro_failed = true;
        return;
    }
    result.gyro = input::gyro_velocity{
        .x = state.angularVelocityInRadPerSecX,
        .y = state.angularVelocityInRadPerSecY,
        .z = state.angularVelocityInRadPerSecZ,
    };
}

[[nodiscard]] inline bool suppress_discrete_state(const std::uint32_t input_kind,
    const std::optional<native_reading_lane> lane,
    const reading_capture capture) noexcept {
    if (lane.has_value()) {
        return false;
    }
    if (is_sensor_only_gyro_reading(input_kind)) {
        return true;
    }
    constexpr auto legacy_kinds = static_cast<std::uint32_t>(gameinput::GameInputKindGamepad) |
                                  static_cast<std::uint32_t>(gameinput::GameInputKindSystemButton);
    return capture.pointer_contacts && !capture.touch_click && (input_kind & legacy_kinds) == 0U;
}

} // namespace reading_detail

// Callbacks can carry both lanes. A current reading extracts only its requested lane.
// Sample the observation clock immediately after the source timestamp.
template <typename Reading, typename ReadObservationQpc>
[[nodiscard]] reading_parts extract_reading_parts(Reading& reading,
    const native_input_profile& profile,
    const std::optional<native_reading_lane> lane,
    const reading_capture capture,
    ReadObservationQpc read_observation_qpc) noexcept {
    reading_parts result{};
    result.source_timestamp_us = reading.GetTimestamp();
    result.observation_qpc = read_observation_qpc();

    constexpr auto touch_kind = static_cast<std::uint32_t>(gameinput::GameInputKindTouch);
    // Avoid an extra GameInput call on the common path without contact or gyro capture.
    const auto input_kind = capture.pointer_contacts || capture.gyro
                                ? static_cast<std::uint32_t>(reading.GetInputKind())
                                : 0U;
    const bool includes_touch = (input_kind & touch_kind) != 0U;

    if (capture.pointer_contacts && includes_touch) {
        result.pointer_contacts = touch_reading_detail::read_surface_contacts(reading, profile);
    }

    reading_detail::capture_gyro_state(reading, input_kind, capture, result);
    if (reading_detail::suppress_discrete_state(input_kind, lane, capture)) {
        return result;
    }

    if (lane != native_reading_lane::system_button) {
        gameinput::GameInputGamepadState state{};
        if (reading.GetGamepadState(&state)) {
            result.pad = map_gamepad_state(state);
        } else if (capture.gyro && (input_kind & static_cast<std::uint32_t>(
                                                     gameinput::GameInputKindGamepad)) != 0U) {
            // A failed advertised pad read can hide the release that rearms gyro activation.
            result.gyro_failed = true;
        }
        if (capture.touch_click) {
            const auto* const pointer_contacts =
                result.pointer_contacts.has_value() ? &*result.pointer_contacts : nullptr;
            result.touch = read_touch_observation(reading, profile, pointer_contacts);
        }
    }

    if (lane != native_reading_lane::gamepad) {
        gameinput::GameInputSystemButtons buttons{};
        if (reading.GetSystemButtonState(&buttons)) {
            result.guide = (buttons & gameinput::GameInputSystemButtonGuide) != 0;
        }
    }
    return result;
}

} // namespace inputnext::gameinput_detail
