#pragma once

#include "capture_outcome.hpp"
#include "report.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <ostream>
#include <span>
#include <string_view>

namespace inputnext::input_qualification::diagnostic {

inline constexpr std::string_view capture_report_schema = "inputnext.gameinput-qualification.v2";

inline void write_report_identity_fields(std::ostream& output) {
    output << R"("schema":")" << capture_report_schema
           << R"(","target_filter":{"vid":"054c","pids":["0ce6","0df2"]})";
}

// Leave headroom for a full 60-second capture at the measured USB rate of 250 Hz.
inline constexpr std::uint32_t max_callback_records = 16'384U;
inline constexpr std::uint32_t max_native_capture_records = max_callback_records;
inline constexpr std::uint32_t max_native_tail_records = 256U;

struct device_report;
class gyroscope_capture;

struct native_order_diagnostics final {
    std::uint64_t identity_failures{};
    std::uint64_t same_timestamp_distinct_readings{};
    std::uint64_t timestamp_order_violations{};
};

struct reading_view final {
    std::reference_wrapper<const reading_sample> data;
    std::uintptr_t canonical_identity{};
};

struct native_capture_view final {
    std::span<const reading_view> frames;
    std::uint32_t filter_input_kind{};
    bool gyro_diagnostics{};
    bool truncated{};
    std::string_view stop_reason;
    std::int32_t seed_hresult{};
    std::int32_t last_hresult{};
    std::uint64_t no_next_polls{};
    std::uint64_t transitions{};
    native_order_diagnostics order{};
    bool forward_complete{};
};

struct callback_capture_view final {
    std::span<const reading_view> records;
    std::uint32_t filter_input_kind{};
    bool gyroscope_mode{};
    bool touch_diagnostics{};
    std::uint64_t drops{};
    std::uint64_t missing_gamepad{};
    std::uint64_t short_button_state{};
    std::uint64_t truncated_contacts{};
};

struct report_context final {
    std::uint32_t capture_seconds{};
    capture_status status{};
    std::chrono::microseconds startup_wait{};
    std::chrono::microseconds callback_span{};
    std::string_view sdk_version;
    std::string_view runtime_file_version;
    std::string_view runtime_path;
    std::string_view architecture;
    std::uint64_t device_event_drops{};
    bool raw_usb_requested{};
    const device_report* device{};
    const gyroscope_capture* gyro{};
    callback_capture_view callbacks{};
    native_capture_view native_forward{};
    native_capture_view native_tail{};
    bootstrap_measurement_summary bootstrap{};
};

void write_capture_report(std::ostream& output, const report_context& report);

} // namespace inputnext::input_qualification::diagnostic
