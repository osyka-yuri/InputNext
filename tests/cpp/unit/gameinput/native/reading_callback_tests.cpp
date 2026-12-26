#include "gameinput/input_profile.hpp"
#include "gameinput/native/port.hpp"
#include "gameinput/native/reading_callback_kinds.hpp"
#include "gameinput/native/reading_extraction.hpp"
#include "gameinput/reading_capture.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/gyro_settings.hpp"
#include "input/gyro_velocity.hpp"
#include "input/pointer_tracker.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"

#include <inputnext/gamepad_state.hpp>

#include <GameInput.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
namespace gameinput = GameInput::v4;

constexpr auto gamepad = static_cast<std::uint32_t>(gameinput::GameInputKindGamepad);
constexpr auto system_button = static_cast<std::uint32_t>(gameinput::GameInputKindSystemButton);
constexpr auto controller_buttons_kind =
    static_cast<std::uint32_t>(gameinput::GameInputKindControllerButton);
constexpr auto touch_mask = static_cast<std::uint32_t>(gameinput::GameInputKindTouch);
constexpr auto sensors = static_cast<std::uint32_t>(gameinput::GameInputKindSensors);

struct scripted_reading final {
    [[nodiscard]] std::uint64_t GetTimestamp() const noexcept { return timestamp; }

    [[nodiscard]] gameinput::GameInputKind GetInputKind() noexcept {
        ++input_kind_calls;
        return std::bit_cast<gameinput::GameInputKind>(kind);
    }

    [[nodiscard]] bool GetGamepadState(gameinput::GameInputGamepadState* state) noexcept {
        ++gamepad_calls;
        if (!gamepad_succeeds || state == nullptr) {
            return false;
        }
        *state = gamepad_state;
        return true;
    }

    [[nodiscard]] bool GetSystemButtonState(gameinput::GameInputSystemButtons* state) noexcept {
        ++system_button_calls;
        if (!system_buttons_succeed || state == nullptr) {
            return false;
        }
        *state = system_buttons;
        return true;
    }

    [[nodiscard]] bool GetSensorsState(gameinput::GameInputSensorsState* state) noexcept {
        ++sensor_calls;
        if (!sensors_succeed || state == nullptr) {
            return false;
        }
        *state = sensors_state;
        return true;
    }

    [[nodiscard]] std::uint32_t GetTouchContactCount(std::uint32_t surface_index) noexcept {
        ++touch_contact_count_calls;
        return surface_index == 0U ? touch_contact_count : 0U;
    }

    [[nodiscard]] std::uint32_t GetTouchSurfaceState(std::uint32_t surface_index,
        std::uint32_t count,
        gameinput::GameInputTouchContact* contacts) noexcept {
        ++touch_surface_state_calls;
        if (surface_index != 0U || count > touch_contacts.size() ||
            (count != 0U && contacts == nullptr)) {
            return 0U;
        }
        for (std::size_t index = 0U; index < count; ++index) {
            contacts[index] = touch_contacts[index];
        }
        return count;
    }

    [[nodiscard]] std::uint32_t GetControllerButtonCount() noexcept {
        ++controller_button_count_calls;
        return controller_button_count;
    }

    [[nodiscard]] std::uint32_t GetControllerButtonState(std::uint32_t count,
        bool* states) noexcept {
        ++controller_button_state_calls;
        if (count > controller_buttons.size() || (count != 0U && states == nullptr)) {
            return 0U;
        }
        for (std::uint32_t index = 0U; index < count; ++index) {
            states[index] = controller_buttons[index];
        }
        return count;
    }

    std::uint64_t timestamp{123U};
    std::uint32_t kind{};
    gameinput::GameInputGamepadState gamepad_state{};
    gameinput::GameInputSystemButtons system_buttons{};
    gameinput::GameInputSensorsState sensors_state{};
    std::array<gameinput::GameInputTouchContact, 2U> touch_contacts{};
    std::array<bool, 64U> controller_buttons{};
    std::uint32_t touch_contact_count{};
    std::uint32_t controller_button_count{};
    bool gamepad_succeeds{true};
    bool system_buttons_succeed{true};
    bool sensors_succeed{true};
    std::uint32_t input_kind_calls{};
    std::uint32_t gamepad_calls{};
    std::uint32_t system_button_calls{};
    std::uint32_t sensor_calls{};
    std::uint32_t touch_contact_count_calls{};
    std::uint32_t touch_surface_state_calls{};
    std::uint32_t controller_button_count_calls{};
    std::uint32_t controller_button_state_calls{};
};

