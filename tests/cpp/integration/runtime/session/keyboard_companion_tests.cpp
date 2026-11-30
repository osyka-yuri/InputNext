#include "runtime/system_input/transport.hpp"
#include "runtime/system_input/wire.hpp"

#include <Windows.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace inputnext::keyboard {
namespace {

[[nodiscard]] wire::message test_hello() {
    wire::message hello{.type = wire::kind::hello};
    hello.nonce.fill(0x4aU);
    hello.routes.front() = 0x3fU;
    return hello;
}

[[nodiscard]] wire::message read_ping(detail::transport& transport) {
    const auto deadline = GetTickCount64() + 2'000U;
    const std::array handles{transport.read_event(), transport.process_handle()};
    for (;;) {
        std::span<const std::uint8_t> bytes;
        DWORD error{};
        if (transport.poll_frame(bytes, error)) {
            wire::message message{};
            REQUIRE(wire::decode(bytes.data(), bytes.size(), message));
            REQUIRE(message.type == wire::kind::ping);
            return message;
        }
        INFO("Windows read error: " << error);
        REQUIRE(error == WAIT_TIMEOUT);

        const auto now = GetTickCount64();
        REQUIRE(now < deadline);
        const auto wake = WaitForMultipleObjects(static_cast<DWORD>(handles.size()),
            handles.data(),
            FALSE,
            static_cast<DWORD>(deadline - now));
        INFO("Waiting for a companion ping (read event, companion exit, or timeout)");
        REQUIRE(wake == WAIT_OBJECT_0);
    }
}

} // namespace

TEST_CASE("runtime.keyboard.real_companion_replaces_an_unanswered_challenge_and_closes",
    "[integration][runtime][keyboard][process][keyboard-process]") {
    detail::transport transport;
    detail::transport_failure failure{};
    const std::filesystem::path executable{INPUTNEXT_KEYBOARD_TEST_EXECUTABLE};
    const bool connected = detail::transport::launch_and_connect(executable,
        test_hello(),
        nullptr,
        transport,
        failure);
    INFO("launch reason: " << failure.reason << ", Windows error: " << failure.native_error);
    REQUIRE(connected);

    // Control messages alone cannot request native key delivery.
    const auto first = read_ping(transport);
    CHECK(first.sequence != 0U);

    const wire::message pong{.type = wire::kind::pong, .sequence = first.sequence};
    wire::frame_buffer bytes{};
    std::size_t size{};
    DWORD error{};
    REQUIRE(wire::encode(pong, bytes, size));
    REQUIRE(transport.write_frame(bytes, size, nullptr, 250U, error));
    const auto second = read_ping(transport);
    CHECK(second.sequence > first.sequence);

    // Keep the pipe open and withhold the reply so the next challenge requires expiry.
    const auto third = read_ping(transport);
    CHECK(third.sequence > second.sequence);

    const wire::message close{.type = wire::kind::close};
    REQUIRE(wire::encode(close, bytes, size));
    REQUIRE(transport.write_frame(bytes, size, nullptr, 250U, error));
    CHECK(WaitForSingleObject(transport.process_handle(), 2'000U) == WAIT_OBJECT_0);
    DWORD exit_code{};
    REQUIRE(GetExitCodeProcess(transport.process_handle(), &exit_code) != FALSE);
    CHECK(exit_code == 0U);
}

} // namespace inputnext::keyboard
