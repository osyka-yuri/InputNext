#pragma once

#include "native_types.hpp"

#include <expected>
#include <memory>
#include <mutex>
#include <type_traits>

namespace inputnext::dinput::detail {

using direct_input8_create_fn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, void**, IUnknown*);
using joystick_format_fn = LPCDIDATAFORMAT(WINAPI*)();

struct release_module final {
    void operator()(HMODULE module) const noexcept { static_cast<void>(FreeLibrary(module)); }
};

using module_owner = std::unique_ptr<std::remove_pointer_t<HMODULE>, release_module>;
using system_module_loader = std::expected<module_owner, HRESULT> (*)() noexcept;

struct system_provider final {
    std::mutex gate;
    system_module_loader loader{};
    module_owner module;
    direct_input8_create_fn create{};
    joystick_format_fn joystick_format{};
    HRESULT status{E_UNEXPECTED};
    bool attempted{};
};

[[nodiscard]] HRESULT create_system_input_with(system_provider* provider,
    HINSTANCE instance,
    DWORD version,
    REFIID iid,
    void** out,
    IUnknown* outer) noexcept;
[[nodiscard]] LPCDIDATAFORMAT system_joystick_format_with(system_provider* provider) noexcept;

} // namespace inputnext::dinput::detail
