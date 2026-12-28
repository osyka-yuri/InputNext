#pragma once

#include <GameInput.h>
#include <Windows.h>

#include "callback_subscriptions.hpp"
#include "capture_report.hpp"
#include "capture_window.hpp"
#include "gameinput_observation.hpp"
#include "input/touch_resolver.hpp"
#include "report.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace inputnext::input_qualification::diagnostic {

// Heap-allocated once per run. The SDK borrows this address until both registrations drain.
class callback_capture final {
public:
    callback_capture(gameinput::IGameInput& input, std::chrono::seconds duration) noexcept;
    [[nodiscard]] HRESULT watch_devices() noexcept;
    [[nodiscard]] HRESULT watch_readings(gameinput::IGameInputDevice& device,
        device_report descriptor,
        reading_options options);
    void drain() noexcept;

    // Returned pointers borrow the retained objects until the capture is destroyed.
    [[nodiscard]] gameinput::IGameInputDevice* next_connected_device() noexcept;
    [[nodiscard]] gameinput::IGameInputReading* first_reading() noexcept;
    [[nodiscard]] gameinput::IGameInputReading* next_bootstrap_reading() noexcept;
    [[nodiscard]] bool dropped_readings() noexcept;
    [[nodiscard]] capture_window window() noexcept;
    [[nodiscard]] const device_report* descriptor() const noexcept;

    // Report access is single-threaded after drain.
    [[nodiscard]] std::uint64_t device_drops() const noexcept { return device_drops_; }

    [[nodiscard]] std::uint64_t unregistration_errors() const noexcept {
        return subscriptions_.unregistration_errors();
    }

    [[nodiscard]] callback_capture_view view(std::vector<reading_view>& records, bool gyro) const;

private:
    struct release_reference final {
        void operator()(IUnknown* object) const noexcept { object->Release(); }
    };

    struct device_event final {
        std::unique_ptr<gameinput::IGameInputDevice, release_reference> device;
        gameinput::GameInputDeviceEvent event{};
    };

    struct unregister_callback final {
        gameinput::IGameInput& input;
        [[nodiscard]] bool operator()(std::uint64_t token) const noexcept;
    };

    static void CALLBACK on_device(gameinput::GameInputCallbackToken token,
        void* context,
        gameinput::GameInputDeviceEvent event,
        gameinput::IGameInputDevice* device) noexcept;
    static void CALLBACK on_reading(gameinput::GameInputCallbackToken token,
        void* context,
        gameinput::IGameInputReading* reading) noexcept;

    gameinput::IGameInput& input_;
    SRWLOCK lock_ = SRWLOCK_INIT;
    input::touch_resolver resolver_{};
    reading_options options_{};
    std::array<reading_sample, max_callback_records> samples_{};
    std::array<std::unique_ptr<gameinput::IGameInputReading, release_reference>,
        max_callback_records>
        readings_{};
    std::size_t count_{};
    std::size_t bootstrap_cursor_{};
    std::uint64_t drops_{};
    std::uint64_t missing_gamepad_{};
    std::uint64_t short_buttons_{};
    std::uint64_t truncated_contacts_{};
    std::array<device_event, 32U> devices_{};
    std::size_t device_count_{};
    std::size_t device_cursor_{};
    std::uint64_t device_drops_{};
    std::optional<device_report> descriptor_;
    capture_window window_;
    // Declared last so unwinding unregisters before releasing the buffers and their COM owners.
    callback_subscriptions<unregister_callback> subscriptions_;
};

} // namespace inputnext::input_qualification::diagnostic
