#pragma once

#include "service_test_helpers.hpp"
#include "support/xinput/controlled_event_source.hpp"
#include "support/xinput/event_fixture.hpp"
#include "support/xinput/test_ports.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/xinput.hpp>

#include <chrono>
#include <cstdint>
#include <thread>

namespace inputnext::xinput_test_support {

struct event_service_fixture final {
    static constexpr std::uint64_t qpc_frequency = 1000U;

    manual_focus_fixture focus_state;
    registry_fixture devices;
    metadata_source metadata;
    controlled_event_source events;
    xinput::service service{focus_state.observer(), metadata, events, qpc_frequency};

    [[nodiscard]] xinput::assignment assign(const test_connection& connection) {
        return xinput_test_support::assign(service, connection);
    }
};

[[nodiscard]] inline bool wait_until(const auto& predicate,
    std::chrono::milliseconds timeout = std::chrono::milliseconds{2000}) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::yield();
    }
    return predicate();
}

[[nodiscard]] inline gamepad_state with_buttons(button_mask buttons) noexcept {
    return gamepad_state{.buttons = buttons};
}

} // namespace inputnext::xinput_test_support
