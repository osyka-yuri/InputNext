#include "controlled_runtime.hpp"

#include "../ms_xinput_capabilities_ex.hpp"
#include "abi_invoke.hpp"
#include "probe_types.hpp"

#include <Windows.h>
#include <Xinput.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace inputnext::xinput_diff_probe {
namespace {

using ms_capabilities_ex = inputnext::xinput_test::ms_xinput_capabilities_ex;

void require_stack_cleanup(const invocation_outcome& outcome,
    [[maybe_unused]] const std::int32_t expected_x86_bytes,
    const std::string_view call_name) {
#ifdef _M_IX86
    const std::int32_t expected = expected_x86_bytes;
#else
    const std::int32_t expected = 0;
#endif
    if (outcome.stack_cleanup_bytes != expected) {
        throw std::runtime_error(
            "unexpected stack cleanup for connected call: " + std::string{call_name});
    }
}

[[nodiscard]] bool has_expected_gamepad_state(const XINPUT_STATE& state) noexcept {
    return state.Gamepad.wButtons == XINPUT_GAMEPAD_A && state.Gamepad.bLeftTrigger == 63U &&
           state.Gamepad.bRightTrigger == 191U && state.Gamepad.sThumbLX == 8191 &&
           state.Gamepad.sThumbLY == -8192 && state.Gamepad.sThumbRX == -8192 &&
           state.Gamepad.sThumbRY == 8191;
}

[[nodiscard]] bool wait_for_connected_state(const FARPROC get_state,
    guarded_buffer<XINPUT_STATE>& state_buf) {
    using get_state_fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (std::chrono::steady_clock::now() < deadline) {
        state_buf.fill_sentinel();
        const auto outcome = call_xinput<get_state_fn>(get_state, 0U, &state_buf.value);
        require_stack_cleanup(outcome, 8, "XInputGetState");
        if (state_buf.classify_guards() != "intact") {
            throw std::runtime_error("XInputGetState corrupted guard bytes during connect wait");
        }
        if (outcome.status == ERROR_SUCCESS && state_buf.value.dwPacketNumber != 0U &&
            state_buf.value.dwPacketNumber != 0xA5A5A5A5U) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return false;
}

[[nodiscard]] bool wait_for_disconnected_slot(const FARPROC get_state) {
    using get_state_fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    guarded_buffer<XINPUT_STATE> state_buf{};
    while (std::chrono::steady_clock::now() < deadline) {
        state_buf.fill_sentinel();
        const auto outcome = call_xinput<get_state_fn>(get_state, 0U, &state_buf.value);
        require_stack_cleanup(outcome, 8, "XInputGetState");
        if (state_buf.classify_guards() != "intact") {
            throw std::runtime_error("XInputGetState corrupted guard bytes during disconnect wait");
        }
        if (outcome.status == ERROR_DEVICE_NOT_CONNECTED) {
            if (state_buf.classify_buffer() != "untouched") {
                throw std::runtime_error("disconnected XInputGetState modified sentinel buffer");
            }
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return false;
}

[[nodiscard]] bool has_expected_capabilities(const XINPUT_CAPABILITIES& caps,
    const WORD expected_flags) noexcept {
    return caps.Type == XINPUT_DEVTYPE_GAMEPAD && caps.SubType == XINPUT_DEVSUBTYPE_GAMEPAD &&
           caps.Flags == expected_flags && caps.Gamepad.wButtons == 0xF3FFU &&
           caps.Gamepad.bLeftTrigger == 255U && caps.Gamepad.bRightTrigger == 255U &&
           caps.Gamepad.sThumbLX == static_cast<SHORT>(-32768) &&
           caps.Gamepad.sThumbLY == static_cast<SHORT>(-32768) &&
           caps.Gamepad.sThumbRX == static_cast<SHORT>(-32768) &&
           caps.Gamepad.sThumbRY == static_cast<SHORT>(-32768) &&
           caps.Vibration.wLeftMotorSpeed == 65535U && caps.Vibration.wRightMotorSpeed == 65535U;
}

void verify_connected_capabilities(const HMODULE module, const dll_flavor flavor) {
    const FARPROC get_caps = GetProcAddress(module, "XInputGetCapabilities");
    using get_caps_fn = DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*);

    guarded_buffer<XINPUT_CAPABILITIES> caps_buf{};
    caps_buf.fill_sentinel();
    const auto outcome = call_xinput<get_caps_fn>(get_caps,
        0U,
        static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
        &caps_buf.value);
    require_stack_cleanup(outcome, 12, "XInputGetCapabilities");
    if (outcome.status != ERROR_SUCCESS || caps_buf.classify_guards() != "intact") {
        throw std::runtime_error("connected capability read failed during disconnect exercise");
    }
    const WORD expected_flags =
        flavor == dll_flavor::v9_1_0 ? 0U : static_cast<WORD>(XINPUT_CAPS_FFB_SUPPORTED);
    if (!has_expected_capabilities(caps_buf.value, expected_flags)) {
        throw std::runtime_error(
            "unexpected XInputGetCapabilities payload from controlled runtime");
    }
}

void verify_connected_outputs_and_enable(const HMODULE module, const dll_flavor flavor) {
    const FARPROC set_state = GetProcAddress(module, "XInputSetState");
    using set_state_fn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
    XINPUT_VIBRATION vibration{};
    const auto set_outcome = call_xinput<set_state_fn>(set_state, 0U, &vibration);
    require_stack_cleanup(set_outcome, 8, "XInputSetState");
    if (set_outcome.status != ERROR_SUCCESS) {
        throw std::runtime_error("connected XInputSetState failed during disconnect exercise");
    }

    if (flavor == dll_flavor::v1_3 || flavor == dll_flavor::v1_4) {
        const FARPROC enable_proc = GetProcAddress(module, "XInputEnable");
        using enable_fn = void(WINAPI*)(BOOL);
        const auto enable_outcome = call_xinput<enable_fn>(enable_proc, TRUE);
        require_stack_cleanup(enable_outcome, 4, "XInputEnable");
    }
}

void verify_connected_13_14_queries(const HMODULE module) {
    const FARPROC get_battery = GetProcAddress(module, "XInputGetBatteryInformation");
    using get_battery_fn = DWORD(WINAPI*)(DWORD, BYTE, XINPUT_BATTERY_INFORMATION*);
    guarded_buffer<XINPUT_BATTERY_INFORMATION> battery_buf{};
    battery_buf.fill_sentinel();
    const auto battery_outcome = call_xinput<get_battery_fn>(get_battery,
        0U,
        static_cast<BYTE>(BATTERY_DEVTYPE_GAMEPAD),
        &battery_buf.value);
    require_stack_cleanup(battery_outcome, 12, "XInputGetBatteryInformation");
    if (battery_outcome.status != ERROR_SUCCESS || battery_buf.classify_guards() != "intact" ||
        battery_buf.value.BatteryType != BATTERY_TYPE_UNKNOWN ||
        battery_buf.value.BatteryLevel != BATTERY_LEVEL_EMPTY) {
        throw std::runtime_error(
            "unexpected XInputGetBatteryInformation payload from controlled runtime");
    }

    const FARPROC get_state_ex = GetProcAddress(module, MAKEINTRESOURCEA(100U));
    using get_state_ex_fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    guarded_buffer<XINPUT_STATE> state_ex_buf{};
    state_ex_buf.fill_sentinel();
    const auto state_ex_outcome =
        call_xinput<get_state_ex_fn>(get_state_ex, 0U, &state_ex_buf.value);
    require_stack_cleanup(state_ex_outcome, 8, "ord100");
    if (state_ex_outcome.status != ERROR_SUCCESS || state_ex_buf.classify_guards() != "intact" ||
        !has_expected_gamepad_state(state_ex_buf.value)) {
        throw std::runtime_error("unexpected ord100 payload from controlled runtime");
    }

    const FARPROC get_keystroke = GetProcAddress(module, "XInputGetKeystroke");
    using get_keystroke_fn = DWORD(WINAPI*)(DWORD, DWORD, PXINPUT_KEYSTROKE);
    guarded_buffer<XINPUT_KEYSTROKE> keystroke_buf{};
    keystroke_buf.fill_sentinel();
    const auto keystroke_outcome =
        call_xinput<get_keystroke_fn>(get_keystroke, 0U, 0U, &keystroke_buf.value);
    require_stack_cleanup(keystroke_outcome, 12, "XInputGetKeystroke");
    if (keystroke_outcome.status != ERROR_EMPTY || keystroke_buf.classify_guards() != "intact" ||
        keystroke_buf.classify_buffer() != "untouched") {
        throw std::runtime_error("unexpected XInputGetKeystroke outcome from controlled runtime");
    }
}

void verify_connected_dsound(const HMODULE module) {
    const FARPROC get_dsound = GetProcAddress(module, "XInputGetDSoundAudioDeviceGuids");
    using get_dsound_fn = DWORD(WINAPI*)(DWORD, GUID*, GUID*);
    guarded_buffer<GUID> render_guid{};
    guarded_buffer<GUID> capture_guid{};
    render_guid.fill_sentinel();
    capture_guid.fill_sentinel();
    const auto outcome =
        call_xinput<get_dsound_fn>(get_dsound, 0U, &render_guid.value, &capture_guid.value);
    require_stack_cleanup(outcome, 12, "XInputGetDSoundAudioDeviceGuids");
    if (outcome.status != ERROR_SUCCESS || render_guid.classify_guards() != "intact" ||
        capture_guid.classify_guards() != "intact" || render_guid.classify_buffer() != "zeroed" ||
        capture_guid.classify_buffer() != "zeroed") {
        throw std::runtime_error(
            "unexpected XInputGetDSoundAudioDeviceGuids outcome from controlled runtime");
    }
}

void verify_connected_14_queries(const HMODULE module) {
    const FARPROC get_audio = GetProcAddress(module, "XInputGetAudioDeviceIds");
    using get_audio_fn = DWORD(WINAPI*)(DWORD, LPWSTR, UINT*, LPWSTR, UINT*);
    audio_probe_buffers audio_buffers{};
    audio_buffers.reset_for_call(8U);
    const auto audio_outcome = call_xinput<get_audio_fn>(get_audio,
        0U,
        audio_buffers.render_buf.value.data(),
        &audio_buffers.render_count.value,
        audio_buffers.capture_buf.value.data(),
        &audio_buffers.capture_count.value);
    require_stack_cleanup(audio_outcome, 20, "XInputGetAudioDeviceIds");
    if (audio_outcome.status != ERROR_SUCCESS || audio_buffers.classify_guards() != "intact" ||
        audio_buffers.render_count.value != 0U || audio_buffers.capture_count.value != 0U ||
        audio_buffers.render_buf.value[0U] != L'\0' ||
        audio_buffers.capture_buf.value[0U] != L'\0') {
        throw std::runtime_error(
            "unexpected XInputGetAudioDeviceIds outcome from controlled runtime");
    }

    const FARPROC get_caps_ex = GetProcAddress(module, MAKEINTRESOURCEA(108U));
    using get_caps_ex_fn = DWORD(WINAPI*)(DWORD, DWORD, DWORD, void*);
    guarded_buffer<ms_capabilities_ex> caps_ex_buf{};
    caps_ex_buf.fill_sentinel();
    const auto caps_ex_outcome = call_xinput<get_caps_ex_fn>(get_caps_ex,
        1U,
        0U,
        static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
        &caps_ex_buf.value);
    require_stack_cleanup(caps_ex_outcome, 16, "ord108");
    if (caps_ex_outcome.status != ERROR_SUCCESS || caps_ex_buf.classify_guards() != "intact" ||
        !has_expected_capabilities(caps_ex_buf.value.Capabilities, XINPUT_CAPS_FFB_SUPPORTED) ||
        caps_ex_buf.value.VendorId != 0x045EU || caps_ex_buf.value.ProductId != 0x02FDU ||
        caps_ex_buf.value.RevisionVersion != 0U || caps_ex_buf.value.reserved_a4 != 0U) {
        throw std::runtime_error("unexpected ord108 payload from controlled runtime");
    }
    static_assert(offsetof(ms_capabilities_ex, RevisionVersion) + sizeof(WORD) == 0x1aU);
    static_assert(offsetof(ms_capabilities_ex, reserved_a4) == 0x1cU);
    std::array<unsigned char, sizeof(ms_capabilities_ex)> raw_caps_ex{};
    std::memcpy(raw_caps_ex.data(), &caps_ex_buf.value, sizeof(raw_caps_ex));
    if (raw_caps_ex[0x1aU] != 0U || raw_caps_ex[0x1bU] != 0U) {
        throw std::runtime_error("ord108 did not zero padding bytes before reserved_a4");
    }
}

} // namespace

bool is_controlled_runtime_ready() noexcept {
    const HMODULE runtime_module = GetModuleHandleW(L"inputnext_runtime.dll");
    if (runtime_module == nullptr) {
        return false;
    }
    using ready_fn = BOOL(__cdecl*)() noexcept;
    const auto ready_proc = reinterpret_cast<ready_fn>(
        GetProcAddress(runtime_module, "inputnext_controlled_runtime_is_ready"));
    return ready_proc != nullptr && ready_proc() != FALSE;
}

void exercise_controlled_disconnect(const HMODULE module, const dll_flavor flavor) {
    const FARPROC get_state = GetProcAddress(module, "XInputGetState");
    using get_state_fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

    for (DWORD slot = 0U; slot < invalid_user_index; ++slot) {
        guarded_buffer<XINPUT_STATE> initial_state_buf{};
        initial_state_buf.fill_sentinel();
        const auto outcome = call_xinput<get_state_fn>(get_state, slot, &initial_state_buf.value);
        require_stack_cleanup(outcome, 8, "XInputGetState");
        if (outcome.status != ERROR_DEVICE_NOT_CONNECTED ||
            initial_state_buf.classify_guards() != "intact" ||
            initial_state_buf.classify_buffer() != "untouched") {
            throw std::runtime_error(
                "controlled runtime started with an unexpectedly connected XInput slot");
        }
    }

    const HMODULE runtime_module = GetModuleHandleW(L"inputnext_runtime.dll");
    if (runtime_module == nullptr) {
        throw std::runtime_error("controlled disconnect requires loaded inputnext_runtime.dll");
    }
    using control_fn = BOOL(__cdecl*)() noexcept;
    const auto connect_proc = reinterpret_cast<control_fn>(
        GetProcAddress(runtime_module, "inputnext_controlled_runtime_connect_device"));
    const auto disconnect_proc = reinterpret_cast<control_fn>(
        GetProcAddress(runtime_module, "inputnext_controlled_runtime_disconnect_device"));
    if (!is_controlled_runtime_ready() || connect_proc == nullptr || disconnect_proc == nullptr) {
        throw std::runtime_error("loaded runtime is not a ready controlled runtime fixture");
    }

    guarded_buffer<XINPUT_STATE> connected_state_buf{};
    if (connect_proc() == FALSE || !wait_for_connected_state(get_state, connected_state_buf)) {
        throw std::runtime_error("timed out waiting for controlled device connection");
    }
    if (!has_expected_gamepad_state(connected_state_buf.value)) {
        throw std::runtime_error("unexpected XInputGetState payload from controlled runtime");
    }

    verify_connected_capabilities(module, flavor);
    verify_connected_outputs_and_enable(module, flavor);
    if (flavor == dll_flavor::v1_3 || flavor == dll_flavor::v1_4) {
        verify_connected_13_14_queries(module);
    }
    if (flavor == dll_flavor::v1_3 || flavor == dll_flavor::v9_1_0) {
        verify_connected_dsound(module);
    }
    if (flavor == dll_flavor::v1_4) {
        verify_connected_14_queries(module);
    }

    if (disconnect_proc() == FALSE || !wait_for_disconnected_slot(get_state)) {
        throw std::runtime_error("timed out waiting for controlled device disconnection");
    }
}

void shutdown_controlled_runtime() noexcept {
    const HMODULE runtime_module = GetModuleHandleW(L"inputnext_runtime.dll");
    if (runtime_module == nullptr) {
        return;
    }
    using shutdown_fn = void(__cdecl*)() noexcept;
    const auto shutdown_proc = reinterpret_cast<shutdown_fn>(
        GetProcAddress(runtime_module, "inputnext_controlled_runtime_shutdown"));
    if (shutdown_proc != nullptr) {
        shutdown_proc();
    }
}

} // namespace inputnext::xinput_diff_probe
