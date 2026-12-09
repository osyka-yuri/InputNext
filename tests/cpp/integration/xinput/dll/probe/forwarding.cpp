#include "support.hpp"

#include "fixtures/table_fixture_protocol.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>

namespace inputnext::xinput_dll_probe {

[[nodiscard]] int run_table_dispatch(const std::filesystem::path& directory) {
    module_handle runtime = load_library(directory / L"inputnext_runtime.dll");
    require(runtime.get() != nullptr, "could not load the table fixture");
    reset_fixture(runtime.get());
    require(configure_fixture(runtime.get(), query_mode::valid),
        "could not configure table fixture");

    module_handle facade14 = load_library(directory / L"xinput1_4.dll");
    require(facade14.get() != nullptr, "could not load the 1.4 fixture facade");

    const auto get_state = load_named_function<get_state_fn>(facade14.get(), "XInputGetState");
    XINPUT_STATE state{};
    require(get_state(0U, &state) == expected_result(callback_id::get_state),
        "GetState did not return the fixture callback result");
    auto get_snapshot =
        load_named_function<snapshot_fn>(runtime.get(), "inputnext_fixture_get_snapshot");
    expect_last_callback(get_snapshot,
        callback_id::get_state,
        1U,
        {0U, reinterpret_cast<std::uintptr_t>(&state)});

    const auto set_state =
        load_named_function<DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*) noexcept>(facade14.get(),
            "XInputSetState");
    XINPUT_VIBRATION vibration{.wLeftMotorSpeed = 0x1111U, .wRightMotorSpeed = 0x2222U};
    require(set_state(1U, &vibration) == expected_result(callback_id::set_state),
        "SetState did not return the fixture callback result");
    expect_last_callback(get_snapshot,
        callback_id::set_state,
        1U,
        {1U, reinterpret_cast<std::uintptr_t>(&vibration)});

