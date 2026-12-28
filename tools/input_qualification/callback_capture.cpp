#include "callback_capture.hpp"

#include "capture_report.hpp"
#include "capture_window.hpp"
#include "gameinput_observation.hpp"
#include "native_capture.hpp"

#include <GameInput.h>
#include <Windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace inputnext::input_qualification::diagnostic {
namespace {
constexpr std::uint16_t dualsense_vendor = 0x054CU;
constexpr std::uint16_t dualsense_product = 0x0CE6U;

class exclusive_lock final {
public:
    explicit exclusive_lock(SRWLOCK& lock) noexcept : lock_(lock) {
        AcquireSRWLockExclusive(&lock_);
    }

    ~exclusive_lock() noexcept { ReleaseSRWLockExclusive(&lock_); }

    exclusive_lock(const exclusive_lock&) = delete;
    exclusive_lock& operator=(const exclusive_lock&) = delete;
    exclusive_lock(exclusive_lock&&) = delete;
    exclusive_lock& operator=(exclusive_lock&&) = delete;

private:
    SRWLOCK& lock_;
};
} // namespace

callback_capture::callback_capture(gameinput::IGameInput& input,
    std::chrono::seconds duration) noexcept
    : input_(input),
      window_(capture_window::clock::now(), duration),
      subscriptions_(unregister_callback{input}) {
}

bool callback_capture::unregister_callback::operator()(std::uint64_t token) const noexcept {
    return input.UnregisterCallback(token);
}

HRESULT callback_capture::watch_devices() noexcept {
    gameinput::GameInputCallbackToken token{};
    const auto result =
        input_.RegisterDeviceCallback(nullptr, observation_kinds, this, &on_device, &token);
    subscriptions_.record_device(SUCCEEDED(result), token);
    return result;
}

HRESULT callback_capture::watch_readings(gameinput::IGameInputDevice& device,
    device_report descriptor,
    reading_options options) {
    // Registration can immediately deliver a reading. Publish immutable settings first.
    {
        const exclusive_lock lock{lock_};
        options_ = options;
        descriptor_.emplace(std::move(descriptor));
    }
    gameinput::GameInputCallbackToken token{};
    const auto result =
        input_.RegisterReadingCallback(&device, options.kinds, this, &on_reading, &token);
    subscriptions_.record_reading(SUCCEEDED(result), token);
    return result;
}

void callback_capture::drain() noexcept {
    subscriptions_.drain();
}

void CALLBACK callback_capture::on_device(gameinput::GameInputCallbackToken token,
    void* context,
    gameinput::GameInputDeviceEvent event,
    gameinput::IGameInputDevice* device) noexcept {
    static_cast<void>(token);
    if (context == nullptr || device == nullptr || device->GetVendorId() != dualsense_vendor ||
        device->GetProductId() != dualsense_product) {
        return;
    }
    auto& state = *static_cast<callback_capture*>(context);
    const exclusive_lock lock{state.lock_};
    if (state.device_count_ >= state.devices_.size()) {
        ++state.device_drops_;
        return;
    }
    auto& entry = state.devices_[state.device_count_++];
    device->AddRef();
    entry.device.reset(device);
    entry.event = event;
}

gameinput::IGameInputDevice* callback_capture::next_connected_device() noexcept {
    const exclusive_lock lock{lock_};
    while (device_cursor_ < device_count_) {
        const auto& entry = devices_[device_cursor_++];
        if (entry.event == gameinput::GameInputDeviceEventConnected) {
            return entry.device.get();
        }
    }
    return nullptr;
}

void CALLBACK callback_capture::on_reading(gameinput::GameInputCallbackToken token,
    void* context,
    gameinput::IGameInputReading* reading) noexcept {
    static_cast<void>(token);
    if (context == nullptr || reading == nullptr) {
        return;
    }
    auto& state = *static_cast<callback_capture*>(context);
    const exclusive_lock lock{state.lock_};
    const auto now = capture_window::clock::now();
    if (state.count_ >= state.samples_.size()) {
        if (now < state.window_.deadline()) {
            ++state.drops_;
        }
        return;
    }
    if (!state.descriptor_ || !state.window_.accept(now)) {
        return;
    }
    const auto& descriptor = *state.descriptor_;
    const auto sample = inspect_reading(*reading, descriptor, &state.resolver_, state.options_);
    if (sample.gamepad_getter_attempted && !sample.gamepad_available) {
        ++state.missing_gamepad_;
    }
    if (sample.controller_buttons_attempted &&
        sample.returned_button_count < descriptor.button_count) {
        ++state.short_buttons_;
    }
    if (sample.contact_count_truncated) {
        ++state.truncated_contacts_;
    }
    reading->AddRef();
    state.readings_[state.count_].reset(reading);
    state.samples_[state.count_++] = sample;
}

gameinput::IGameInputReading* callback_capture::first_reading() noexcept {
    const exclusive_lock lock{lock_};
    return readings_.front().get();
}

gameinput::IGameInputReading* callback_capture::next_bootstrap_reading() noexcept {
    const exclusive_lock lock{lock_};
    return bootstrap_cursor_ < count_ ? readings_[bootstrap_cursor_++].get() : nullptr;
}

bool callback_capture::dropped_readings() noexcept {
    const exclusive_lock lock{lock_};
    return drops_ != 0U;
}

capture_window callback_capture::window() noexcept {
    const exclusive_lock lock{lock_};
    return window_;
}

const device_report* callback_capture::descriptor() const noexcept {
    return descriptor_ ? &*descriptor_ : nullptr;
}

callback_capture_view callback_capture::view(std::vector<reading_view>& records, bool gyro) const {
    records.clear();
    records.reserve(count_);
    for (std::size_t index = 0U; index < count_; ++index) {
        records.push_back(reading_view{.data = std::cref(samples_[index]),
            .canonical_identity = canonical_identity(*readings_[index])});
    }
    return {.records = records,
        .filter_input_kind = static_cast<std::uint32_t>(options_.kinds),
        .gyroscope_mode = gyro,
        .touch_diagnostics = options_.touch_details,
        .drops = drops_,
        .missing_gamepad = missing_gamepad_,
        .short_button_state = short_buttons_,
        .truncated_contacts = truncated_contacts_};
}

} // namespace inputnext::input_qualification::diagnostic
