#include "cases.hpp"

#include "../ms_xinput_capabilities_ex.hpp"
#include "abi_invoke.hpp"
#include "probe_types.hpp"

#include <Windows.h>
#include <Xinput.h>

#include <iostream>

namespace inputnext::xinput_diff_probe {
namespace {

using ms_capabilities_ex = inputnext::xinput_test::ms_xinput_capabilities_ex;

void run_common_contract_cases(const HMODULE module) {
    const FARPROC get_state = GetProcAddress(module, "XInputGetState");
    const FARPROC set_state = GetProcAddress(module, "XInputSetState");
    const FARPROC get_caps = GetProcAddress(module, "XInputGetCapabilities");

    using get_state_fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    using set_state_fn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
    using get_caps_fn = DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*);

    guarded_buffer<XINPUT_STATE> state_buf{};
    measure_guarded("get_state.bad_index", state_buf, [&] {
        return call_xinput<get_state_fn>(get_state, invalid_user_index, &state_buf.value);
    });
    emit_case("get_state.null_out",
        call_xinput<get_state_fn>(get_state, 0U, static_cast<XINPUT_STATE*>(nullptr)),
        "na",
        "na");

    XINPUT_VIBRATION vibration{};
    emit_case("set_state.bad_index",
        call_xinput<set_state_fn>(set_state, invalid_user_index, &vibration),
        "na",
        "na");
    emit_case("set_state.null_in",
        call_xinput<set_state_fn>(set_state, 0U, static_cast<XINPUT_VIBRATION*>(nullptr)),
        "na",
        "na");

