#pragma once

#include "gameinput/input_profile.hpp"
#include <inputnext/device_metadata.hpp>

#include <cstdint>
#include <optional>
#include <span>

namespace inputnext::gameinput_detail {

struct input_version final {
    std::uint16_t major{};
    std::uint16_t minor{};
    std::uint16_t build{};
    std::uint16_t revision{};

    friend constexpr bool operator==(const input_version&, const input_version&) noexcept = default;
};

inline constexpr std::uint32_t gameinput_touchpad_button_label = 125U;

struct touchpad_surface_shape final {
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t max_contacts{};

    friend constexpr bool operator==(const touchpad_surface_shape&,
        const touchpad_surface_shape&) noexcept = default;
};

struct input_qualification_facts final {
    metadata_field<input_version> runtime_version{};
    metadata_field<std::uint16_t> vendor_id{};
    metadata_field<std::uint16_t> product_id{};
    bool gamepad_supported{};
    bool gyrometer_supported{};
    bool controller_button_supported{};
    bool touch_supported{};
    std::uint32_t button_count{};
    bool button_labels_complete{};
    std::span<const std::uint32_t> button_labels;
    std::uint32_t touch_surface_count{};
    std::optional<touchpad_surface_shape> touchpad_surface = std::nullopt;
    metadata_field<transport_metadata> transport{};
};

[[nodiscard]] bool matches_dualsense_usb(const input_qualification_facts& facts) noexcept;

// Qualify sensors independently of the descriptor required for touch and composite history.
[[nodiscard]] native_input_profile qualify_native_input(
    const input_qualification_facts& facts) noexcept;

} // namespace inputnext::gameinput_detail
