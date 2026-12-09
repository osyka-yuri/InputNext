#include "audio/service.hpp"
#include "audio/unavailable_native_factory.hpp"
#include "cpp/integration/gameinput/runtime/history_test_support.hpp"
#include "cpp/integration/gameinput/runtime/metadata_test_support.hpp"
#include "cpp/integration/gameinput/runtime/test_support.hpp"
#include "gameinput/native/port.hpp"
#include "gameinput/reading_parts.hpp"
#include "metadata/policy.hpp"
#include "runtime/abi/runtime_api_internal.hpp"
#include "runtime/abi/xinput/api.hpp"
#include "runtime/bootstrap/owner.hpp"
#include "runtime/bootstrap/query_front.hpp"
#include "runtime/session/dependencies.hpp"
#include "runtime/session/native.hpp"
#include <inputnext/device_metadata.hpp>
#include <inputnext/focus.hpp>
#include <inputnext/gamepad_state.hpp>

#include <Windows.h>
#include <profileapi.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace inputnext::runtime_detail {
namespace {

using gameinput_detail::native_device_event;
using gameinput_detail::native_device_handle;
using gameinput_detail::native_reading_lane;
using gameinput_detail::reading_parts;
using gameinput_test_support::fake_gameinput;
using gameinput_test_support::fake_metadata_provider;
using gameinput_test_support::native_history_script;
using gameinput_test_support::pad_parts;
using gameinput_test_support::test_runtime_id;

constexpr focus::process_instance controlled_process{.pid = 731U,
    .creation_time_100ns = 4'567'890U};

class controlled_focus_source final : public focus::source {
public:
    [[nodiscard]] focus::process_instance process() const noexcept override {
        return controlled_process;
    }

    [[nodiscard]] focus::reading observe() noexcept override {
        return {.process = controlled_process, .state = focus::evidence::foreground};
    }
};

struct controlled_state final {
    mutable std::mutex gate;
    std::atomic<fake_gameinput*> native;
    native_device_handle device{};
    int device_storage{};
    std::unique_ptr<bootstrap_owner> owner;

    [[nodiscard]] std::unique_ptr<native_session> prepare_session() {
        native_session_dependencies dependencies{};
        dependencies.audio_factory = test::audio::make_unavailable_native_port_factory();
        dependencies.audio_launcher = audio_detail::make_std_audio_worker_launcher();
        dependencies.identity = test_runtime_id();
        dependencies.identity.bytes[1U] = std::byte{0xB2U};
        dependencies.runtime_library = L"C:\\fixture\\GameInputRedist.dll";

        auto native_owner = std::make_unique<fake_gameinput>();
        auto* const native_view = native_owner.get();
        native_view->device_facts =
            gameinput_test_support::runtime_fixture::native_facts(u"controlled-endpoint");
        native_view->device_facts.vendor_id.value = 0x045EU;
        native_view->device_facts.product_id.value = 0x02FDU;
        native_view->device_facts.gameinput_capabilities =
            metadata_field<native_gameinput_capabilities>{
                .availability = metadata_availability::available,
                .value = native_gameinput_capabilities{.gamepad = true,
                    .low_frequency_rumble = true,
                    .high_frequency_rumble = true},
        };

        LARGE_INTEGER qpc_frequency{};
        if (QueryPerformanceFrequency(&qpc_frequency) == FALSE || qpc_frequency.QuadPart <= 0) {
            throw std::runtime_error{"QueryPerformanceFrequency failed in controlled runtime"};
        }
        LARGE_INTEGER observation_qpc{};
        if (QueryPerformanceCounter(&observation_qpc) == FALSE || observation_qpc.QuadPart <= 0) {
            throw std::runtime_error{"QueryPerformanceCounter failed in controlled runtime"};
        }
        const auto history = std::make_shared<native_history_script>();
        history->qpc_frequency = static_cast<std::uint64_t>(qpc_frequency.QuadPart);
        history->seed.qpc_frequency = history->qpc_frequency;
        history->seed.baseline = input_update{
            .state =
                gameinput_test_support::test_pad(static_cast<button_mask>(gamepad_button::south)),
            .source_timestamp_us = 100U,
            .observation_qpc = static_cast<std::uint64_t>(observation_qpc.QuadPart),
        };

        const native_device_handle fixture_device{&device_storage};
        {
            std::scoped_lock lock{gate};
            device = fixture_device;
        }
        native_view->set_current(fixture_device,
            native_reading_lane::gamepad,
            pad_parts(history->seed.baseline.state, 100U, history->seed.baseline.observation_qpc));
        native_view->set_current(fixture_device,
            native_reading_lane::system_button,
            reading_parts{.guide = false,
                .source_timestamp_us = 100U,
                .observation_qpc = history->seed.baseline.observation_qpc});
        native_view->configure_history(fixture_device, history);

        auto metadata = std::make_unique<fake_metadata_provider>();
        metadata->model = metadata_detail::classify_device_model(native_view->device_facts);
        metadata->capabilities =
            metadata_detail::derive_hardware_capabilities(native_view->device_facts);

        dependencies.native = std::move(native_owner);
        dependencies.metadata = std::move(metadata);
        dependencies.focus_source = std::make_unique<controlled_focus_source>();
        auto session = native_session::prepare(std::move(dependencies));
        native.store(native_view, std::memory_order_release);
        return session;
    }
};

constinit std::atomic<controlled_state*> active_state{};

const input_next_runtime_api_v1* stable_controlled_api([[maybe_unused]] void* context,
    bootstrap_owner* owner) noexcept;
BOOL pin_controlled_module([[maybe_unused]] void* context) noexcept;
bootstrap_owner* create_controlled_owner([[maybe_unused]] void* context);

constinit query_front controlled_front_init{
    query_front_operations{.pin_module = &pin_controlled_module,
        .create_owner = &create_controlled_owner,
        .stable_api = &stable_controlled_api},
    nullptr};

BOOL pin_controlled_module([[maybe_unused]] void* context) noexcept {
    HMODULE module{};
    constexpr DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN;
    return GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(&controlled_front_init), &module);
}

