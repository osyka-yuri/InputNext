#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>

namespace inputnext::input_qualification::diagnostic {

struct runtime_api;

struct capture_options final {
    std::uint32_t seconds{};
    std::filesystem::path output;
    std::optional<std::uint32_t> bootstrap_click_index;
    bool dualsense_usb_raw{};
    bool gyro{};

    [[nodiscard]] bool touch_details() const noexcept {
        return !gyro || dualsense_usb_raw || bootstrap_click_index.has_value();
    }
};

[[nodiscard]] int report_initialization_failure(const runtime_api& runtime,
    const capture_options& options);
[[nodiscard]] int run_capture(const runtime_api& runtime, const capture_options& options);

} // namespace inputnext::input_qualification::diagnostic
