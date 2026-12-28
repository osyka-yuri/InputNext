#include "input_qualification/callback_subscriptions.hpp"
#include "input_qualification/capture_outcome.hpp"
#include "input_qualification/capture_window.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
using inputnext::input_qualification::diagnostic::callback_subscriptions;
using inputnext::input_qualification::diagnostic::capture_status;
using inputnext::input_qualification::diagnostic::capture_window;

TEST_CASE("input_qualification.first_reading_starts_the_entire_requested_interval",
    "[unit][gameinput][probe][gyro]") {
    const capture_window::time_point start{};
    capture_window window{start, 1s};
    const auto arrival = start + capture_window::startup_timeout - 1us;
    REQUIRE_FALSE(window.started());
    REQUIRE(window.accept(arrival));
    CHECK(window.started());
    CHECK(window.deadline() == arrival + 1s);
    CHECK(window.callback_span() == 0us);
    REQUIRE(window.accept(arrival + 999ms));
    CHECK_FALSE(window.accept(arrival + 1s));
    CHECK_FALSE(window.accept(arrival + 2s));
    CHECK(window.callback_span() == 999ms);
    CHECK(window.startup_wait(arrival + 2s) == arrival - start);
}

TEST_CASE("input_qualification.discovery_timeout_rejects_late_callbacks",
    "[unit][gameinput][probe][gyro]") {
    const capture_window::time_point start{};
    capture_window window{start, 60s};
    const auto timeout = start + capture_window::startup_timeout;
    CHECK(window.deadline() == timeout);
    CHECK_FALSE(window.accept(timeout));
    CHECK_FALSE(window.accept(timeout + 20ms));
    CHECK_FALSE(window.started());
    CHECK(window.startup_wait(timeout) == capture_window::startup_timeout);
    CHECK(window.callback_span() == 0us);
}

TEST_CASE("input_qualification.drain_attempts_each_token_once_in_reading_then_device_order",
    "[unit][gameinput][probe]") {
    std::array<std::uint64_t, 2U> order{};
    std::size_t calls{};
    std::uint64_t errors{};
    {
        callback_subscriptions registrations{[&](std::uint64_t token) noexcept {
            if (calls < order.size()) {
                order[calls] = token;
            }
            ++calls;
            return token == 9U;
        }};
        registrations.record_device(true, 9U);
        registrations.record_reading(true, 13U);
        registrations.drain();
        registrations.drain();
        errors = registrations.unregistration_errors();
    }
    CHECK(calls == 2U);
    CHECK(order == std::array<std::uint64_t, 2U>{13U, 9U});
    CHECK(errors == 1U);
}

TEST_CASE("input_qualification.failed_registration_without_token_needs_no_unregistration",
    "[unit][gameinput][probe]") {
    std::size_t calls{};
    std::uint64_t errors{};
    {
        callback_subscriptions registrations{[&](std::uint64_t) noexcept {
            ++calls;
            return true;
        }};
        registrations.record_device(false, 0U);
        registrations.record_reading(false, 0U);
        registrations.drain();
        errors = registrations.unregistration_errors();
    }
    CHECK(calls == 0U);
    CHECK(errors == 0U);
}

TEST_CASE("input_qualification.partial_device_registration_is_released_on_unwind",
    "[unit][gameinput][probe]") {
    std::uint64_t released{};
    std::size_t calls{};
    const auto capture = [&] {
        callback_subscriptions registrations{[&](std::uint64_t token) noexcept {
            released = token;
            ++calls;
            return true;
        }};
        registrations.record_device(false, 17U);
        registrations.record_reading(false, 0U);
        throw std::runtime_error{"capture failed"};
    };
    REQUIRE_THROWS_AS(capture(), std::runtime_error);
    CHECK(calls == 1U);
    CHECK(released == 17U);
}

TEST_CASE("input_qualification.capture_outcome_maps_status_and_exit_code_together",
    "[unit][gameinput][probe]") {
    const auto initialization_failed = capture_status{.initialized = false}.outcome();
    CHECK(initialization_failed.startup_status == "initialization_failed");
    CHECK(initialization_failed.exit_code == 3);

    const auto completed =
        capture_status{.device_observed = true, .reading_observed = true}.outcome();
    CHECK(completed.startup_status == "started");
    CHECK(completed.exit_code == 0);

    const auto registration_failed =
        capture_status{.registration_errors = 1U, .device_observed = true, .reading_observed = true}
            .outcome();
    CHECK(registration_failed.startup_status == "registration_failed");
    CHECK(registration_failed.exit_code == 3);

    const auto device_timeout = capture_status{}.outcome();
    CHECK(device_timeout.startup_status == "device_not_observed");
    CHECK(device_timeout.exit_code == 5);

    const auto reading_timeout = capture_status{.device_observed = true}.outcome();
    CHECK(reading_timeout.startup_status == "no_reading");
    CHECK(reading_timeout.exit_code == 6);

    const auto unregister_failed_after_reading = capture_status{.unregistration_errors = 1U,
        .device_observed = true,
        .reading_observed = true}
                                                     .outcome();
    CHECK(unregister_failed_after_reading.startup_status == "started");
    CHECK(unregister_failed_after_reading.exit_code == 3);

    const auto unregister_failed_during_timeout =
        capture_status{.unregistration_errors = 1U, .device_observed = true}.outcome();
    CHECK(unregister_failed_during_timeout.startup_status == "no_reading");
    CHECK(unregister_failed_during_timeout.exit_code == 3);
}
} // namespace
