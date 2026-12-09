#pragma once

#include "api.hpp"
#include "xinput/validation.hpp"
#include <inputnext/xinput_types.hpp>

#include <optional>

namespace inputnext::runtime_detail::xinput_argument_policy {

[[nodiscard]] constexpr std::optional<xinput::flavor> translate_flavor(
    const input_next_xinput_flavor flavor) noexcept {
    switch (flavor) {
    case INPUT_NEXT_FLAVOR_1_3:
        return xinput::flavor::v1_3;
    case INPUT_NEXT_FLAVOR_1_4:
        return xinput::flavor::v1_4;
    case INPUT_NEXT_FLAVOR_9_1_0:
        return xinput::flavor::v9_1_0;
    default:
        return std::nullopt;
    }
}

struct capabilities_arguments final {
    DWORD user_index;
    DWORD flags;
    XINPUT_CAPABILITIES* capabilities;
};

struct capabilities_ex_arguments final {
    DWORD user_index;
    DWORD flags;
    inputnext::xinput::capabilities_ex* capabilities;
};

struct keystroke_arguments final {
    input_next_xinput_flavor flavor;
    DWORD user_index;
    PXINPUT_KEYSTROKE keystroke;
};

struct capabilities_ex_facade_arguments final {
    DWORD version;
    DWORD user_index;
    DWORD flags;
    const void* capabilities;
};

struct audio_device_ids_arguments final {
    input_next_xinput_flavor flavor;
    DWORD user_index;
    LPCWSTR render_id;
    const UINT* render_count;
    LPCWSTR capture_id;
    const UINT* capture_count;
};

struct dsound_audio_device_guids_arguments final {
    input_next_xinput_flavor flavor;
    DWORD user_index;
    const GUID* render_guid;
    const GUID* capture_guid;
};

struct guide_wait_arguments final {
    DWORD user_index;
    const void* context;
};

[[nodiscard]] constexpr DWORD validate_get_state_arguments(const DWORD user_index,
    const XINPUT_STATE* const state) noexcept {
    return xinput::validate_indexed_pointer(user_index, state);
}

[[nodiscard]] constexpr DWORD validate_set_state_arguments(const DWORD user_index,
    const XINPUT_VIBRATION* const vibration) noexcept {
    return xinput::validate_indexed_pointer(user_index, vibration);
}

[[nodiscard]] constexpr DWORD validate_capabilities_arguments(
    const capabilities_arguments& arguments) noexcept {
    return xinput::validate_capabilities_query(arguments.user_index,
        arguments.flags,
        arguments.capabilities);
}

[[nodiscard]] constexpr DWORD validate_capabilities_ex_arguments(
    const capabilities_ex_arguments& arguments) noexcept {
    return xinput::validate_capabilities_query(arguments.user_index,
        arguments.flags,
        arguments.capabilities);
}

[[nodiscard]] constexpr DWORD validate_capabilities_ex_facade_arguments(
    const capabilities_ex_facade_arguments& arguments) noexcept {
    const auto common_status = xinput::validate_capabilities_query(arguments.user_index,
        arguments.flags,
        arguments.capabilities);
    if (common_status != ERROR_SUCCESS) {
        return common_status;
    }
    return arguments.version == 1U ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

[[nodiscard]] constexpr DWORD validate_battery_arguments(const DWORD user_index,
    const XINPUT_BATTERY_INFORMATION* const battery) noexcept {
    return xinput::validate_indexed_pointer(user_index, battery);
}

[[nodiscard]] constexpr DWORD validate_keystroke_arguments(
    const keystroke_arguments& arguments) noexcept {
    const auto flavor = translate_flavor(arguments.flavor);
    if (!flavor) {
        return ERROR_BAD_ARGUMENTS;
    }
    return xinput::validate_keystroke_query(*flavor, arguments.user_index, arguments.keystroke);
}

[[nodiscard]] constexpr DWORD validate_audio_device_ids_arguments(
    const audio_device_ids_arguments& arguments) noexcept {
    const auto flavor = translate_flavor(arguments.flavor);
    if (!flavor) {
        return ERROR_BAD_ARGUMENTS;
    }
    return xinput::validate_audio_device_ids_query(*flavor,
        arguments.user_index,
        arguments.render_id,
        arguments.render_count,
        arguments.capture_id,
        arguments.capture_count);
}

[[nodiscard]] constexpr DWORD validate_dsound_audio_device_guids_arguments(
    const dsound_audio_device_guids_arguments& arguments) noexcept {
    const auto flavor = translate_flavor(arguments.flavor);
    if (!flavor) {
        return ERROR_BAD_ARGUMENTS;
    }
    return xinput::validate_dsound_audio_device_guids_query(*flavor,
        arguments.user_index,
        arguments.render_guid,
        arguments.capture_guid);
}

[[nodiscard]] constexpr DWORD validate_guide_wait_arguments(
    const guide_wait_arguments& arguments) noexcept {
    return arguments.user_index >= XUSER_MAX_COUNT || arguments.context == nullptr
               ? ERROR_BAD_ARGUMENTS
               : ERROR_SUCCESS;
}

[[nodiscard]] constexpr DWORD validate_cancel_guide_wait_arguments(
    const DWORD user_index) noexcept {
    return user_index >= XUSER_MAX_COUNT ? ERROR_BAD_ARGUMENTS : ERROR_SUCCESS;
}

[[nodiscard]] constexpr DWORD validate_power_off_arguments(const DWORD user_index) noexcept {
    return user_index >= XUSER_MAX_COUNT ? ERROR_BAD_ARGUMENTS : ERROR_SUCCESS;
}

[[nodiscard]] constexpr DWORD validate_enable_arguments(
    [[maybe_unused]] const BOOL enabled) noexcept {
    return ERROR_SUCCESS;
}

} // namespace inputnext::runtime_detail::xinput_argument_policy
