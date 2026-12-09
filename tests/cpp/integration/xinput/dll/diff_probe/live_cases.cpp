#include "cases.hpp"

#include "../ms_xinput_capabilities_ex.hpp"
#include "abi_invoke.hpp"
#include "controlled_runtime.hpp"
#include "module_identity.hpp"
#include "probe_types.hpp"

#include <Windows.h>
#include <Xinput.h>

#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace inputnext::xinput_diff_probe {
namespace {

using ms_capabilities_ex = inputnext::xinput_test::ms_xinput_capabilities_ex;

struct slot_inventory final {
    std::optional<DWORD> first_disconnected;
    std::vector<DWORD> connected;
};

[[nodiscard]] slot_inventory inspect_slots(const FARPROC get_state_proc) {
    slot_inventory inventory{};
    for (DWORD slot = 0U; slot < invalid_user_index; ++slot) {
        XINPUT_STATE state{};
        const auto outcome =
            call_xinput<DWORD(WINAPI*)(DWORD, XINPUT_STATE*)>(get_state_proc, slot, &state);
        if (outcome.status == ERROR_SUCCESS) {
            inventory.connected.push_back(slot);
        } else if (outcome.status == ERROR_DEVICE_NOT_CONNECTED) {
            if (!inventory.first_disconnected) {
                inventory.first_disconnected = slot;
            }
        } else {
            throw std::runtime_error("unexpected XInputGetState status on slot " +
                                     std::to_string(slot) + ": " + std::to_string(outcome.status));
        }
    }
    return inventory;
}

void run_disconnected_common_cases(const HMODULE module, const DWORD disconnected_slot) {
    const FARPROC get_state = GetProcAddress(module, "XInputGetState");
    const FARPROC set_state = GetProcAddress(module, "XInputSetState");
    const FARPROC get_caps = GetProcAddress(module, "XInputGetCapabilities");

    using get_state_fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    using set_state_fn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
    using get_caps_fn = DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*);

    guarded_buffer<XINPUT_STATE> state_buf{};
    measure_guarded("get_state.disconn", state_buf, [&] {
        return call_xinput<get_state_fn>(get_state, disconnected_slot, &state_buf.value);
    });

    XINPUT_VIBRATION vibration{};
    emit_case("set_state.disconn",
        call_xinput<set_state_fn>(set_state, disconnected_slot, &vibration),
        "na",
        "na");

    guarded_buffer<XINPUT_CAPABILITIES> caps_buf{};
    measure_guarded("get_caps.disconn", caps_buf, [&] {
        return call_xinput<get_caps_fn>(get_caps, disconnected_slot, 0U, &caps_buf.value);
    });
    measure_guarded("get_caps.disconn_gamepad", caps_buf, [&] {
        return call_xinput<get_caps_fn>(get_caps,
            disconnected_slot,
            static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
            &caps_buf.value);
    });
}

void run_disconnected_13_14_cases(const HMODULE module,
    const DWORD disconnected_slot,
    const bool has_no_connected_devices) {
    const FARPROC get_battery = GetProcAddress(module, "XInputGetBatteryInformation");
    const FARPROC get_keystroke = GetProcAddress(module, "XInputGetKeystroke");
    const FARPROC get_state_ex = GetProcAddress(module, MAKEINTRESOURCEA(100U));

    using get_battery_fn = DWORD(WINAPI*)(DWORD, BYTE, XINPUT_BATTERY_INFORMATION*);
    using get_keystroke_fn = DWORD(WINAPI*)(DWORD, DWORD, PXINPUT_KEYSTROKE);
    using get_state_ex_fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

    guarded_buffer<XINPUT_BATTERY_INFORMATION> bat_buf{};
    measure_guarded("get_battery.disconn_gamepad", bat_buf, [&] {
        return call_xinput<get_battery_fn>(get_battery,
            disconnected_slot,
            static_cast<BYTE>(BATTERY_DEVTYPE_GAMEPAD),
            &bat_buf.value);
    });
    measure_guarded("get_battery.disconn_headset", bat_buf, [&] {
        return call_xinput<get_battery_fn>(get_battery,
            disconnected_slot,
            static_cast<BYTE>(BATTERY_DEVTYPE_HEADSET),
            &bat_buf.value);
    });
    measure_guarded("get_battery.disconn_unknown_type", bat_buf, [&] {
        return call_xinput<get_battery_fn>(get_battery,
            disconnected_slot,
            static_cast<BYTE>(0xFFU),
            &bat_buf.value);
    });

    guarded_buffer<XINPUT_KEYSTROKE> key_buf{};
    measure_guarded("get_keystroke.disconn", key_buf, [&] {
        return call_xinput<get_keystroke_fn>(get_keystroke, disconnected_slot, 0U, &key_buf.value);
    });
    if (has_no_connected_devices) {
        measure_guarded("get_keystroke.any_no_devices", key_buf, [&] {
            return call_xinput<get_keystroke_fn>(get_keystroke, any_user_index, 0U, &key_buf.value);
        });
    }

    guarded_buffer<XINPUT_STATE> state_ex_buf{};
    measure_guarded("ord100.disconn", state_ex_buf, [&] {
        return call_xinput<get_state_ex_fn>(get_state_ex, disconnected_slot, &state_ex_buf.value);
    });
}

