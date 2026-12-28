#pragma once

#include <cstdint>
#include <string_view>

namespace inputnext::input_qualification::diagnostic {

struct capture_outcome final {
    std::string_view startup_status;
    int exit_code;
};

struct capture_status final {
    bool initialized{true};
    std::uint64_t registration_errors{};
    std::uint64_t unregistration_errors{};
    bool device_observed{};
    bool reading_observed{};

    [[nodiscard]] constexpr capture_outcome outcome() const noexcept {
        if (!initialized) {
            return {.startup_status = "initialization_failed", .exit_code = 3};
        }
        if (registration_errors != 0U) {
            return {.startup_status = "registration_failed", .exit_code = 3};
        }
        capture_outcome result{.startup_status = "started", .exit_code = 0};
        if (!device_observed) {
            result = {.startup_status = "device_not_observed", .exit_code = 5};
        } else if (!reading_observed) {
            result = {.startup_status = "no_reading", .exit_code = 6};
        }
        if (unregistration_errors != 0U) {
            result.exit_code = 3;
        }
        return result;
    }
};

} // namespace inputnext::input_qualification::diagnostic