    guarded_buffer<XINPUT_CAPABILITIES> caps_buf{};
    measure_guarded("get_caps.bad_index", caps_buf, [&] {
        return call_xinput<get_caps_fn>(get_caps,
            invalid_user_index,
            static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
            &caps_buf.value);
    });
    measure_guarded("get_caps.bad_index_bad_flags", caps_buf, [&] {
        return call_xinput<get_caps_fn>(get_caps, invalid_user_index, 2U, &caps_buf.value);
    });
    measure_guarded("get_caps.bad_flags", caps_buf, [&] {
        return call_xinput<get_caps_fn>(get_caps, 0U, 2U, &caps_buf.value);
    });
    emit_case("get_caps.bad_index_null",
        call_xinput<get_caps_fn>(get_caps,
            invalid_user_index,
            0U,
            static_cast<XINPUT_CAPABILITIES*>(nullptr)),
        "na",
        "na");
    emit_case("get_caps.flags_before_null",
        call_xinput<get_caps_fn>(get_caps, 0U, 2U, static_cast<XINPUT_CAPABILITIES*>(nullptr)),
        "na",
        "na");
    emit_case("get_caps.null_out",
        call_xinput<get_caps_fn>(get_caps, 0U, 0U, static_cast<XINPUT_CAPABILITIES*>(nullptr)),
        "na",
        "na");
}

void run_13_14_contract_cases(const HMODULE module) {
    const FARPROC get_battery = GetProcAddress(module, "XInputGetBatteryInformation");
    const FARPROC get_keystroke = GetProcAddress(module, "XInputGetKeystroke");
    const FARPROC get_state_ex = GetProcAddress(module, MAKEINTRESOURCEA(100U));
    const FARPROC wait_guide = GetProcAddress(module, MAKEINTRESOURCEA(101U));
    const FARPROC cancel_guide = GetProcAddress(module, MAKEINTRESOURCEA(102U));
    const FARPROC power_off = GetProcAddress(module, MAKEINTRESOURCEA(103U));

    using get_battery_fn = DWORD(WINAPI*)(DWORD, BYTE, XINPUT_BATTERY_INFORMATION*);
    using get_keystroke_fn = DWORD(WINAPI*)(DWORD, DWORD, PXINPUT_KEYSTROKE);
    using get_state_ex_fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    using wait_guide_fn = DWORD(WINAPI*)(DWORD, DWORD, LPVOID);
    using index_only_fn = DWORD(WINAPI*)(DWORD);

    guarded_buffer<XINPUT_BATTERY_INFORMATION> bat_buf{};
    measure_guarded("get_battery.bad_index", bat_buf, [&] {
        return call_xinput<get_battery_fn>(get_battery,
            invalid_user_index,
            static_cast<BYTE>(BATTERY_DEVTYPE_GAMEPAD),
            &bat_buf.value);
    });
    measure_guarded("get_battery.bad_index_unknown_type", bat_buf, [&] {
        return call_xinput<get_battery_fn>(get_battery,
            invalid_user_index,
            static_cast<BYTE>(0xFFU),
            &bat_buf.value);
    });
    emit_case("get_battery.null_out",
        call_xinput<get_battery_fn>(get_battery,
            0U,
            static_cast<BYTE>(BATTERY_DEVTYPE_GAMEPAD),
            static_cast<XINPUT_BATTERY_INFORMATION*>(nullptr)),
        "na",
        "na");

    guarded_buffer<XINPUT_KEYSTROKE> key_buf{};
    measure_guarded("get_keystroke.bad_index", key_buf, [&] {
        return call_xinput<get_keystroke_fn>(get_keystroke, invalid_user_index, 0U, &key_buf.value);
    });
    emit_case("get_keystroke.null_out",
        call_xinput<get_keystroke_fn>(get_keystroke,
            any_user_index,
            0U,
            static_cast<PXINPUT_KEYSTROKE>(nullptr)),
        "na",
        "na");
    emit_case("get_keystroke.bad_index_null",
        call_xinput<get_keystroke_fn>(get_keystroke,
            invalid_user_index,
            0U,
            static_cast<PXINPUT_KEYSTROKE>(nullptr)),
        "na",
        "na");

    guarded_buffer<XINPUT_STATE> state_ex_buf{};
    measure_guarded("ord100.bad_index", state_ex_buf, [&] {
        return call_xinput<get_state_ex_fn>(get_state_ex, invalid_user_index, &state_ex_buf.value);
    });
    emit_case("ord100.null_out",
        call_xinput<get_state_ex_fn>(get_state_ex, 0U, static_cast<XINPUT_STATE*>(nullptr)),
        "na",
        "na");

    int guide_sentinel = 1;
    emit_case("ord101.bad_index",
        call_xinput<wait_guide_fn>(wait_guide,
            invalid_user_index,
            0U,
            static_cast<LPVOID>(&guide_sentinel)),
        "na",
        "na");
    emit_case("ord101.null_ctx",
        call_xinput<wait_guide_fn>(wait_guide, 0U, 0U, static_cast<LPVOID>(nullptr)),
        "na",
        "na");
    emit_case("ord101.bad_index_null",
        call_xinput<wait_guide_fn>(wait_guide,
            invalid_user_index,
            0U,
            static_cast<LPVOID>(nullptr)),
        "na",
        "na");
    emit_case("ord102.bad_index",
        call_xinput<index_only_fn>(cancel_guide, invalid_user_index),
        "na",
        "na");
    emit_case("ord103.bad_index",
        call_xinput<index_only_fn>(power_off, invalid_user_index),
        "na",
        "na");
}

void run_14_only_contract_cases(const HMODULE module) {
    const FARPROC get_audio = GetProcAddress(module, "XInputGetAudioDeviceIds");
    const FARPROC get_caps_ex = GetProcAddress(module, MAKEINTRESOURCEA(108U));

    using get_audio_fn = DWORD(WINAPI*)(DWORD, LPWSTR, UINT*, LPWSTR, UINT*);
    using get_caps_ex_fn = DWORD(WINAPI*)(DWORD, DWORD, DWORD, void*);

    audio_probe_buffers audio_buffers{};
    constexpr UINT initial_audio_count = 8U;
    measure_audio_case("get_audio.bad_index",
        audio_buffers,
        initial_audio_count,
        [&](auto& buffers) {
            return call_xinput<get_audio_fn>(get_audio,
                invalid_user_index,
                buffers.render_buf.value.data(),
                &buffers.render_count.value,
                buffers.capture_buf.value.data(),
                &buffers.capture_count.value);
        });
    emit_case("get_audio.bad_index_all_null",
        call_xinput<get_audio_fn>(get_audio,
            invalid_user_index,
            static_cast<LPWSTR>(nullptr),
            static_cast<UINT*>(nullptr),
            static_cast<LPWSTR>(nullptr),
            static_cast<UINT*>(nullptr)),
        "na",
        "na");
    emit_case("get_audio.all_null_counts",
        call_xinput<get_audio_fn>(get_audio,
            0U,
            static_cast<LPWSTR>(nullptr),
            static_cast<UINT*>(nullptr),
            static_cast<LPWSTR>(nullptr),
            static_cast<UINT*>(nullptr)),
        "na",
        "na");

    measure_audio_case("get_audio.render_buf_no_count",
        audio_buffers,
        initial_audio_count,
        [&](auto& buffers) {
            return call_xinput<get_audio_fn>(get_audio,
                0U,
                buffers.render_buf.value.data(),
                static_cast<UINT*>(nullptr),
                buffers.capture_buf.value.data(),
                &buffers.capture_count.value);
        });
    measure_audio_case("get_audio.capture_buf_no_count",
        audio_buffers,
        initial_audio_count,
        [&](auto& buffers) {
            return call_xinput<get_audio_fn>(get_audio,
                0U,
                buffers.render_buf.value.data(),
                &buffers.render_count.value,
                buffers.capture_buf.value.data(),
                static_cast<UINT*>(nullptr));
        });

    guarded_buffer<ms_capabilities_ex> caps_ex_buf{};
    measure_guarded("ord108.bad_index_precedence", caps_ex_buf, [&] {
        return call_xinput<get_caps_ex_fn>(get_caps_ex,
            0U,
            invalid_user_index,
            2U,
            &caps_ex_buf.value);
    });
    measure_guarded("ord108.bad_flags_precedence", caps_ex_buf, [&] {
        return call_xinput<get_caps_ex_fn>(get_caps_ex, 0U, 0U, 2U, &caps_ex_buf.value);
    });
    emit_case("ord108.flags_null_precedence",
        call_xinput<get_caps_ex_fn>(get_caps_ex, 0U, 0U, 2U, static_cast<void*>(nullptr)),
        "na",
        "na");
    emit_case("ord108.null_out_precedence",
        call_xinput<get_caps_ex_fn>(get_caps_ex, 0U, 0U, 0U, static_cast<void*>(nullptr)),
        "na",
        "na");
    measure_guarded("ord108.bad_ver_0", caps_ex_buf, [&] {
        return call_xinput<get_caps_ex_fn>(get_caps_ex,
            0U,
            0U,
            static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
            &caps_ex_buf.value);
    });
    measure_guarded("ord108.bad_ver_2", caps_ex_buf, [&] {
        return call_xinput<get_caps_ex_fn>(get_caps_ex,
            2U,
            0U,
            static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
            &caps_ex_buf.value);
    });
    measure_guarded("ord108.v1_bad_index", caps_ex_buf, [&] {
        return call_xinput<get_caps_ex_fn>(get_caps_ex,
            1U,
            invalid_user_index,
            static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
            &caps_ex_buf.value);
    });
    measure_guarded("ord108.v1_bad_flags", caps_ex_buf, [&] {
        return call_xinput<get_caps_ex_fn>(get_caps_ex, 1U, 0U, 2U, &caps_ex_buf.value);
    });
    emit_case("ord108.v1_null_out",
        call_xinput<get_caps_ex_fn>(get_caps_ex,
            1U,
            0U,
            static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
            static_cast<void*>(nullptr)),
        "na",
        "na");
}

void run_dsound_contract_cases(const HMODULE module, const bool safe_null_dsound) {
    const FARPROC get_dsound = GetProcAddress(module, "XInputGetDSoundAudioDeviceGuids");
    using get_dsound_fn = DWORD(WINAPI*)(DWORD, GUID*, GUID*);

    guarded_buffer<GUID> render_buf{};
    guarded_buffer<GUID> capture_buf{};
    render_buf.fill_sentinel();
    capture_buf.fill_sentinel();
    const auto bad_idx = call_xinput<get_dsound_fn>(get_dsound,
        invalid_user_index,
        &render_buf.value,
        &capture_buf.value);
    emit_guid_pair_case("get_dsound.bad_index", bad_idx, render_buf, capture_buf);

    if (safe_null_dsound) {
        measure_guarded("get_dsound.bad_index_null_capture", render_buf, [&] {
            return call_xinput<get_dsound_fn>(get_dsound,
                invalid_user_index,
                &render_buf.value,
                static_cast<GUID*>(nullptr));
        });
        measure_guarded("get_dsound.null_capture", render_buf, [&] {
            return call_xinput<get_dsound_fn>(get_dsound,
                0U,
                &render_buf.value,
                static_cast<GUID*>(nullptr));
        });
        measure_guarded("get_dsound.null_render", capture_buf, [&] {
            return call_xinput<get_dsound_fn>(get_dsound,
                0U,
                static_cast<GUID*>(nullptr),
                &capture_buf.value);
        });
        emit_case("get_dsound.both_null",
            call_xinput<get_dsound_fn>(get_dsound,
                0U,
                static_cast<GUID*>(nullptr),
                static_cast<GUID*>(nullptr)),
            "na",
            "na");
    }
}

} // namespace

void run_contract_cases(const HMODULE module, const probe_options& options) {
    run_common_contract_cases(module);
    if (options.flavor == dll_flavor::v1_3 || options.flavor == dll_flavor::v1_4) {
        run_13_14_contract_cases(module);
    }
    if (options.flavor == dll_flavor::v1_4) {
        run_14_only_contract_cases(module);
    }
    if (options.flavor == dll_flavor::v1_3 || options.flavor == dll_flavor::v9_1_0) {
        run_dsound_contract_cases(module,
            options.safe_null_dsound || options.source == dll_source::directory);
    }

    std::cout << "contract_runtime_loaded="
              << (GetModuleHandleW(L"inputnext_runtime.dll") != nullptr ? 1 : 0) << '\n';

    if (options.flavor == dll_flavor::v1_3 || options.flavor == dll_flavor::v1_4) {
        const FARPROC enable_proc = GetProcAddress(module, "XInputEnable");
        using enable_fn = void(WINAPI*)(BOOL);
        emit_case("enable.true", call_xinput<enable_fn>(enable_proc, TRUE), "na", "na");
    }
}

} // namespace inputnext::xinput_diff_probe
