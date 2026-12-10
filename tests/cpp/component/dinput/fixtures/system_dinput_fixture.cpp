#include <Windows.h>
#include <dinput.h>

#include <array>
#include <atomic>

namespace {

constinit std::atomic<bool> return_null_format{false};
constinit std::atomic<unsigned long> create_calls{0UL};
constinit std::atomic<HINSTANCE> last_instance{nullptr};
constinit std::atomic<DWORD> last_version{0U};
constinit int create_sentinel{1};

constinit std::array<DIOBJECTDATAFORMAT, 1U> custom_objects{{
    {
        .pguid = nullptr,
        .dwOfs = 0U,
        .dwType = DIDFT_ABSAXIS | DIDFT_ANYINSTANCE,
        .dwFlags = DIDOI_ASPECTPOSITION,
    },
}};

constinit DIDATAFORMAT custom_format{
    .dwSize = static_cast<DWORD>(sizeof(DIDATAFORMAT)),
    .dwObjSize = static_cast<DWORD>(sizeof(DIOBJECTDATAFORMAT)),
    .dwFlags = DIDF_ABSAXIS,
    .dwDataSize = static_cast<DWORD>(sizeof(DIJOYSTATE) + 4U),
    .dwNumObjs = static_cast<DWORD>(custom_objects.size()),
    .rgodf = custom_objects.data(),
};

} // namespace

extern "C" {

HRESULT WINAPI FixtureDirectInput8Create(HINSTANCE instance,
    DWORD version,
    REFIID /*iid*/,
    LPVOID* output,
    LPUNKNOWN /*outer*/) noexcept {
    create_calls.fetch_add(1UL, std::memory_order_relaxed);
    last_instance.store(instance, std::memory_order_relaxed);
    last_version.store(version, std::memory_order_relaxed);
    if (output == nullptr) {
        return E_POINTER;
    }
    *output = &create_sentinel;
    return DI_OK;
}

LPCDIDATAFORMAT WINAPI FixtureGetdfDIJoystick() noexcept {
    return return_null_format.load(std::memory_order_acquire) ? nullptr : &custom_format;
}

void WINAPI FixtureConfigureState(BOOL null_format,
    LPCDIDATAFORMAT* out_custom_format,
    const void** out_sentinel,
    unsigned long* out_create_calls,
    HINSTANCE* out_last_instance,
    DWORD* out_last_version) noexcept {
    return_null_format.store(null_format != FALSE, std::memory_order_release);
    if (out_custom_format != nullptr) {
        *out_custom_format = &custom_format;
    }
    if (out_sentinel != nullptr) {
        *out_sentinel = &create_sentinel;
    }
    if (out_create_calls != nullptr) {
        *out_create_calls = create_calls.load(std::memory_order_relaxed);
    }
    if (out_last_instance != nullptr) {
        *out_last_instance = last_instance.load(std::memory_order_relaxed);
    }
    if (out_last_version != nullptr) {
        *out_last_version = last_version.load(std::memory_order_relaxed);
    }
}

} // extern "C"
