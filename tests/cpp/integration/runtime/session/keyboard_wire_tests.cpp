#include "input/keyboard_key.hpp"
#include "runtime/system_input/wire.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <system_error>

namespace inputnext::keyboard::wire {
namespace {

// Each shared record contains a name, an acceptance sign and a complete frame in hex.
constexpr const char* wire_vectors =
#include "keyboard/wire_vectors.inc"
    ;

constexpr auto scan_codes = std::to_array<std::uint16_t>({
#include "keyboard/scan_codes.inc"
});

constexpr auto generation = std::uint64_t{0x0102'0304'0506'0708};
constexpr auto sequence = std::uint64_t{0x1112'1314'1516'1718};
constexpr auto connection = std::uint64_t{0x2122'2324'2526'2728};
constexpr auto observation_qpc = std::uint64_t{0x3132'3334'3536'3738};

constexpr auto expected_messages() {
    message hello{.type = kind::hello};
    for (std::size_t index{}; index < hello.nonce.size(); ++index) {
        hello.nonce[index] = static_cast<std::uint8_t>(index * 0x11U);
    }
    hello.routes = {0x001cU,
        0xe01cU,
        0x002aU,
        0xe01dU,
        0x0057U,
        0xe035U,
        0x0058U,
        0xe038U,
        0x0047U,
        0xe047U,
        0x0048U,
        0xe048U,
        0x0049U,
        0xe049U,
        0x004bU,
        0xe04bU,
        0U,
        0xe052U,
        0xe053U};

    message ready{.type = kind::ready, .nonce = hello.nonce};
    std::ranges::reverse(ready.nonce);
    return std::array{hello,
        ready,
        message{.type = kind::error, .reason = reason_bootstrap, .native_error = 0xa1b2'c3d4U},
        message{.type = kind::error, .reason = reason_busy},
        message{.type = kind::error, .reason = reason_abandoned_mutex},
        message{.type = kind::error, .reason = 4U}, // Retired wire-v1 reason remains decodable.
        message{.type = kind::error, .reason = reason_protocol},
        message{.type = kind::error, .reason = reason_delivery},
        message{.type = kind::ping, .sequence = sequence},
        message{.type = kind::pong, .sequence = sequence},
        message{.type = kind::grant, .generation = generation},
        message{.type = kind::revoke, .generation = generation},
        message{.type = kind::baseline,
            .generation = generation,
            .sequence = sequence,
            .connection = connection,
            .observation_qpc = observation_qpc},
        message{.type = kind::activity,
            .generation = generation,
            .sequence = sequence,
            .connection = connection,
            .observation_qpc = observation_qpc,
            .active_mask = 0x51234U},
        message{.type = kind::retire,
            .generation = generation,
            .sequence = sequence,
            .connection = connection},
        message{.type = kind::reset, .generation = generation},
        message{.type = kind::close},
        message{.type = kind::touch_lost,
            .generation = generation,
            .sequence = sequence,
            .connection = connection}};
}

void check_message(const message& actual, const message& expected) {
    CHECK(actual.type == expected.type);
    CHECK(actual.generation == expected.generation);
    CHECK(actual.sequence == expected.sequence);
    CHECK(actual.connection == expected.connection);
    CHECK(actual.observation_qpc == expected.observation_qpc);
    CHECK(actual.active_mask == expected.active_mask);
    CHECK(actual.reason == expected.reason);
    CHECK(actual.native_error == expected.native_error);
    CHECK(actual.nonce == expected.nonce);
    CHECK(actual.routes == expected.routes);
}

} // namespace

TEST_CASE("runtime.keyboard.wire_matches_shared_rust_vectors",
    "[integration][runtime][keyboard][wire]") {
    constexpr auto expected = expected_messages();
    std::istringstream vectors{wire_vectors};
    std::string name;
    char acceptance{};
    std::string hex;
    std::size_t valid_index{};
    while (vectors >> name >> acceptance >> hex) {
        CAPTURE(name);
        REQUIRE(hex.size() % 2U == 0U);
        const auto size = hex.size() / 2U;
        frame_buffer bytes{};
        REQUIRE(size <= bytes.size());
        for (std::size_t offset{}; offset < size; ++offset) {
            const auto* first = hex.data() + (offset * 2U);
            const auto result = std::from_chars(first, first + 2, bytes[offset], 16);
            REQUIRE(result.ec == std::errc{});
            REQUIRE(result.ptr == first + 2);
        }

        message decoded{};
        if (acceptance == '-') {
            CHECK_FALSE(decode(bytes.data(), size, decoded));
            continue;
        }
        REQUIRE(acceptance == '+');
        REQUIRE(valid_index < expected.size());
        REQUIRE(decode(bytes.data(), size, decoded));
        check_message(decoded, expected[valid_index]);

        frame_buffer output{};
        std::size_t output_size{};
        REQUIRE(encode(expected[valid_index], output, output_size));
        REQUIRE(output_size == size);
        CHECK(std::ranges::equal(bytes.begin(),
            bytes.begin() + static_cast<std::ptrdiff_t>(size),
            output.begin(),
            output.begin() + static_cast<std::ptrdiff_t>(output_size)));
        ++valid_index;
    }
    CHECK(valid_index == expected.size());
}

TEST_CASE("runtime.keyboard.scan_codes_match_shared_rust_catalogue",
    "[integration][runtime][keyboard][wire]") {
    static_assert(std::ranges::is_sorted(scan_codes));
    constexpr message hello{.type = kind::hello};
    frame_buffer frame{};
    std::size_t size{};
    REQUIRE(encode(hello, frame, size));
    for (std::uint32_t index{}; index <= std::numeric_limits<std::uint16_t>::max(); ++index) {
        const auto id = static_cast<std::uint16_t>(index);
        const bool accepted = std::ranges::binary_search(scan_codes, id);
        const auto valid_route = accepted || id == 0U;
        frame[80] = static_cast<std::uint8_t>(id & 0xffU);
        frame[81] = static_cast<std::uint8_t>(id >> 8U);
        message decoded{};
        const bool decoded_route = decode(frame.data(), size, decoded);
        if (input::valid_keyboard_key(id) != accepted || decoded_route != valid_route ||
            (decoded_route && decoded.routes.front() != id)) {
            CAPTURE(id);
            FAIL("Physical key or Hello route differs from the shared catalogue");
        }
    }
}

} // namespace inputnext::keyboard::wire
