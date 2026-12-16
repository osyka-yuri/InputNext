#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"
#include "runtime/system_input/bridge.hpp"
#include "runtime/system_input/pipe_name.hpp"

#include "values/required_value.hpp"
#include <Windows.h>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace inputnext::system_input {
namespace {

[[nodiscard]] bool wait_for_grant(const bridge& delivery, const std::uint64_t generation) noexcept {
    const auto deadline = GetTickCount64() + 5'000U;
    while (delivery.grant() != generation) {
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(1U);
    }
    return true;
}

} // namespace

TEST_CASE("runtime.system_input.bridge_uses_the_canonical_local_pipe_name",
    "[integration][runtime][system-input][bridge]") {
    constexpr detail::pipe_id id{0x01U,
        0x23U,
        0x45U,
        0x67U,
        0x89U,
        0xabU,
        0xcdU,
        0xefU,
        0xfeU,
        0xdcU,
        0xbaU,
        0x98U,
        0x76U,
        0x54U,
        0x32U,
        0x10U};
    constexpr std::wstring_view name{
        LR"(\\.\pipe\InputNext.Delivery.0123456789abcdeffedcba9876543210)"};
    REQUIRE(detail::pipe_name(id) == name);
    REQUIRE(detail::parse_pipe_name(name) == id);
}

TEST_CASE("runtime.system_input.bridge_rejects_noncanonical_pipe_names",
    "[integration][runtime][system-input][bridge]") {
    const auto name = detail::pipe_name(detail::pipe_id{});
    REQUIRE_FALSE(detail::parse_pipe_name(L""));
    REQUIRE_FALSE(detail::parse_pipe_name(LR"(C:\temp\inputnext.txt)"));
    REQUIRE_FALSE(detail::parse_pipe_name(
        LR"(\\x\pipe\InputNext.Delivery.00000000000000000000000000000000)"));
    REQUIRE_FALSE(detail::parse_pipe_name(
        LR"(\\.\pipe\InputNext.delivery.00000000000000000000000000000000)"));
    REQUIRE_FALSE(detail::parse_pipe_name(name.substr(0U, name.size() - 1U)));
    REQUIRE_FALSE(detail::parse_pipe_name(name + L"0"));
    REQUIRE_FALSE(detail::parse_pipe_name(name + LR"(\..\other)"));
    for (const auto invalid : {L'A', L'g', L'/', L'\\', L'.', L'\0', L'\uff10'}) {
        auto malformed = name;
        malformed[detail::pipe_prefix.size()] = invalid;
        REQUIRE_FALSE(detail::parse_pipe_name(malformed));
        malformed = name;
        malformed.back() = invalid;
        REQUIRE_FALSE(detail::parse_pipe_name(malformed));
    }
}

TEST_CASE("runtime.system_input.bridge_preserves_delayed_tap_qpc_and_button_order",
    "[integration][runtime][system-input][bridge][system-input-process]") {
    input::program_builder builder;
    REQUIRE(builder.set(input::source::face_bottom,
        input::route{.kind = input::target_kind::keyboard, .key = 0x3fU}));
    REQUIRE(builder.set(input::source::tap,
        input::route{.kind = input::target_kind::keyboard, .key = 0x40U}));
    const auto mappings = test::required_value(builder.build());
    const auto delivery =
        bridge::create(std::filesystem::path{INPUTNEXT_SYSTEM_INPUT_BRIDGE_PEER_EXECUTABLE},
            mappings);
    REQUIRE(delivery);
    delivery->start();
    REQUIRE(wait_for_grant(*delivery, 7U));

    LARGE_INTEGER frequency{};
    LARGE_INTEGER now{};
    REQUIRE(QueryPerformanceFrequency(&frequency) != FALSE);
    REQUIRE(QueryPerformanceCounter(&now) != FALSE);
    REQUIRE(frequency.QuadPart > 0);
    REQUIRE(now.QuadPart > frequency.QuadPart);
    const auto stamp = static_cast<std::uint64_t>(now.QuadPart);
    const auto ticks = static_cast<std::uint64_t>(frequency.QuadPart);
    const auto send_tap = [&](const std::uint64_t age_ms, const std::uint64_t token) {
        delivery->submit({.kind = frame_kind::observation,
            .generation = 7U,
            .connection = 1U,
            .observation_qpc = stamp - ((ticks * age_ms) / 1000U),
            .tap_token = token,
            .gesture = input::system_binding_kind::tap});
    };
    delivery->submit({.kind = frame_kind::observation,
        .generation = 7U,
        .connection = 1U,
        .observation_qpc = stamp,
        .active = 1U,
        .held = held_update::replace});
    send_tap(212U, 12U);
    send_tap(270U, 13U);
    delivery->submit({.kind = frame_kind::observation,
        .generation = 7U,
        .connection = 1U,
        .observation_qpc = stamp,
        .held = held_update::replace});

    // Only the isolated test peer can grant generation 8 after validating all wire fields.
    REQUIRE(wait_for_grant(*delivery, 8U));
    delivery->close();
}

} // namespace inputnext::system_input
