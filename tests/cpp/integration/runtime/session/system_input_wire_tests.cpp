#include "input/gyro_settings.hpp"
#include "input/keyboard_key.hpp"
#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"
#include "runtime/system_input/bridge_configuration.hpp"
#include "runtime/system_input/wire.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>

namespace inputnext::system_input::wire {
namespace {

constexpr const char* wire_vectors =
#include "system_input/wire_vectors.inc"
    ;

constexpr auto scan_codes = std::to_array<std::uint16_t>({
#include "keyboard/scan_codes.inc"
});

constexpr std::uint64_t generation{0x0102'0304'0506'0708};
constexpr std::uint64_t sequence{0x1112'1314'1516'1718};
constexpr std::uint64_t connection{0x2122'2324'2526'2728};
constexpr std::uint64_t captured_qpc{0x3132'3334'3536'3738};

static_assert(static_cast<std::uint8_t>(system_binding_kind::none) == 0U);
static_assert(static_cast<std::uint8_t>(system_binding_kind::physical) == 1U);
static_assert(static_cast<std::uint8_t>(system_binding_kind::swipe_left) == 2U);
static_assert(static_cast<std::uint8_t>(system_binding_kind::two_finger_tap) == 7U);
static_assert(
    input::indexed_gesture_kind(0U) == std::bit_cast<system_binding_kind>(std::uint8_t{0x80U}));
static_assert(
    input::indexed_gesture_kind(63U) == std::bit_cast<system_binding_kind>(std::uint8_t{0xbfU}));
static_assert(
    input::indexed_gesture_kind(input::system_binding_capacity) == system_binding_kind::none);
static_assert(input::is_indexed_gesture(std::bit_cast<system_binding_kind>(std::uint8_t{0xbfU})));
static_assert(!input::is_indexed_gesture(system_binding_kind::tap));

[[nodiscard]] handshake mixed_configuration() {
    handshake hello{.type = kind::hello};
    for (std::size_t index{}; index < hello.nonce.size(); ++index) {
        hello.nonce[index] = static_cast<std::uint8_t>(index * 17U);
    }
    auto& config = hello.configuration;
    config.bindings[0] = {.kind = system_binding_kind::physical, .count = 3U};
    config.bindings[1] = {.kind = system_binding_kind::physical,
        .touch_dependent = true,
        .first = 3U,
        .count = 1U};
    config.bindings[2] = {.kind = system_binding_kind::tap, .first = 4U, .count = 2U};
    config.actions[0] = {.kind = system_action_kind::key, .value = 0x1dU};
    config.actions[1] = {.kind = system_action_kind::wheel, .value = 1U};
    config.actions[2] = {.kind = system_action_kind::key, .value = 0x3fU};
    config.actions[3] = {.kind = system_action_kind::wheel, .value = 4U};
    config.actions[4] = {.kind = system_action_kind::mouse, .value = 1U};
    config.actions[5] = {.kind = system_action_kind::key, .value = 0x39U};
    config.binding_count = 3U;
    config.action_count = 6U;
    config.pointer_enabled = true;
    config.scroll_enabled = true;
    config.drag_enabled = true;
    return hello;
}

template <typename Frame>
void check_encoding(const Frame& value, std::span<const std::uint8_t> expected) {
    frame_buffer output;
    output.fill(0xaaU);
    std::size_t size{};
    REQUIRE(encode(value, output, size));
    REQUIRE(size == expected.size());
    CHECK(std::ranges::equal(expected, std::span{output}.first(size)));
    CHECK(output[size] == 0xaaU);
}

} // namespace

TEST_CASE("runtime.system_input.wire_matches_shared_rust_vectors",
    "[integration][runtime][system-input][wire]") {
    std::istringstream vectors{wire_vectors};
    std::string name;
    char acceptance{};
    std::string hex;
    std::size_t valid{};
    std::size_t invalid{};
    while (vectors >> name >> acceptance >> hex) {
        CAPTURE(name);
        REQUIRE(hex.size() % 2U == 0U);
        const auto size = hex.size() / 2U;
        frame_buffer bytes{};
        REQUIRE(size >= header_size);
        REQUIRE(size <= bytes.size());
        for (std::size_t offset{}; offset < size; ++offset) {
            const auto* first = hex.data() + (offset * 2U);
            const auto result = std::from_chars(first, first + 2, bytes[offset], 16);
            REQUIRE(result.ec == std::errc{});
            REQUIRE(result.ptr == first + 2);
        }
        handshake startup{};
        message runtime{};
        const bool accepts_startup = decode(bytes.data(), size, startup);
        const bool accepts_runtime = decode(bytes.data(), size, runtime);
        if (acceptance == '-') {
            CHECK_FALSE(accepts_startup);
            CHECK_FALSE(accepts_runtime);
            ++invalid;
            continue;
        }
        REQUIRE(acceptance == '+');
        REQUIRE(accepts_startup != accepts_runtime);
        ++valid;
        const auto expected = std::span<const std::uint8_t>{bytes}.first(size);
        if (accepts_startup) {
            check_encoding(startup, expected);
        } else {
            check_encoding(runtime, expected);
        }
        if (name == "hello_mixed") {
            check_encoding(mixed_configuration(), expected);
        }
        if (name == "observation_mixed") {
            constexpr message mixed{
                .type = kind::observation,
                .generation = generation,
                .sequence = sequence,
                .connection = connection,
                .observation_qpc = captured_qpc,
                .held = held_update::replace,
                .active = 1U,
                .wheel_edges = 2U,
                .gesture = system_binding_kind::tap,
                .tap_token = 17U,
            };
            CHECK(runtime == mixed);
        }
        if (name == "hello_full_catalogue") {
            const auto masks = inspect(startup.configuration);
            if (!masks.has_value()) {
                FAIL("The full catalogue is valid");
                return;
            }
            CHECK(startup.configuration.binding_count == 64U);
            CHECK(startup.configuration.action_count == 255U);
            CHECK(masks->held == (std::uint64_t{1U} << 63U));
            CHECK(masks->wheel_only == (masks->held - 1U));
        }
    }
    CHECK(valid > 0U);
    CHECK(invalid > 0U);
}

TEST_CASE("runtime.system_input.ready_confirms_every_ordered_action_and_binding",
    "[integration][runtime][system-input][wire]") {
    const auto hello = mixed_configuration();
    auto ready = hello;
    ready.type = kind::ready;
    CHECK(ready_matches_hello(hello, ready));

    SECTION("reordered actions") {
        std::swap(ready.configuration.actions[0], ready.configuration.actions[2]);
    }
    SECTION("changed binding flags") {
        ready.configuration.bindings[0].touch_dependent = true;
    }
    SECTION("altered nonce") {
        ready.nonce[0] = 19U;
    }
    SECTION("altered options") {
        ready.configuration.scroll_enabled = false;
    }
    CHECK(ready.configuration.binding_count == hello.configuration.binding_count);
    CHECK_FALSE(ready_matches_hello(hello, ready));
}

TEST_CASE("runtime.system_input.indexed_gesture_codes_match_their_catalogue_slots",
    "[integration][runtime][system-input][wire]") {
    handshake hello{.type = kind::hello};
    auto& config = hello.configuration;
    config.bindings[0] = {.kind = system_binding_kind::physical, .count = 1U};
    config.bindings[1] = {.kind = input::indexed_gesture_kind(1U), .first = 1U, .count = 1U};
    config.actions[0] = {.kind = system_action_kind::key, .value = 0x1dU};
    config.actions[1] = {.kind = system_action_kind::key, .value = 0x3fU};
    config.binding_count = 2U;
    config.action_count = 2U;
    REQUIRE(inspect(config).has_value());

    auto ready = hello;
    ready.type = kind::ready;
    CHECK(ready_matches_hello(hello, ready));

    config.bindings[1].kind = input::indexed_gesture_kind(0U);
    CHECK_FALSE(inspect(config).has_value());
    config.bindings[1].kind = input::indexed_gesture_kind(1U);
    config.bindings[1].touch_dependent = true;
    CHECK_FALSE(inspect(config).has_value());

    handshake indexed_drag{.type = kind::hello};
    indexed_drag.configuration.bindings[0] = {.kind = input::indexed_gesture_kind(0U), .count = 1U};
    indexed_drag.configuration.actions[0] = {.kind = system_action_kind::mouse, .value = 1U};
    indexed_drag.configuration.binding_count = 1U;
    indexed_drag.configuration.action_count = 1U;
    indexed_drag.configuration.pointer_enabled = true;
    indexed_drag.configuration.drag_enabled = true;
    CHECK_FALSE(inspect(indexed_drag.configuration).has_value());

    const auto indexed = input::indexed_gesture_kind(1U);
    message observation{.type = kind::observation,
        .generation = 1U,
        .sequence = 1U,
        .connection = 1U,
        .observation_qpc = 1U,
        .held = held_update::unchanged,
        .gesture = indexed};
    frame_buffer bytes{};
    std::size_t size{};
    config.bindings[1].touch_dependent = false;
    CHECK(encode(observation, bytes, size));
    observation.tap_token = 1U;
    CHECK_FALSE(encode(observation, bytes, size));
}

TEST_CASE("runtime.system_input.bridge_rejects_an_unconfigured_indexed_gesture",
    "[integration][runtime][system-input][wire]") {
    const auto indexed = input::indexed_gesture_kind(1U);
    input::program_builder builder;
    builder.set_gyro(input::gyro_settings{.enabled = true});
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The gyro settings compile");
        return;
    }
    const auto unconfigured = detail::bridge_configuration::from_program(*mappings);
    if (!unconfigured.has_value()) {
        FAIL("The empty gesture catalogue is valid with pointer support");
        return;
    }
    CHECK(!unconfigured->allows(frame{.kind = frame_kind::observation, .gesture = indexed}));
}

TEST_CASE("runtime.system_input.the_bridge_admits_binding_masks_by_the_installed_catalogue",
    "[integration][runtime][system-input][wire]") {
    input::program_builder builder;
    constexpr input::route wheel{.kind = input::target_kind::wheel,
        .wheel = input::wheel_direction::up};
    constexpr input::route key{.kind = input::target_kind::keyboard, .key = 0x3fU};
    constexpr std::array mixed{key, wheel};
    // The declared order differs from the source enum order.
    REQUIRE(builder.set(input::source::face_right, wheel));
    REQUIRE(builder.set(input::source::face_bottom, mixed));
    REQUIRE(builder.set(input::source::tap, key));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto configuration = detail::bridge_configuration::from_program(*mappings);
    if (!configuration.has_value()) {
        FAIL("The catalogue matches the bridge contract");
        return;
    }
    const auto hello = configuration->hello({});
    REQUIRE(hello.configuration.binding_count == 3U);
    CHECK(hello.configuration.bindings[0].count == 1U);
    CHECK(hello.configuration.bindings[1].count == 2U);
    CHECK(hello.configuration.bindings[2].kind == system_binding_kind::tap);
    CHECK_FALSE(hello.configuration.bindings[2].touch_dependent);

    frame event{.kind = frame_kind::observation,
        .active = 2U,
        .wheel_edges = 1U,
        .tap_token = 17U,
        .held = held_update::replace,
        .gesture = system_binding_kind::tap};
    CHECK(configuration->allows(event));
    event.active = 1U;
    CHECK_FALSE(configuration->allows(event));
    event.active = 4U;
    CHECK_FALSE(configuration->allows(event));
    event.active = 2U;
    event.wheel_edges = 2U;
    CHECK_FALSE(configuration->allows(event));
    event.wheel_edges = std::uint64_t{1U} << 63U;
    CHECK_FALSE(configuration->allows(event));
    event.wheel_edges = 1U;
    event.gesture = system_binding_kind::swipe_left;
    event.tap_token = 0U;
    CHECK_FALSE(configuration->allows(event));
}

TEST_CASE("runtime.system_input.gyro_only_profiles_enable_existing_relative_mouse_frames",
    "[integration][runtime][system-input][wire][gyro]") {
    input::program_builder builder;
    builder.set_gyro(input::gyro_settings{.enabled = true});
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The gyro settings compile");
        return;
    }
    const auto configuration = detail::bridge_configuration::from_program(*mappings);
    if (!configuration.has_value()) {
        FAIL("The gyro catalogue matches the bridge contract");
        return;
    }
    const auto hello = configuration->hello({});
    CHECK(hello.configuration.pointer_enabled);
    CHECK(!hello.configuration.scroll_enabled);
    CHECK(!hello.configuration.drag_enabled);
    CHECK(hello.configuration.binding_count == 0U);
    CHECK(configuration->allows(frame{.kind = frame_kind::pointer_ready}));
    CHECK(configuration->allows(frame{.kind = frame_kind::move}));
    CHECK(configuration->allows(frame{.kind = frame_kind::pointer_lost}));
    CHECK(!configuration->allows(frame{.kind = frame_kind::scroll}));
    CHECK(!configuration->allows(frame{.kind = frame_kind::drag}));
}

TEST_CASE("runtime.system_input.scan_codes_match_shared_rust_catalogue",
    "[integration][runtime][system-input][wire]") {
    static_assert(std::ranges::is_sorted(scan_codes));
    auto hello = mixed_configuration();
    for (std::uint32_t index{}; index <= std::numeric_limits<std::uint16_t>::max(); ++index) {
        const auto id = static_cast<std::uint16_t>(index);
        const bool accepted = std::ranges::binary_search(scan_codes, id);
        if (input::valid_keyboard_key(id) != accepted) {
            CAPTURE(id);
            FAIL("Physical key differs from the shared catalogue");
        }
    }
    for (const auto id : scan_codes) {
        hello.configuration.actions[0].value = id;
        // Keep the fixture free of same-rule duplicates as it visits each supported key.
        hello.configuration.actions[2].value = id == 0x3fU ? 0x1dU : 0x3fU;
        frame_buffer frame{};
        std::size_t size{};
        REQUIRE(encode(hello, frame, size));
        handshake decoded{};
        REQUIRE(decode(frame.data(), size, decoded));
        CHECK(decoded.configuration.actions[0].value == id);
    }
}

} // namespace inputnext::system_input::wire