    const auto get_capabilities =
        load_named_function<DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*) noexcept>(
            facade14.get(),
            "XInputGetCapabilities");
    XINPUT_CAPABILITIES capabilities{};
    require(get_capabilities(2U, XINPUT_FLAG_GAMEPAD, &capabilities) ==
                expected_result(callback_id::get_capabilities),
        "GetCapabilities did not return the fixture callback result");
    expect_last_callback(get_snapshot,
        callback_id::get_capabilities,
        1U,
        {2U, XINPUT_FLAG_GAMEPAD, reinterpret_cast<std::uintptr_t>(&capabilities)});

    const auto enable =
        load_named_function<void(WINAPI*)(BOOL) noexcept>(facade14.get(), "XInputEnable");
    enable(static_cast<BOOL>(0x41));
    expect_last_callback(get_snapshot, callback_id::enable, 1U, {0x41U});

    const auto get_battery =
        load_named_function<DWORD(WINAPI*)(DWORD, BYTE, XINPUT_BATTERY_INFORMATION*) noexcept>(
            facade14.get(),
            "XInputGetBatteryInformation");
    XINPUT_BATTERY_INFORMATION battery{};
    require(get_battery(3U, BATTERY_DEVTYPE_GAMEPAD, &battery) ==
                expected_result(callback_id::get_battery_information),
        "GetBatteryInformation did not return the fixture callback result");
    expect_last_callback(get_snapshot,
        callback_id::get_battery_information,
        1U,
        {3U, BATTERY_DEVTYPE_GAMEPAD, reinterpret_cast<std::uintptr_t>(&battery)});

    const auto get_keystroke =
        load_named_function<DWORD(WINAPI*)(DWORD, DWORD, PXINPUT_KEYSTROKE) noexcept>(
            facade14.get(),
            "XInputGetKeystroke");
    XINPUT_KEYSTROKE keystroke{};
    require(get_keystroke(0xFFU, 0x5151U, &keystroke) ==
                expected_result(callback_id::get_keystroke),
        "GetKeystroke did not return the fixture callback result");
    expect_last_callback(get_snapshot,
        callback_id::get_keystroke,
        1U,
        {0xFFU, 0x5151U, reinterpret_cast<std::uintptr_t>(&keystroke)});

    const auto get_audio =
        load_named_function<DWORD(WINAPI*)(DWORD, LPWSTR, UINT*, LPWSTR, UINT*) noexcept>(
            facade14.get(),
            "XInputGetAudioDeviceIds");
    std::array<wchar_t, 8U> render_id{};
    std::array<wchar_t, 8U> capture_id{};
    UINT render_count = static_cast<UINT>(render_id.size());
    UINT capture_count = static_cast<UINT>(capture_id.size());
    require(get_audio(0U, render_id.data(), &render_count, capture_id.data(), &capture_count) ==
                expected_result(callback_id::get_audio_device_ids),
        "GetAudioDeviceIds did not return the fixture callback result");
    expect_last_callback(get_snapshot,
        callback_id::get_audio_device_ids,
        1U,
        {0U,
            reinterpret_cast<std::uintptr_t>(render_id.data()),
            reinterpret_cast<std::uintptr_t>(&render_count),
            reinterpret_cast<std::uintptr_t>(capture_id.data()),
            reinterpret_cast<std::uintptr_t>(&capture_count)});

    const auto get_state_ex =
        load_ordinal_function<DWORD(WINAPI*)(DWORD, XINPUT_STATE*) noexcept>(facade14.get(), 100U);
    require(get_state_ex(1U, &state) == expected_result(callback_id::get_state_ex),
        "GetStateEx did not return the fixture callback result");
    expect_last_callback(get_snapshot,
        callback_id::get_state_ex,
        1U,
        {1U, reinterpret_cast<std::uintptr_t>(&state)});

    const auto get_capabilities_ex =
        load_ordinal_function<DWORD(WINAPI*)(DWORD, DWORD, DWORD, void*) noexcept>(facade14.get(),
            108U);

    struct guarded_capabilities_ex final {
        std::array<std::byte, 16U> head{};
        ms_xinput_capabilities_ex value{};
        std::array<std::byte, 16U> tail{};
    };

    guarded_capabilities_ex guarded_caps{};
    fill_raw_bytes(guarded_caps, 0xA5U);
    guarded_capabilities_ex expected_untouched{};
    fill_raw_bytes(expected_untouched, 0xA5U);

    require(get_capabilities_ex(1U, 2U, XINPUT_FLAG_GAMEPAD, &guarded_caps.value) ==
                expected_result(callback_id::get_capabilities_ex),
        "GetCapabilitiesEx did not return the fixture callback result");
    snapshot capabilities_snapshot{};
    require(get_snapshot(&capabilities_snapshot) != FALSE &&
                capabilities_snapshot.last_callback ==
                    static_cast<std::uint32_t>(callback_id::get_capabilities_ex) &&
                capabilities_snapshot.last_flavor == 1U &&
                capabilities_snapshot.last_arguments[0U] == 2U &&
                capabilities_snapshot.last_arguments[1U] == XINPUT_FLAG_GAMEPAD &&
                capabilities_snapshot.last_arguments[2U] != 0U &&
                capabilities_snapshot.last_arguments[2U] !=
                    reinterpret_cast<std::uintptr_t>(&guarded_caps.value),
        "GetCapabilitiesEx did not adapt the 28-byte runtime DTO buffer cleanly");
    require(snapshot_raw_bytes(guarded_caps) == snapshot_raw_bytes(expected_untouched),
        "GetCapabilitiesEx modified caller memory on non-success runtime result");

    require(configure_fixture(runtime.get(), query_mode::capabilities_ex_success),
        "could not switch fixture to capabilities_ex_success mode");
    fill_raw_bytes(guarded_caps, 0xA5U);
    require(get_capabilities_ex(1U, 2U, XINPUT_FLAG_GAMEPAD, &guarded_caps.value) == ERROR_SUCCESS,
        "GetCapabilitiesEx did not succeed when fixture returned ERROR_SUCCESS");
    std::array<std::byte, sizeof(ms_xinput_capabilities_ex)> converted_bytes{};
    std::memcpy(converted_bytes.data(), &guarded_caps.value, sizeof(ms_xinput_capabilities_ex));
    require(guarded_caps.value.Capabilities.Type == XINPUT_DEVTYPE_GAMEPAD &&
                guarded_caps.value.Capabilities.SubType == XINPUT_DEVSUBTYPE_GAMEPAD &&
                guarded_caps.value.Capabilities.Flags ==
                    (XINPUT_CAPS_FFB_SUPPORTED | XINPUT_CAPS_PMD_SUPPORTED |
                        XINPUT_CAPS_VOICE_SUPPORTED) &&
                guarded_caps.value.Capabilities.Gamepad.wButtons == 0xF3FFU &&
                guarded_caps.value.Capabilities.Gamepad.bLeftTrigger == 0xFFU &&
                guarded_caps.value.Capabilities.Gamepad.bRightTrigger == 0x7FU &&
                guarded_caps.value.Capabilities.Gamepad.sThumbLX == -12345 &&
                guarded_caps.value.Capabilities.Gamepad.sThumbLY == 23456 &&
                guarded_caps.value.Capabilities.Gamepad.sThumbRX == -32768 &&
                guarded_caps.value.Capabilities.Gamepad.sThumbRY == 32767 &&
                guarded_caps.value.Capabilities.Vibration.wLeftMotorSpeed == 0x1234U &&
                guarded_caps.value.Capabilities.Vibration.wRightMotorSpeed == 0x5678U &&
                guarded_caps.value.VendorId == 0x045EU && guarded_caps.value.ProductId == 0x02EAU &&
                guarded_caps.value.RevisionVersion == 0x0301U &&
                converted_bytes[0x1aU] == std::byte{0} && converted_bytes[0x1bU] == std::byte{0} &&
                guarded_caps.value.reserved_a4 == 0U,
        "GetCapabilitiesEx converted 28-byte DTO to 32-byte structure incorrectly");
    require(guarded_caps.head == expected_untouched.head &&
                guarded_caps.tail == expected_untouched.tail,
        "GetCapabilitiesEx wrote outside the 32-byte external buffer boundary");

    // Verify facade semantics when paired with a legacy abi_version=1 runtime
    // (legacy_v1_semantics mode).
    require(configure_fixture(runtime.get(), query_mode::legacy_v1_semantics),
        "could not switch fixture to legacy_v1_semantics mode");
    battery.BatteryType = 0xA3U;
    battery.BatteryLevel = 0x5CU;
    require(get_battery(0U, static_cast<BYTE>(0xFFU), &battery) == ERROR_BAD_ARGUMENTS,
        "New facade + legacy v1 runtime did not preserve runtime ERROR_BAD_ARGUMENTS status");
    require(battery.BatteryType == BATTERY_TYPE_DISCONNECTED &&
                battery.BatteryLevel == BATTERY_LEVEL_EMPTY,
        "New facade did not zero battery buffer after unsuccessful legacy v1 runtime call");
    XINPUT_KEYSTROKE any_keystroke{};
    require(get_keystroke(0xFFU, 0U, &any_keystroke) == ERROR_DEVICE_NOT_CONNECTED,
        "New facade + legacy v1 runtime did not surface legacy disconnected status");
    fill_raw_bytes(guarded_caps, 0xA5U);
    require(get_capabilities_ex(1U, 0U, 0U, &guarded_caps.value) == ERROR_SUCCESS &&
                guarded_caps.value.VendorId == 0x045EU &&
                guarded_caps.head == expected_untouched.head &&
                guarded_caps.tail == expected_untouched.tail,
        "New facade + legacy v1 runtime did not convert 28-byte DTO to 32-byte layout cleanly");
    require(configure_fixture(runtime.get(), query_mode::battery_gen_failure),
        "could not switch fixture to battery_gen_failure mode");
    battery.BatteryType = 0xA3U;
    battery.BatteryLevel = 0x5CU;
    require(get_battery(0U, BATTERY_DEVTYPE_GAMEPAD, &battery) == ERROR_GEN_FAILURE,
        "GetBatteryInformation did not preserve runtime ERROR_GEN_FAILURE status");
    require(battery.BatteryType == BATTERY_TYPE_DISCONNECTED &&
                battery.BatteryLevel == BATTERY_LEVEL_EMPTY,
        "GetBatteryInformation did not clear battery buffer on runtime ERROR_GEN_FAILURE");
    battery.BatteryType = 0xA3U;
    battery.BatteryLevel = 0x5CU;
    require(get_battery(XUSER_MAX_COUNT, BATTERY_DEVTYPE_GAMEPAD, &battery) == ERROR_BAD_ARGUMENTS,
        "GetBatteryInformation did not reject invalid index during battery_gen_failure mode");
    require(battery.BatteryType == 0xA3U && battery.BatteryLevel == 0x5CU,
        "GetBatteryInformation touched caller buffer on invalid index");

    require(configure_fixture(runtime.get(), query_mode::valid),
        "could not restore fixture mode after legacy_v1_semantics");

    const auto wait_for_guide =
        load_ordinal_function<DWORD(WINAPI*)(DWORD, DWORD, LPVOID) noexcept>(facade14.get(), 101U);
    std::uintptr_t context_sentinel{};
    LPVOID const context = &context_sentinel;
    require(wait_for_guide(3U, 0x9191U, context) ==
                expected_result(callback_id::wait_for_guide_button),
        "Guide wait did not return the fixture callback result");
    expect_last_callback(get_snapshot,
        callback_id::wait_for_guide_button,
        1U,
        {3U, 0x9191U, reinterpret_cast<std::uintptr_t>(context)});

    const auto cancel_guide =
        load_ordinal_function<DWORD(WINAPI*)(DWORD) noexcept>(facade14.get(), 102U);
    require(cancel_guide(0U) == expected_result(callback_id::cancel_guide_button_wait),
        "Guide wait cancellation did not return the fixture callback result");
    expect_last_callback(get_snapshot, callback_id::cancel_guide_button_wait, 1U, {0U});

    const auto power_off =
        load_ordinal_function<DWORD(WINAPI*)(DWORD) noexcept>(facade14.get(), 103U);
    require(power_off(1U) == expected_result(callback_id::power_off_controller),
        "power-off did not return the fixture callback result");
    expect_last_callback(get_snapshot, callback_id::power_off_controller, 1U, {1U});
    require(ensure_query_count(get_snapshot, 1U) == 1U,
        "facade did not request ABI version 1 exactly once");

    require(facade14.close(), "could not quiescently unload the 1.4 fixture facade");
    reset_fixture(runtime.get());
    require(configure_fixture(runtime.get(), query_mode::valid), "could not reset table fixture");

    module_handle facade13 = load_library(directory / L"xinput1_3.dll");
    require(facade13.get() != nullptr, "could not load the 1.3 fixture facade");
    get_snapshot =
        load_named_function<snapshot_fn>(runtime.get(), "inputnext_fixture_get_snapshot");
    const auto get_dsound =
        load_named_function<DWORD(WINAPI*)(DWORD, GUID*, GUID*) noexcept>(facade13.get(),
            "XInputGetDSoundAudioDeviceGuids");
    GUID render_guid{};
    GUID capture_guid{};
    require(get_dsound(2U, &render_guid, &capture_guid) ==
                expected_result(callback_id::get_dsound_audio_device_guids),
        "GetDSoundAudioDeviceGuids did not return the fixture callback result");
    expect_last_callback(get_snapshot,
        callback_id::get_dsound_audio_device_guids,
        0U,
        {2U,
            reinterpret_cast<std::uintptr_t>(&render_guid),
            reinterpret_cast<std::uintptr_t>(&capture_guid)});
    require(ensure_query_count(get_snapshot, 1U) == 1U,
        "1.3 facade did not request ABI version 1 exactly once");
    require(facade13.close(), "could not quiescently unload the 1.3 fixture facade");
    require(runtime.close(), "could not release the table fixture module");
    require(module_not_loaded() == 0U && runtime_module_count() == 1U,
        "accepted table provider was not process-retained after facade unload");

    std::cout << "fixture_callbacks=13\n";
    return 0;
}

} // namespace inputnext::xinput_dll_probe
