#pragma once

#include "gameinput/input_profile.hpp"
#include "gameinput/input_qualification.hpp"
#include <inputnext/device_metadata.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

#include <GameInput.h>
#include <Windows.h>

namespace inputnext::gameinput_detail {

[[nodiscard]] metadata_field<input_version> loaded_input_runtime_version(HMODULE module);

// The diagnostic also reports the raw sensor flags when the device does not qualify.
struct windows_input_description final {
    native_input_profile profile{};
    bool dualsense_usb{};
    bool sensor_input_advertised{};
    std::optional<std::uint32_t> supported_sensors;

    [[nodiscard]] bool gyrometer_advertised() const noexcept {
        constexpr auto mask = static_cast<std::uint32_t>(GameInput::v4::GameInputSensorsGyrometer);
        return (supported_sensors.value_or(0U) & mask) != 0U;
    }
};

// Runs on the maintenance thread. No OS query or descriptor allocation is allowed in a callback.
[[nodiscard]] windows_input_description describe_windows_input(
    GameInput::v4::IGameInputDevice& device,
    const metadata_field<input_version>& runtime_version,
    std::string_view pnp_path,
    bool capture_gyro);

} // namespace inputnext::gameinput_detail