[[nodiscard]] reading_parts extract(scripted_reading& reading,
    std::optional<native_reading_lane> lane,
    reading_capture capture) noexcept {
    return extract_reading_parts(reading, native_input_profile{}, lane, capture, [] noexcept {
        return 456U;
    });
}

[[nodiscard]] reading_parts extract(scripted_reading& reading,
    const native_input_profile& profile,
    reading_capture capture) noexcept {
    return extract_reading_parts(reading, profile, std::nullopt, capture, [] noexcept {
        return 456U;
    });
}

[[nodiscard]] constexpr std::uint32_t callback_mask(const reading_capture capture) noexcept {
    return static_cast<std::uint32_t>(reading_callback_kinds(capture));
}

TEST_CASE("gameinput.gyro_subscription_preserves_default_click_mappings",
    "[unit][gameinput][native][gyro]") {
    constexpr auto pad = gamepad | system_button;
    native_input_profile profile{.history = input_history_path::composite,
        .callback_coherent = true,
        .gyro_capable = true};
    input::program_builder builder{input::program::defaults()};
    builder.set_gyro(input::gyro_settings{.enabled = true});
    const auto mappings = builder.build();
    if (!mappings) {
        FAIL("Expected the default mappings to accept gyro activation");
        return;
    }
    const auto capture = select_reading_capture(*mappings, profile);
    CHECK(capture.touch_click);
    CHECK_FALSE(capture.pointer_contacts);
    CHECK(callback_mask(capture) == (pad | controller_buttons_kind | touch_mask | sensors));

    profile.callback_coherent = false;
    CHECK(callback_mask(select_reading_capture(*mappings, profile)) == (pad | sensors));
    profile.gyro_capable = false;
    CHECK(callback_mask(select_reading_capture(*mappings, profile)) == pad);
}

TEST_CASE("gameinput.gyro_subscription_separates_contacts_and_sensor_only_reports",
    "[unit][gameinput][native][gyro]") {
    const auto contacts_mask = callback_mask({.pointer_contacts = true});
    CHECK(contacts_mask == (gamepad | system_button | touch_mask));
    CHECK(is_sensor_only_gyro_reading(sensors));
    CHECK_FALSE(is_sensor_only_gyro_reading(sensors | gamepad));
    CHECK_FALSE(is_sensor_only_gyro_reading(sensors | touch_mask));
    CHECK_FALSE(is_sensor_only_gyro_reading(0U));
}

TEST_CASE("gameinput.native.reading_extraction_maps_multikind_callback_parts",
    "[unit][gameinput][native][gyro]") {
    scripted_reading reading{};
    reading.kind = gamepad | system_button | sensors;
    reading.gamepad_state.buttons = gameinput::GameInputGamepadA;
    reading.gamepad_state.leftThumbstickX = 0.25F;
    reading.system_buttons = gameinput::GameInputSystemButtonGuide;
    reading.sensors_state.angularVelocityInRadPerSecY = 2.0F;

    const auto parts = extract(reading, std::nullopt, reading_capture{.gyro = true});

    CHECK(parts.source_timestamp_us == 123U);
    CHECK(parts.observation_qpc == 456U);
    REQUIRE(parts.pad.has_value());
    const auto pad = parts.pad.value_or(gamepad_state{});
    CHECK(pad.buttons == static_cast<button_mask>(gamepad_button::south));
    CHECK(pad.left_stick.x == 0.25F);
    CHECK(parts.guide == std::optional<bool>{true});
    REQUIRE(parts.gyro.has_value());
    const auto gyro = parts.gyro.value_or(input::gyro_velocity{});
    CHECK(gyro.y == 2.0F);
    CHECK(reading.input_kind_calls == 1U);
    CHECK(reading.gamepad_calls == 1U);
    CHECK(reading.system_button_calls == 1U);
    CHECK(reading.sensor_calls == 1U);
}

