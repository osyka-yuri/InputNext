#include "dinput/format.hpp"
#include "dinput/native_types.hpp"
#include "dinput/profile.hpp"
#include "dinput/system_input.hpp"
#include "dinput/system_input_internal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <vector>

namespace {

using namespace inputnext::dinput;

constinit std::atomic<std::uint32_t> ordinal1_load_calls{0U};
constinit std::atomic<std::uint32_t> missing_load_calls{0U};

using configure_fixture_fn = void(
    WINAPI*)(BOOL, LPCDIDATAFORMAT*, const void**, unsigned long*, HINSTANCE*, DWORD*);

[[nodiscard]] std::expected<detail::module_owner, HRESULT> load_fixture_module(
    const wchar_t* const file_name) noexcept {
    try {
        const auto path = std::filesystem::path{INPUTNEXT_DINPUT_FIXTURE_DIRECTORY} / file_name;
        detail::module_owner module{LoadLibraryExW(path.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
        if (!module) {
            const DWORD error = GetLastError();
            return std::unexpected{
                HRESULT_FROM_WIN32(error == ERROR_SUCCESS ? ERROR_MOD_NOT_FOUND : error)};
        }
        return module;
    } catch (...) {
        return std::unexpected{E_FAIL};
    }
}

[[nodiscard]] std::expected<detail::module_owner, HRESULT> load_wine_ordinal1_fixture() noexcept {
    ordinal1_load_calls.fetch_add(1U, std::memory_order_relaxed);
    return load_fixture_module(L"dinput8_ordinal1.dll");
}

[[nodiscard]] std::expected<detail::module_owner, HRESULT>
load_windows_ordinal1_6_fixture() noexcept {
    return load_fixture_module(L"dinput8_ordinal1_6.dll");
}

[[nodiscard]] std::expected<detail::module_owner, HRESULT> load_ordinal6_only_fixture() noexcept {
    return load_fixture_module(L"dinput8_ordinal6_only.dll");
}

[[nodiscard]] std::expected<detail::module_owner, HRESULT> fail_module_not_found() noexcept {
    missing_load_calls.fetch_add(1U, std::memory_order_relaxed);
    return std::unexpected{HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND)};
}

[[nodiscard]] std::expected<detail::module_owner, HRESULT> return_null_module() noexcept {
    return detail::module_owner{};
}

[[nodiscard]] configure_fixture_fn resolve_fixture_control(const wchar_t* const file_name) {
    HMODULE const loaded = GetModuleHandleW(file_name);
    REQUIRE(loaded != nullptr);
    if (loaded == nullptr) {
        return nullptr;
    }
    const auto address = GetProcAddress(loaded, MAKEINTRESOURCEA(2U));
    REQUIRE(address != nullptr);
    return reinterpret_cast<configure_fixture_fn>(address);
}

} // namespace

TEST_CASE("dinput.system_input.falls_back_to_sdk_c_dfDIJoystick_when_ordinal_6_is_absent",
    "[component][dinput][system_input]") {
    ordinal1_load_calls.store(0U, std::memory_order_relaxed);
    detail::system_provider provider{};
    provider.loader = &load_wine_ordinal1_fixture;

    HMODULE const host_instance = GetModuleHandleW(nullptr);
    void* created{};
    REQUIRE(detail::create_system_input_with(&provider,
                host_instance,
                DIRECTINPUT_VERSION,
                IID_IDirectInput8W,
                &created,
                nullptr) == DI_OK);
    CHECK(ordinal1_load_calls.load(std::memory_order_relaxed) == 1U);

    const auto configure = resolve_fixture_control(L"dinput8_ordinal1.dll");
    const void* expected_sentinel{};
    unsigned long create_calls{};
    HINSTANCE recorded_instance{};
    DWORD recorded_version{};
    configure(FALSE,
        nullptr,
        &expected_sentinel,
        &create_calls,
        &recorded_instance,
        &recorded_version);
    CHECK(created == expected_sentinel);
    CHECK(create_calls >= 1UL);
    CHECK(recorded_instance == host_instance);
    CHECK(recorded_version == DIRECTINPUT_VERSION);

    HMODULE const loaded = GetModuleHandleW(L"dinput8_ordinal1.dll");
    REQUIRE(loaded != nullptr);
    if (loaded != nullptr) {
        CHECK(GetProcAddress(loaded, MAKEINTRESOURCEA(6U)) == nullptr);
    }

    const LPCDIDATAFORMAT format = detail::system_joystick_format_with(&provider);
    REQUIRE(format == &c_dfDIJoystick);
    CHECK(format->dwSize == sizeof(DIDATAFORMAT));
    CHECK(format->dwObjSize == sizeof(DIOBJECTDATAFORMAT));
    CHECK(format->dwDataSize == sizeof(DIJOYSTATE));
    CHECK(ordinal1_load_calls.load(std::memory_order_relaxed) == 1U);

    void* second_created{};
    constexpr DWORD alternate_version = DIRECTINPUT_VERSION - 1U;
    REQUIRE(detail::create_system_input_with(&provider,
                loaded,
                alternate_version,
                IID_IDirectInput8A,
                &second_created,
                nullptr) == DI_OK);
    CHECK(second_created == expected_sentinel);
    CHECK(ordinal1_load_calls.load(std::memory_order_relaxed) == 1U);
    unsigned long second_create_calls{};
    configure(FALSE, nullptr, nullptr, &second_create_calls, &recorded_instance, &recorded_version);
    CHECK(second_create_calls == create_calls + 1UL);
    CHECK(recorded_instance == loaded);
    CHECK(recorded_version == alternate_version);

    compiled_format compiled{};
    REQUIRE(compile_format(*format, compiled, device_model{}) == DI_OK);
    CHECK(compiled.data_size == sizeof(DIJOYSTATE));

    profile_values values{};
    values.axes = {12, -34, 56, -78, 90, -12};
    values.buttons[0U] = 0x80U;
    values.pov = 9000U;
    std::vector<std::byte> state(format->dwDataSize);
    REQUIRE(write_state(compiled, values, state, device_model{}) == DI_OK);

    LONG x_axis{};
    DWORD pov0{};
    std::memcpy(&x_axis, state.data() + DIJOFS_X, sizeof(x_axis));
    std::memcpy(&pov0, state.data() + DIJOFS_POV(0), sizeof(pov0));
    CHECK(x_axis == 12);
    CHECK(pov0 == 9000U);
    CHECK(state[DIJOFS_BUTTON(0)] == std::byte{0x80U});
}

TEST_CASE("dinput.system_input.preserves_native_ordinal_6_when_present",
    "[component][dinput][system_input]") {
    detail::system_provider provider{};
    provider.loader = &load_windows_ordinal1_6_fixture;

    void* created{};
    REQUIRE(detail::create_system_input_with(&provider,
                GetModuleHandleW(nullptr),
                DIRECTINPUT_VERSION,
                IID_IDirectInput8W,
                &created,
                nullptr) == DI_OK);
    REQUIRE(created != nullptr);

    const auto configure = resolve_fixture_control(L"dinput8_ordinal1_6.dll");
    LPCDIDATAFORMAT expected_custom_format{};
    configure(FALSE, &expected_custom_format, nullptr, nullptr, nullptr, nullptr);
    REQUIRE(expected_custom_format != nullptr);
    REQUIRE(expected_custom_format != &c_dfDIJoystick);

    CHECK(detail::system_joystick_format_with(&provider) == expected_custom_format);

    // When ordinal 6 is exported, preserve native GetdfDIJoystick semantics verbatim.
    configure(TRUE, nullptr, nullptr, nullptr, nullptr, nullptr);
    CHECK(detail::system_joystick_format_with(&provider) == nullptr);
    configure(FALSE, nullptr, nullptr, nullptr, nullptr, nullptr);
}

TEST_CASE("dinput.system_input.requires_ordinal_1_and_propagates_loader_errors",
    "[component][dinput][system_input]") {
    {
        detail::system_provider missing_ordinal1{};
        missing_ordinal1.loader = &load_ordinal6_only_fixture;
        int sentinel{};
        void* created{&sentinel};
        CHECK(detail::create_system_input_with(&missing_ordinal1,
                  GetModuleHandleW(nullptr),
                  DIRECTINPUT_VERSION,
                  IID_IDirectInput8W,
                  &created,
                  nullptr) == HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND));
        CHECK(created == nullptr);
        CHECK(detail::system_joystick_format_with(&missing_ordinal1) == nullptr);
        CHECK(GetModuleHandleW(L"dinput8_ordinal6_only.dll") == nullptr);
        CHECK(detail::create_system_input_with(&missing_ordinal1,
                  GetModuleHandleW(nullptr),
                  DIRECTINPUT_VERSION,
                  IID_IDirectInput8W,
                  nullptr,
                  nullptr) == E_POINTER);
    }

