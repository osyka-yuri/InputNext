#include <GameInput.h>
#include <Windows.h>

#include "bootstrap.hpp"
#include "callback_capture.hpp"
#include "capture_outcome.hpp"
#include "capture_report.hpp"
#include "capture_session.hpp"
#include "capture_window.hpp"
#include "gameinput/native/reading_callback_kinds.hpp"
#include "gameinput/reading_capture.hpp"
#include "gameinput_observation.hpp"
#include "gyroscope_capture.hpp"
#include "input/program.hpp"
#include "native_capture.hpp"
#include "runtime_api.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace inputnext::input_qualification::diagnostic {
namespace {

[[nodiscard]] std::string_view computer_architecture() noexcept {
#ifdef _M_X64
    return "x64";
#elifdef _M_IX86
    return "x86";
#else
    return "unknown";
#endif
}

[[nodiscard]] report_context make_report_context(const runtime_api& runtime,
    const capture_options& options,
    capture_status status) noexcept {
    return {.capture_seconds = options.seconds,
        .status = status,
        .sdk_version = INPUTNEXT_GAMEINPUT_SDK_VERSION,
        .runtime_file_version = runtime.file_version,
        .runtime_path = runtime.path,
        .architecture = computer_architecture(),
        .raw_usb_requested = options.dualsense_usb_raw};
}

[[nodiscard]] int save_report(const std::filesystem::path& path, const report_context& report) {
    std::ofstream output{path, std::ios::binary};
    if (!output) {
        throw std::runtime_error("cannot open requested output path");
    }
    write_capture_report(output, report);
    output.close();
    if (!output) {
        throw std::runtime_error("failed while writing the requested output file");
    }
    return report.status.outcome().exit_code;
}

void update_bootstrap_status(const bootstrap_attempt_result attempt,
    std::string_view& status) noexcept {
    switch (attempt) {
    case bootstrap_attempt_result::not_requested:
        status = "not_requested";
        break;
    case bootstrap_attempt_result::invalid_click_index:
        status = "invalid_click_index_for_observed_button_count";
        break;
    case bootstrap_attempt_result::waiting_for_source_baseline:
        status = "waiting_for_source_baseline";
        break;
    case bootstrap_attempt_result::waiting_for_click_held:
        status = "waiting_for_click_held";
        break;
    case bootstrap_attempt_result::not_due:
        break;
    case bootstrap_attempt_result::recorded:
        status = "collecting_production_cursor_measurements";
        break;
    case bootstrap_attempt_result::capacity_exhausted:
        status = "attempt_capacity_exhausted";
        break;
    }
}

class capture_session final {
public:
    capture_session(const runtime_api& runtime, const capture_options& options)
        : runtime_(runtime),
          options_(options),
          callbacks_(*runtime.input, std::chrono::seconds{options.seconds}),
          bootstrap_(options.bootstrap_click_index) {
        readings_.touch_details = options.touch_details();
    }

    [[nodiscard]] int run();

private:
    void select_device();
    void advance();
    [[nodiscard]] int write_report(capture_window::time_point stopped, capture_status status);

