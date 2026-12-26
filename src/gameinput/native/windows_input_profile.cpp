#include "windows_input_profile.hpp"

#include "gameinput/input_profile.hpp"
#include "gameinput/input_qualification.hpp"
#include "metadata/windows/os_port.hpp"
#include <inputnext/device_metadata.hpp>

#include <GameInput.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <Windows.h>
#include <winver.h>

namespace inputnext::gameinput_detail {
namespace {

namespace gameinput = GameInput::v4;

static_assert(static_cast<std::uint32_t>(gameinput::GameInputLabelTouchpadButton) ==
              gameinput_touchpad_button_label);

template <typename T>
[[nodiscard]] metadata_field<T> available(T value) noexcept {
    return {.availability = metadata_availability::available, .value = value};
}

[[nodiscard]] std::optional<touchpad_surface_shape>
read_single_touchpad(gameinput::IGameInputDevice& device, std::uint32_t surface_count) noexcept {
    gameinput::GameInputTouchSurfaceInfo surface{};
    if (surface_count != 1U || FAILED(device.GetTouchSurfaceInfo(0U, &surface)) ||
        surface.type != gameinput::GameInputTouchSurfaceTypeTouchpad) {
        return std::nullopt;
    }
    return touchpad_surface_shape{
        .width = surface.padWidth,
        .height = surface.padHeight,
        .max_contacts = surface.maxContactCount,
    };
}

[[nodiscard]] input_qualification_facts device_facts(gameinput::IGameInputDevice& device,
    gameinput::GameInputKind supported,
    const metadata_field<input_version>& runtime_version) noexcept {
    const auto touch_surface_count = device.GetTouchSurfaceCount();
    return {.runtime_version = runtime_version,
        .vendor_id = available(device.GetVendorId()),
        .product_id = available(device.GetProductId()),
        .gamepad_supported = (supported & gameinput::GameInputKindGamepad) != 0U,
        .controller_button_supported = (supported & gameinput::GameInputKindControllerButton) != 0U,
        .touch_supported = (supported & gameinput::GameInputKindTouch) != 0U,
        .button_count = device.GetControllerButtonCount(),
        .button_labels = {},
        .touch_surface_count = touch_surface_count,
        .touchpad_surface = read_single_touchpad(device, touch_surface_count)};
}

} // namespace

metadata_field<input_version> loaded_input_runtime_version(HMODULE module) {
    std::vector<wchar_t> path(32768U);
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0U || length >= path.size()) {
        return {};
    }
    DWORD ignored{};
    const auto bytes = GetFileVersionInfoSizeW(path.data(), &ignored);
    constexpr DWORD maximum_version_bytes = 1024U * 1024U;
    if (bytes == 0U || bytes > maximum_version_bytes) {
        return {};
    }
    std::vector<std::byte> buffer(bytes);
    if (GetFileVersionInfoW(path.data(), 0U, bytes, buffer.data()) == FALSE) {
        return {};
    }
    VS_FIXEDFILEINFO* version{};
    UINT version_size{};
    if (VerQueryValueW(buffer.data(), L"\\", reinterpret_cast<void**>(&version), &version_size) ==
            FALSE ||
        version == nullptr || version_size < sizeof(VS_FIXEDFILEINFO) ||
        version->dwSignature != 0xFEEF04BDU) {
        return {};
    }
    return available(input_version{.major = HIWORD(version->dwFileVersionMS),
        .minor = LOWORD(version->dwFileVersionMS),
        .build = HIWORD(version->dwFileVersionLS),
        .revision = LOWORD(version->dwFileVersionLS)});
}

windows_input_description describe_windows_input(gameinput::IGameInputDevice& device,
    const metadata_field<input_version>& runtime_version,
    std::string_view pnp_path,
    bool capture_gyro) {
    constexpr std::size_t button_capacity = 64U;
    const auto supported = device.GetSupportedInput();
    auto facts = device_facts(device, supported, runtime_version);
    const bool can_qualify_touch =
        facts.button_count != 0U && facts.button_count <= button_capacity;
    if ((capture_gyro || can_qualify_touch) && !pnp_path.empty()) {
        const auto metadata = metadata_detail::make_system_windows_metadata_os();
        facts.transport = metadata->inspect_exact_pnp_interface(pnp_path).transport;
    }
    std::array<std::uint32_t, button_capacity> labels{};
    if (can_qualify_touch) {
        std::array<gameinput::GameInputLabel, button_capacity> native_labels{};
        const auto copied =
            device.GetControllerButtonLabels(facts.button_count, native_labels.data());
        const auto copied_count = std::min<std::size_t>(copied, labels.size());
        for (std::size_t index = 0U; index < copied_count; ++index) {
            labels[index] = static_cast<std::uint32_t>(native_labels[index]);
        }
        facts.button_labels_complete = copied == facts.button_count;
        facts.button_labels = std::span{labels.data(), copied_count};
    }
    windows_input_description result{};
    result.dualsense_usb = matches_dualsense_usb(facts);
    result.sensor_input_advertised = (supported & gameinput::GameInputKindSensors) != 0U;
    if (capture_gyro && result.dualsense_usb && result.sensor_input_advertised) {
        gameinput::GameInputSensorsInfo sensors{};
        if (device.GetSensorsInfo(&sensors)) {
            result.supported_sensors = static_cast<std::uint32_t>(sensors.supportedSensors);
            facts.gyrometer_supported = result.gyrometer_advertised();
        }
    }
    result.profile = qualify_native_input(facts);
    return result;
}

} // namespace inputnext::gameinput_detail