void run_disconnected_14_cases(const HMODULE module, const DWORD disconnected_slot) {
    const FARPROC get_audio = GetProcAddress(module, "XInputGetAudioDeviceIds");
    const FARPROC get_caps_ex = GetProcAddress(module, MAKEINTRESOURCEA(108U));

    using get_audio_fn = DWORD(WINAPI*)(DWORD, LPWSTR, UINT*, LPWSTR, UINT*);
    using get_caps_ex_fn = DWORD(WINAPI*)(DWORD, DWORD, DWORD, void*);

    audio_probe_buffers audio_buffers{};
    constexpr UINT initial_audio_count = 8U;
    measure_audio_case("get_audio.disconn", audio_buffers, initial_audio_count, [&](auto& buffers) {
        return call_xinput<get_audio_fn>(get_audio,
            disconnected_slot,
            buffers.render_buf.value.data(),
            &buffers.render_count.value,
            buffers.capture_buf.value.data(),
            &buffers.capture_count.value);
    });

    guarded_buffer<ms_capabilities_ex> caps_ex_buf{};
    measure_guarded("ord108.v1_disconn", caps_ex_buf, [&] {
        return call_xinput<get_caps_ex_fn>(get_caps_ex,
            1U,
            disconnected_slot,
            0U,
            &caps_ex_buf.value);
    });
}

void run_disconnected_dsound_cases(const HMODULE module, const DWORD disconnected_slot) {
    const FARPROC get_dsound = GetProcAddress(module, "XInputGetDSoundAudioDeviceGuids");
    using get_dsound_fn = DWORD(WINAPI*)(DWORD, GUID*, GUID*);

    guarded_buffer<GUID> render_buf{};
    guarded_buffer<GUID> capture_buf{};
    render_buf.fill_sentinel();
    capture_buf.fill_sentinel();
    const auto disconn = call_xinput<get_dsound_fn>(get_dsound,
        disconnected_slot,
        &render_buf.value,
        &capture_buf.value);
    emit_guid_pair_case("get_dsound.disconn", disconn, render_buf, capture_buf);
}

