#include <GameInput.h>

#include "gyroscope_capture.hpp"

#include "gameinput/input_qualification.hpp"
#include "gameinput/native/windows_input_profile.hpp"
#include "report.hpp"
#include <inputnext/device_metadata.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string_view>
#include <utility>

namespace inputnext::input_qualification::diagnostic {
namespace gameinput = GameInput::v4;

void gyroscope_capture::release_reading::operator()(
    gameinput::IGameInputReading* reading) const noexcept {
    reading->Release();
}

bool gyroscope_capture::select_usb_device(gameinput::IGameInputDevice& device,
    const metadata_field<gameinput_detail::input_version>& runtime_version,
    std::string_view pnp_path) {
    const auto candidate =
        gameinput_detail::describe_windows_input(device, runtime_version, pnp_path, true);
    if (!candidate.dualsense_usb) {
        ++usb_unconfirmed_;
        return false;
    }
    description_ = candidate;
    return true;
}

void gyroscope_capture::poll(gameinput::IGameInput& input,
    gameinput::IGameInputDevice& device) noexcept {
    gameinput::IGameInputReading* reading{};
    const auto result = input.GetCurrentReading(gameinput::GameInputKindSensors, &device, &reading);
    std::unique_ptr<gameinput::IGameInputReading, release_reading> observed{reading};
    last_poll_hresult_ = static_cast<std::uint32_t>(result);
    ++polls_;
    if (result == gameinput::GAMEINPUT_E_READING_NOT_FOUND) {
        ++reading_not_found_;
        return;
    }
    if (FAILED(result) || observed == nullptr) {
        ++poll_errors_;
        return;
    }
    if (observed == last_reading_) {
        return;
    }
    last_reading_ = std::move(observed);

    gameinput::GameInputSensorsState state{};
    if (!last_reading_->GetSensorsState(&state)) {
        ++sensor_state_errors_;
        return;
    }
    ++sensor_states_;
    if (!description_.gyrometer_advertised()) {
        return;
    }

    const std::array values{
        state.angularVelocityInRadPerSecX,
        state.angularVelocityInRadPerSecY,
        state.angularVelocityInRadPerSecZ,
    };
    if (!std::ranges::all_of(values, [](float value) { return std::isfinite(value); })) {
        ++nonfinite_samples_;
        return;
    }
    if (finite_samples_ == 0U) {
        minimum_ = values;
        maximum_ = values;
    }
    ++finite_samples_;
    latest_ = values;
    for (std::size_t axis = 0U; axis < values.size(); ++axis) {
        minimum_[axis] = std::min(minimum_[axis], values[axis]);
        maximum_[axis] = std::max(maximum_[axis], values[axis]);
    }
}

void gyroscope_capture::write_json(std::ostream& output) const {
    const bool selected = description_.dualsense_usb;
    const auto* const sensor_input_advertised =
        description_.sensor_input_advertised ? "true" : "false";
    const auto* const gyro_capability = profile().gyro_capable ? "true" : "false";
    const auto* const gyro_advertised = description_.gyrometer_advertised() ? "true" : "false";
    output << R"({"usb_device_selected":)" << (selected ? "true" : "false")
           << R"(,"usb_unconfirmed_candidates":)" << usb_unconfirmed_
           << R"(,"runtime_gyro_capable":)" << (selected ? gyro_capability : "null")
           << R"(,"sensor_input_advertised":)" << (selected ? sensor_input_advertised : "null")
           << R"(,"supported_sensors":)";
    if (description_.supported_sensors.has_value()) {
        output << *description_.supported_sensors;
    } else {
        output << "null";
    }
    output << R"(,"gyrometer_advertised":)"
           << (description_.supported_sensors.has_value() ? gyro_advertised : "null")
           << R"(,"polls":)" << polls_ << R"(,"reading_not_found":)" << reading_not_found_
           << R"(,"poll_errors":)" << poll_errors_ << R"(,"last_poll_hresult":)";
    if (last_poll_hresult_.has_value()) {
        write_hex_json(output, *last_poll_hresult_);
    } else {
        output << "null";
    }
    output << R"(,"sensor_states":)" << sensor_states_ << R"(,"sensor_state_errors":)"
           << sensor_state_errors_ << R"(,"finite_samples":)" << finite_samples_
           << R"(,"nonfinite_samples":)" << nonfinite_samples_
           << R"(,"angular_velocity_rad_per_sec":)";
    if (finite_samples_ == 0U) {
        output << "null}";
        return;
    }

    constexpr std::array axes{'x', 'y', 'z'};
    output << '{';
    for (std::size_t axis = 0U; axis < axes.size(); ++axis) {
        if (axis != 0U) {
            output << ',';
        }
        output << '"' << axes[axis] << R"(":{"min":)" << minimum_[axis] << R"(,"max":)"
               << maximum_[axis] << R"(,"last":)" << latest_[axis] << '}';
    }
    output << "}}";
}

} // namespace inputnext::input_qualification::diagnostic
