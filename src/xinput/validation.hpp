#pragma once

#include <inputnext/xinput_types.hpp>

#include <Windows.h>
#include <Xinput.h>

namespace inputnext::xinput {

[[nodiscard]] constexpr DWORD validate_indexed_pointer(const DWORD user_index,
    const void* const pointer) noexcept {
    return user_index >= XUSER_MAX_COUNT || pointer == nullptr ? ERROR_BAD_ARGUMENTS
                                                               : ERROR_SUCCESS;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): preserves the XInput entry-point order.
[[nodiscard]] constexpr DWORD validate_capabilities_query(const DWORD user_index,
    const DWORD flags,
    const void* const capabilities) noexcept {
    if (user_index >= XUSER_MAX_COUNT || (flags != 0U && flags != XINPUT_FLAG_GAMEPAD) ||
        capabilities == nullptr) {
        return ERROR_BAD_ARGUMENTS;
    }
    return ERROR_SUCCESS;
}

[[nodiscard]] constexpr DWORD validate_keystroke_query(const flavor version,
    const DWORD user_index,
    const XINPUT_KEYSTROKE* const keystroke) noexcept {
    if (version == flavor::v9_1_0) {
        return ERROR_NOT_SUPPORTED;
    }
    constexpr DWORD any_user_index = 0xFFU;
    return keystroke == nullptr || (user_index >= XUSER_MAX_COUNT && user_index != any_user_index)
               ? ERROR_BAD_ARGUMENTS
               : ERROR_SUCCESS;
}

[[nodiscard]] constexpr DWORD validate_audio_device_ids_query(const flavor version,
    const DWORD user_index,
    LPCWSTR const render_id,
    const UINT* const render_count,
    LPCWSTR const capture_id,
    const UINT* const capture_count) noexcept {
    if (version != flavor::v1_4) {
        return ERROR_NOT_SUPPORTED;
    }
    if (user_index >= XUSER_MAX_COUNT) {
        return ERROR_BAD_ARGUMENTS;
    }
    if (render_count == nullptr && capture_count == nullptr) {
        return ERROR_BAD_ARGUMENTS;
    }
    if ((render_id != nullptr && render_count == nullptr) ||
        (capture_id != nullptr && capture_count == nullptr)) {
        return ERROR_BAD_ARGUMENTS;
    }
    return ERROR_SUCCESS;
}

[[nodiscard]] constexpr DWORD validate_dsound_audio_device_guids_query(const flavor version,
    const DWORD user_index,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): preserves the XInput entry-point order.
    const GUID* const render_guid,
    const GUID* const capture_guid) noexcept {
    if (version == flavor::v1_4) {
        return ERROR_NOT_SUPPORTED;
    }
    if (user_index >= XUSER_MAX_COUNT || render_guid == nullptr || capture_guid == nullptr) {
        return ERROR_BAD_ARGUMENTS;
    }
    return ERROR_SUCCESS;
}

} // namespace inputnext::xinput
