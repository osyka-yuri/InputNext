#include "runtime/system_input/transport.hpp"
#include "runtime/system_input/wire.hpp"

#include <Windows.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace inputnext::system_input {
namespace {

enum class close_header : std::uint8_t { valid, invalid_magic, unsupported_version };

[[nodiscard]] wire::handshake test_hello() {
    wire::handshake hello{.type = wire::kind::hello};
    hello.nonce.fill(0x4aU);
    auto& catalogue = hello.configuration;
    catalogue.bindings[0] = {.kind = wire::system_binding_kind::physical, .count = 2U};
    catalogue.actions[0] = {.kind = wire::system_action_kind::key, .value = 0x3fU};
    catalogue.actions[1] = {.kind = wire::system_action_kind::mouse, .value = 5U};
    catalogue.binding_count = 1U;
    catalogue.action_count = 2U;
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

TEST_CASE("runtime.system_input.real_companion_replaces_an_unanswered_challenge_and_closes",
    "[integration][runtime][system-input][process][system-input-process]") {
    detail::transport transport;
    detail::transport_failure failure{};
    const std::filesystem::path executable{INPUTNEXT_SYSTEM_INPUT_TEST_EXECUTABLE};
    const bool connected = detail::transport::launch_and_connect(executable,
        test_hello(),
        nullptr,
        transport,
        failure);
    INFO("launch reason: " << failure.reason << ", Windows error: " << failure.native_error);
    REQUIRE(connected);

    // Control messages alone cannot request native input delivery.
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

TEST_CASE("runtime.system_input.real_companion_installs_a_full_catalogue_and_checks_headers",
    "[integration][runtime][system-input][process][system-input-process]") {
    const auto header = GENERATE(close_header::valid,
        close_header::invalid_magic,
        close_header::unsupported_version);
    CAPTURE(header);
    auto hello = test_hello();
    auto& catalogue = hello.configuration;
    catalogue.bindings[0].count = 192U;
    for (std::size_t index{1U}; index < catalogue.bindings.size(); ++index) {
        catalogue.bindings[index] = {.kind = wire::system_binding_kind::physical,
            .first = static_cast<std::uint8_t>(191U + index),
            .count = 1U};
    }
    catalogue.bindings.back().touch_dependent = true;
    for (std::size_t index{2U}; index < catalogue.actions.size(); ++index) {
        catalogue.actions[index] = {.kind = wire::system_action_kind::wheel, .value = 1U};
    }
    catalogue.actions.back() = {.kind = wire::system_action_kind::mouse, .value = 2U};
    catalogue.binding_count = static_cast<std::uint8_t>(catalogue.bindings.size());
    catalogue.action_count = static_cast<std::uint8_t>(catalogue.actions.size());

    detail::transport transport;
    detail::transport_failure failure{};
    const std::filesystem::path executable{INPUTNEXT_SYSTEM_INPUT_TEST_EXECUTABLE};
    const auto connected =
        detail::transport::launch_and_connect(executable, hello, nullptr, transport, failure);
    INFO("launch reason: " << failure.reason << ", Windows error: " << failure.native_error);
    REQUIRE(connected);
    CHECK(read_ping(transport).sequence != 0U);

    const wire::message close{.type = wire::kind::close};
    wire::frame_buffer bytes{};
    std::size_t size{};
    DWORD error{};
    REQUIRE(wire::encode(close, bytes, size));
    if (header == close_header::invalid_magic) {
        bytes[0U] = 0U;
    } else if (header == close_header::unsupported_version) {
        bytes[4U] = 2U;
    }
    REQUIRE(transport.write_frame(bytes, size, nullptr, 250U, error));
    REQUIRE(WaitForSingleObject(transport.process_handle(), 2'000U) == WAIT_OBJECT_0);
    DWORD exit_code{};
    REQUIRE(GetExitCodeProcess(transport.process_handle(), &exit_code) != FALSE);
    CHECK((exit_code == 0U) == (header == close_header::valid));
}

} // namespace inputnext::system_input