    const runtime_api& runtime_;
    const capture_options& options_;
    callback_capture callbacks_;
    gameinput::IGameInputDevice* device_{}; // Borrowed from the retained device event.
    reading_options readings_{};
    native_capture history_;
    native_capture tail_;
    gyroscope_capture gyro_;
    bootstrap_measurement bootstrap_;
    std::string_view bootstrap_status_{"not_requested"};
    std::uint64_t registration_errors_{};
};

void capture_session::select_device() {
    while (auto* candidate = callbacks_.next_connected_device()) {
        if (!candidate->IsConnected()) {
            continue;
        }
        auto descriptor = inspect_device(*candidate, options_.dualsense_usb_raw);
        if (options_.gyro) {
            if (!gyro_.select_usb_device(*candidate,
                    runtime_.input_runtime_version,
                    descriptor.pnp_path)) {
                continue;
            }
            const auto& profile = gyro_.profile();
            // Enabling gyro in TOML preserves the default mechanical touchpad mappings.
            auto capture =
                gameinput_detail::select_reading_capture(input::program::defaults(), profile);
            capture.gyro = profile.gyro_capable;
            capture.touch_click |= readings_.touch_details;
            readings_.kinds = gameinput_detail::reading_callback_kinds(capture);
        }
        device_ = candidate;
        history_ = native_capture{readings_};
        bootstrap_.configure(descriptor);
        if (bootstrap_.requested()) {
            bootstrap_status_ = bootstrap_.click_index_valid()
                                    ? "waiting_for_source_baseline"
                                    : "invalid_click_index_for_observed_button_count";
        }
        if (FAILED(callbacks_.watch_readings(*device_, std::move(descriptor), readings_))) {
            ++registration_errors_;
        }
        return;
    }
}

void capture_session::advance() {
    if (device_ == nullptr) {
        select_device();
    }
    const auto* descriptor = callbacks_.descriptor();
    if (device_ == nullptr || descriptor == nullptr || registration_errors_ != 0U) {
        return;
    }
    if (options_.gyro) {
        gyro_.poll(*runtime_.input, *device_);
    }
    if (auto* first = callbacks_.first_reading()) {
        history_.advance(*runtime_.input, *device_, *descriptor, *first);
    }
    if (bootstrap_.click_index_valid()) {
        while (auto* reading = callbacks_.next_bootstrap_reading()) {
            bootstrap_.observe_reading(reading);
        }
        if (callbacks_.dropped_readings()) {
            bootstrap_status_ = "callback_capture_lost_no_further_attempts";
            return;
        }
        update_bootstrap_status(bootstrap_.try_attempt(runtime_.input, device_), bootstrap_status_);
    }
}

int capture_session::run() {
    const auto registration = callbacks_.watch_devices();
    if (FAILED(registration)) {
        ++registration_errors_;
        std::wcerr << L"RegisterDeviceCallback failed: 0x" << std::hex
                   << static_cast<unsigned long>(registration) << L"\n";
    }

    bool announced = false;
    while (registration_errors_ == 0U) {
        // Sample the clock before taking the snapshot. A concurrent first reading can extend
        // the deadline from discovery to recording, even at the very end of discovery.
        const auto now = capture_window::clock::now();
        const auto window = callbacks_.window();
        if (window.started() && !announced) {
            std::wcout << L"Capture started for " << options_.seconds
                       << (options_.seconds == 1U ? L" second.\n" : L" seconds.\n") << std::flush;
            announced = true;
        }
        if (now >= window.deadline()) {
            break;
        }
        advance();
        std::this_thread::sleep_until(
            std::min(window.deadline(), now + std::chrono::milliseconds{5}));
    }
    const auto stopped = capture_window::clock::now();
    callbacks_.drain();
    const auto* descriptor = callbacks_.descriptor();
    const capture_status status{.registration_errors = registration_errors_,
        .unregistration_errors = callbacks_.unregistration_errors(),
        .device_observed = descriptor != nullptr,
        .reading_observed = callbacks_.window().started()};
    if (device_ != nullptr && descriptor != nullptr && status.registration_errors == 0U &&
        status.unregistration_errors == 0U) {
        history_.finish(*runtime_.input, *device_, *descriptor);
        tail_ = native_capture::read_tail(*runtime_.input, *device_, *descriptor, readings_);
    }
    if (!announced) {
        std::wcerr << L"Capture did not start. See the diagnostic report.\n";
    }
    return write_report(stopped, status);
}

int capture_session::write_report(capture_window::time_point stopped, capture_status status) {
    const auto* descriptor = callbacks_.descriptor();
    if (descriptor == nullptr && bootstrap_.requested()) {
        bootstrap_status_ = "no_matching_device_observed";
    }
    const auto window = callbacks_.window();
    std::vector<reading_view> callback_records;
    std::vector<reading_view> native_records;
    std::vector<reading_view> tail_records;
    auto report = make_report_context(runtime_, options_, status);
    report.startup_wait = window.startup_wait(stopped);
    report.callback_span = window.callback_span();
    report.device_event_drops = callbacks_.device_drops();
    report.device = descriptor;
    report.gyro = options_.gyro ? &gyro_ : nullptr;
    report.callbacks = callbacks_.view(callback_records, options_.gyro);
    report.native_forward = history_.view(native_records);
    report.native_tail = tail_.view(tail_records);
    report.bootstrap = bootstrap_.summary(bootstrap_status_,
        descriptor != nullptr ? descriptor->button_count : 0U);
    return save_report(options_.output, report);
}

} // namespace

int report_initialization_failure(const runtime_api& runtime, const capture_options& options) {
    const gyroscope_capture gyro{};
    const bootstrap_measurement bootstrap{options.bootstrap_click_index};
    auto report = make_report_context(runtime, options, {.initialized = false});
    report.gyro = options.gyro ? &gyro : nullptr;
    report.bootstrap =
        bootstrap.summary(bootstrap.requested() ? "initialization_failed" : "not_requested", 0U);
    return save_report(options.output, report);
}

int run_capture(const runtime_api& runtime, const capture_options& options) {
    // The callback buffers are intentionally too large for the thread stack.
    const auto session = std::make_unique<capture_session>(runtime, options);
    return session->run();
}

} // namespace inputnext::input_qualification::diagnostic