bootstrap_owner* create_controlled_owner([[maybe_unused]] void* context) {
    auto holder = std::make_unique<controlled_state>();
    auto* const raw = holder.get();
    holder->owner = std::make_unique<bootstrap_owner>(
        std::make_unique<controlled_focus_source>(),
        [](void* const ctx) { return static_cast<controlled_state*>(ctx)->prepare_session(); },
        raw);
    controlled_state* expected{};
    if (!active_state.compare_exchange_strong(expected,
            holder.get(),
            std::memory_order_release,
            std::memory_order_relaxed)) {
        return expected != nullptr ? expected->owner.get() : nullptr;
    }
    return holder.release()->owner.get();
}

const input_next_runtime_api_v1* stable_controlled_api([[maybe_unused]] void* context,
    bootstrap_owner* const owner) noexcept {
    return owner != nullptr ? runtime_api_v1() : nullptr;
}

} // namespace

query_front& runtime_query_front() noexcept {
    return controlled_front_init;
}

bootstrap_owner* runtime_bootstrap_owner() noexcept {
    const auto* const state = active_state.load(std::memory_order_acquire);
    return state != nullptr ? state->owner.get() : nullptr;
}

} // namespace inputnext::runtime_detail

extern "C" {

BOOL __cdecl inputnext_controlled_runtime_is_ready() noexcept {
    const auto* const owner = inputnext::runtime_detail::runtime_bootstrap_owner();
    return owner != nullptr && owner->state() == inputnext::runtime_detail::bootstrap_state::ready
               ? TRUE
               : FALSE;
}

BOOL __cdecl inputnext_controlled_runtime_connect_device() noexcept {
    const auto* const state =
        inputnext::runtime_detail::active_state.load(std::memory_order_acquire);
    if (state == nullptr) {
        return FALSE;
    }
    auto* const native = state->native.load(std::memory_order_acquire);
    inputnext::gameinput_detail::native_device_handle handle{};
    {
        std::scoped_lock lock{state->gate};
        handle = state->device;
    }
    if (native == nullptr || !handle.valid()) {
        return FALSE;
    }
    native->emit(handle, inputnext::gameinput_detail::native_device_event::connected);
    return TRUE;
}

BOOL __cdecl inputnext_controlled_runtime_disconnect_device() noexcept {
    const auto* const state =
        inputnext::runtime_detail::active_state.load(std::memory_order_acquire);
    if (state == nullptr) {
        return FALSE;
    }
    auto* const native = state->native.load(std::memory_order_acquire);
    inputnext::gameinput_detail::native_device_handle handle{};
    {
        std::scoped_lock lock{state->gate};
        handle = state->device;
    }
    if (native == nullptr || !handle.valid()) {
        return FALSE;
    }
    native->emit(handle, inputnext::gameinput_detail::native_device_event::disconnected);
    return TRUE;
}

void __cdecl inputnext_controlled_runtime_shutdown() noexcept {
    const auto* const state =
        inputnext::runtime_detail::active_state.exchange(nullptr, std::memory_order_acq_rel);
    inputnext::runtime_detail::controlled_front_init.owner.store(nullptr,
        std::memory_order_release);
    delete state;
}

} // extern "C"