TEST_CASE("gameinput.native.reading_extraction_suppresses_sensor_only_discrete_reads",
    "[unit][gameinput][native][gyro]") {
    scripted_reading reading{};
    reading.kind = sensors;
    reading.sensors_succeed = false;

    const auto parts = extract(reading, std::nullopt, reading_capture{.gyro = true});

    CHECK_FALSE(parts.pad.has_value());
    CHECK_FALSE(parts.guide.has_value());
    CHECK(parts.gyro_failed);
    CHECK(reading.gamepad_calls == 0U);
    CHECK(reading.system_button_calls == 0U);
    CHECK(reading.sensor_calls == 1U);
}

TEST_CASE("gameinput.native.reading_extraction_marks_failed_advertised_gamepad_reads",
    "[unit][gameinput][native][gyro]") {
    scripted_reading reading{};
    reading.kind = gamepad | sensors;
    reading.gamepad_succeeds = false;
    reading.sensors_state.angularVelocityInRadPerSecZ = -1.0F;

    const auto parts = extract(reading, std::nullopt, reading_capture{.gyro = true});

    CHECK_FALSE(parts.pad.has_value());
    CHECK(parts.gyro_failed);
    REQUIRE(parts.gyro.has_value());
    const auto gyro = parts.gyro.value_or(input::gyro_velocity{});
    CHECK(gyro.z == -1.0F);
    CHECK(reading.gamepad_calls == 1U);
    CHECK(reading.sensor_calls == 1U);
}

TEST_CASE("gameinput.native.current_reading_extraction_uses_only_requested_lane",
    "[unit][gameinput][native]") {
    scripted_reading gamepad_reading{};
    gamepad_reading.gamepad_state.buttons = gameinput::GameInputGamepadB;
    const auto gamepad_parts =
        extract(gamepad_reading, native_reading_lane::gamepad, reading_capture{});
    REQUIRE(gamepad_parts.pad.has_value());
    CHECK(gamepad_parts.guide == std::nullopt);
    CHECK(gamepad_reading.input_kind_calls == 0U);
    CHECK(gamepad_reading.gamepad_calls == 1U);
    CHECK(gamepad_reading.system_button_calls == 0U);

    scripted_reading button_reading{};
    button_reading.system_buttons = gameinput::GameInputSystemButtonGuide;
    const auto button_parts =
        extract(button_reading, native_reading_lane::system_button, reading_capture{});
    CHECK_FALSE(button_parts.pad.has_value());
    CHECK(button_parts.guide == std::optional<bool>{true});
    CHECK(button_reading.input_kind_calls == 0U);
    CHECK(button_reading.gamepad_calls == 0U);
    CHECK(button_reading.system_button_calls == 1U);
}

TEST_CASE("gameinput.native.reading_extraction_converts_touch_contacts_and_clicks",
    "[unit][gameinput][native][touch]") {
    scripted_reading reading{};
    reading.kind = gamepad | controller_buttons_kind | touch_mask;
    reading.controller_button_count = 2U;
    reading.controller_buttons[1U] = true;
    reading.touch_contact_count = 1U;
    reading.touch_contacts[0U].contactId = 7U;
    reading.touch_contacts[0U].padX = 640U;
    reading.touch_contacts[0U].padY = 360U;
    const native_input_profile profile{.history = input_history_path::callback_capture,
        .callback_coherent = true,
        .coordinates = touch_coordinate_source::surface,
        .button_count = 2U,
        .click_button = 1U,
        .surface_width = 1920U,
        .surface_height = 1080U};

    const auto parts =
        extract(reading, profile, reading_capture{.touch_click = true, .pointer_contacts = true});

    REQUIRE(parts.pointer_contacts.has_value());
    const auto contacts = parts.pointer_contacts.value_or(input::pointer_contacts_observation{});
    CHECK(contacts.status == input::observation_status::observed);
    REQUIRE(contacts.contact_count == 1U);
    CHECK(contacts.contacts[0U].id == 7U);
    CHECK(contacts.contacts[0U].x == 640.0);
    REQUIRE(parts.touch.has_value());
    const auto touch_value = parts.touch.value_or(input::touch_observation{});
    CHECK(touch_value.click_status == input::observation_status::observed);
    CHECK(touch_value.click_pressed);
    CHECK(touch_value.same_reading);
    CHECK(touch_value.source_timestamp == reading.timestamp);
    CHECK(touch_value.contact_count == 1U);
    CHECK(reading.touch_contact_count_calls == 1U);
    CHECK(reading.touch_surface_state_calls == 1U);
    CHECK(reading.controller_button_state_calls == 1U);
}

} // namespace