    {
        missing_load_calls.store(0U, std::memory_order_relaxed);
        detail::system_provider failed_load{};
        failed_load.loader = &fail_module_not_found;
        void* created{};
        CHECK(detail::create_system_input_with(&failed_load,
                  GetModuleHandleW(nullptr),
                  DIRECTINPUT_VERSION,
                  IID_IDirectInput8W,
                  &created,
                  nullptr) == HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND));
        CHECK(detail::system_joystick_format_with(&failed_load) == nullptr);
        CHECK(missing_load_calls.load(std::memory_order_relaxed) == 1U);
    }

    {
        detail::system_provider null_load{};
        null_load.loader = &return_null_module;
        void* created{};
        CHECK(detail::create_system_input_with(&null_load,
                  GetModuleHandleW(nullptr),
                  DIRECTINPUT_VERSION,
                  IID_IDirectInput8W,
                  &created,
                  nullptr) == HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND));
        CHECK(detail::system_joystick_format_with(&null_load) == nullptr);
    }

    {
        int sentinel{};
        void* created{&sentinel};
        CHECK(detail::create_system_input_with(nullptr,
                  GetModuleHandleW(nullptr),
                  DIRECTINPUT_VERSION,
                  IID_IDirectInput8W,
                  &created,
                  nullptr) == E_OUTOFMEMORY);
        CHECK(created == nullptr);
        CHECK(detail::create_system_input_with(nullptr,
                  GetModuleHandleW(nullptr),
                  DIRECTINPUT_VERSION,
                  IID_IDirectInput8W,
                  nullptr,
                  nullptr) == E_POINTER);
        CHECK(detail::system_joystick_format_with(nullptr) == nullptr);
    }

    CHECK(create_system_input(nullptr,
              GetModuleHandleW(nullptr),
              DIRECTINPUT_VERSION,
              IID_IDirectInput8W,
              nullptr,
              nullptr) == E_POINTER);

    const LPCDIDATAFORMAT host_format = system_joystick_format();
    REQUIRE(host_format != nullptr);
    CHECK(host_format->dwSize == sizeof(DIDATAFORMAT));
    CHECK(host_format->dwObjSize == sizeof(DIOBJECTDATAFORMAT));
    CHECK(host_format->dwDataSize >= sizeof(DIJOYSTATE));
}