void emit_hardware_cases(const HMODULE module,
    const dll_flavor flavor,
    const std::span<const DWORD> connected_slots) {
    const FARPROC get_caps = GetProcAddress(module, "XInputGetCapabilities");
    using get_caps_fn = DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*);

    for (const DWORD slot : connected_slots) {
        guarded_buffer<XINPUT_CAPABILITIES> caps_buf{};
        caps_buf.fill_sentinel();
        const auto caps_outcome = call_xinput<get_caps_fn>(get_caps,
            slot,
            static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
            &caps_buf.value);
        std::cout << "hw." << slot << ".caps=status:" << caps_outcome.status
                  << ",stack:" << caps_outcome.stack_cleanup_bytes
                  << ",guards:" << caps_buf.classify_guards()
                  << ",type:" << static_cast<unsigned>(caps_buf.value.Type)
                  << ",subtype:" << static_cast<unsigned>(caps_buf.value.SubType)
                  << ",flags:" << caps_buf.value.Flags
                  << ",buttons:" << caps_buf.value.Gamepad.wButtons
                  << ",lt:" << static_cast<unsigned>(caps_buf.value.Gamepad.bLeftTrigger)
                  << ",rt:" << static_cast<unsigned>(caps_buf.value.Gamepad.bRightTrigger)
                  << ",lx:" << caps_buf.value.Gamepad.sThumbLX
                  << ",ly:" << caps_buf.value.Gamepad.sThumbLY
                  << ",rx:" << caps_buf.value.Gamepad.sThumbRX
                  << ",ry:" << caps_buf.value.Gamepad.sThumbRY
                  << ",lmotor:" << caps_buf.value.Vibration.wLeftMotorSpeed
                  << ",rmotor:" << caps_buf.value.Vibration.wRightMotorSpeed << '\n';

        if (flavor == dll_flavor::v1_4) {
            const FARPROC get_caps_ex = GetProcAddress(module, MAKEINTRESOURCEA(108U));
            using get_caps_ex_fn = DWORD(WINAPI*)(DWORD, DWORD, DWORD, void*);
            guarded_buffer<ms_capabilities_ex> caps_ex{};
            caps_ex.fill_sentinel();
            const auto caps_ex_outcome = call_xinput<get_caps_ex_fn>(get_caps_ex,
                1U,
                slot,
                static_cast<DWORD>(XINPUT_FLAG_GAMEPAD),
                &caps_ex.value);
            std::cout << "hw." << slot << ".ord108=status:" << caps_ex_outcome.status
                      << ",stack:" << caps_ex_outcome.stack_cleanup_bytes
                      << ",guards:" << caps_ex.classify_guards()
                      << ",type:" << static_cast<unsigned>(caps_ex.value.Capabilities.Type)
                      << ",subtype:" << static_cast<unsigned>(caps_ex.value.Capabilities.SubType)
                      << ",flags:" << caps_ex.value.Capabilities.Flags
                      << ",buttons:" << caps_ex.value.Capabilities.Gamepad.wButtons
                      << ",vid:" << caps_ex.value.VendorId << ",pid:" << caps_ex.value.ProductId
                      << ",rev:" << caps_ex.value.RevisionVersion
                      << ",a4:" << caps_ex.value.reserved_a4 << '\n';
        }
        if (flavor == dll_flavor::v1_3 || flavor == dll_flavor::v1_4) {
            const FARPROC get_battery = GetProcAddress(module, "XInputGetBatteryInformation");
            using get_battery_fn = DWORD(WINAPI*)(DWORD, BYTE, XINPUT_BATTERY_INFORMATION*);
            guarded_buffer<XINPUT_BATTERY_INFORMATION> bat_buf{};
            bat_buf.fill_sentinel();
            const auto bat_outcome = call_xinput<get_battery_fn>(get_battery,
                slot,
                static_cast<BYTE>(BATTERY_DEVTYPE_GAMEPAD),
                &bat_buf.value);
            if (bat_buf.classify_guards() != "intact") {
                throw std::runtime_error("XInputGetBatteryInformation corrupted guard bytes");
            }
            std::cout << "hw." << slot << ".battery_gamepad=status:" << bat_outcome.status
                      << ",stack:" << bat_outcome.stack_cleanup_bytes
                      << ",guards:" << bat_buf.classify_guards()
                      << ",type:" << static_cast<unsigned>(bat_buf.value.BatteryType)
                      << ",level:" << static_cast<unsigned>(bat_buf.value.BatteryLevel) << '\n';
        }
    }
}

} // namespace

void run_live_cases(const HMODULE module, const probe_options& options) {
    bool disconnect_cycled = false;
    if (options.exercise_disconnect) {
        exercise_controlled_disconnect(module, options.flavor);
        disconnect_cycled = true;
    }

    const FARPROC get_state = GetProcAddress(module, "XInputGetState");
    const auto inventory = inspect_slots(get_state);

    emit_module_identity("runtime", GetModuleHandleW(L"inputnext_runtime.dll"));
    std::cout << "controlled_runtime_ready=" << (is_controlled_runtime_ready() ? 1 : 0) << '\n';
    std::cout << "runtime_disconnect_cycled=" << (disconnect_cycled ? 1 : 0) << '\n';
    std::cout << "connected_count=" << inventory.connected.size() << '\n';
    if (inventory.first_disconnected) {
        std::cout << "disconnected_slot=" << *inventory.first_disconnected << '\n';
    } else {
        std::cout << "disconnected_slot=none\n";
    }

    if (options.mode == probe_mode::hardware) {
        if (inventory.connected.empty()) {
            throw std::runtime_error("hardware differential mode requested with 0 connected slots");
        }
        emit_hardware_cases(module, options.flavor, inventory.connected);
        return;
    }

    if (!inventory.first_disconnected) {
        std::cout << "disconnected_skipped_reason=all_slots_occupied\n";
        return;
    }
    std::cout << "disconnected_skipped_reason=none\n";
    const DWORD disconnected_slot = *inventory.first_disconnected;
    run_disconnected_common_cases(module, disconnected_slot);
    if (options.flavor == dll_flavor::v1_3 || options.flavor == dll_flavor::v1_4) {
        run_disconnected_13_14_cases(module, disconnected_slot, inventory.connected.empty());
    }
    if (options.flavor == dll_flavor::v1_4) {
        run_disconnected_14_cases(module, disconnected_slot);
    }
    if (options.flavor == dll_flavor::v1_3 || options.flavor == dll_flavor::v9_1_0) {
        run_disconnected_dsound_cases(module, disconnected_slot);
    }
}

} // namespace inputnext::xinput_diff_probe
