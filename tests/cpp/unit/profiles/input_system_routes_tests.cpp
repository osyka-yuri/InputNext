#include "input_parser_test_support.hpp"

#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "profiles/parser.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <inputnext/gamepad_state.hpp>

#include <array>
#include <cstdint>
#include <string_view>

using namespace inputnext;
using namespace inputnext::input;
using namespace inputnext::profiles;
using inputnext::profiles_test_support::has_diagnostic;
using inputnext::profiles_test_support::project;

namespace {

[[nodiscard]] system_action first_system_action(const program& mappings, const source input) {
    const auto& effect = mappings.rule_for(input);
    return effect.action_count == 0U ? system_action{}
                                     : mappings.system_actions()[effect.first_action];
}

} // namespace

TEST_CASE("profiles.input_accepts_physical_keyboard_keys_and_preserves_gamepad_projection",
    "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
remap = [
    { from = "face_bottom", to = { key = "f5" } },
    { from = "face_top", to = { key = "enter" } },
    { from = "right_trigger", to = { key = "numpad_enter" }, threshold = 0.75 },
    { from = "touchpad_left", to = { key = "right" } },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());

    const auto& mappings = parsed->settings.input;
    CHECK(mappings.has_system_routes());
    CHECK(mappings.has_touch_routes());
    CHECK(first_system_action(mappings, source::face_bottom).kind == system_action_kind::key);
    CHECK(first_system_action(mappings, source::face_bottom).value == 0x3fU);
    CHECK(first_system_action(mappings, source::face_top).value == 0x1cU);
    CHECK(first_system_action(mappings, source::right_trigger).value == 0xe01cU);
    CHECK(first_system_action(mappings, source::face_top).value !=
          first_system_action(mappings, source::right_trigger).value);
    CHECK(mappings.rule_for(source::right_trigger).threshold == 0.75);
    CHECK(first_system_action(mappings, source::touch_left).value == 0xe04dU);

    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::south) |
                        static_cast<button_mask>(gamepad_button::east) |
                        static_cast<button_mask>(gamepad_button::north) |
                        static_cast<button_mask>(gamepad_button::guide);
    frame.pad.right_trigger = 0.75F;
    frame.touch = touch_source::left;
    const auto state = inputnext::input::project(frame, mappings);
    CHECK(state.buttons == (static_cast<button_mask>(gamepad_button::east) |
                               static_cast<button_mask>(gamepad_button::guide)));
    CHECK(state.right_trigger == 0.0F);
    CHECK(system_source_active(frame, source::face_bottom, mappings));
    CHECK(system_source_active(frame, source::face_top, mappings));
    CHECK(system_source_active(frame, source::right_trigger, mappings));
    CHECK(system_source_active(frame, source::touch_left, mappings));

    frame.pad.right_trigger = 0.74F;
    CHECK(!system_source_active(frame, source::right_trigger, mappings));
}

TEST_CASE("profiles.input_accepts_mouse_buttons_and_consumes_routed_sources", "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
layout = "playstation"
remap = [
    { from = "cross", to = { mouse_button = "left" } },
    { from = "l2", to = { mouse_button = "x2" }, threshold = 0.75 },
    { from = "touchpad_unknown_side", to = { mouse_button = "middle" } },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());

    const auto& mappings = parsed->settings.input;
    CHECK(mappings.has_system_routes());
    CHECK(mappings.has_touch_routes());
    CHECK(first_system_action(mappings, source::face_bottom).kind == system_action_kind::mouse);
    CHECK(first_system_action(mappings, source::face_bottom).value ==
          static_cast<std::uint16_t>(mouse_button::left));
    CHECK(first_system_action(mappings, source::left_trigger).value ==
          static_cast<std::uint16_t>(mouse_button::x2));
    CHECK(mappings.rule_for(source::left_trigger).threshold == 0.75);
    CHECK(first_system_action(mappings, source::touch_fallback).value ==
          static_cast<std::uint16_t>(mouse_button::middle));

    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::south) |
                        static_cast<button_mask>(gamepad_button::west) |
                        static_cast<button_mask>(gamepad_button::guide);
    frame.pad.left_trigger = 0.75F;
    frame.touch = touch_source::fallback;
    const auto state = inputnext::input::project(frame, mappings);
    CHECK(state.buttons == (static_cast<button_mask>(gamepad_button::west) |
                               static_cast<button_mask>(gamepad_button::guide)));
    CHECK(state.left_trigger == 0.0F);
    CHECK(system_source_active(frame, source::face_bottom, mappings));
    CHECK(system_source_active(frame, source::left_trigger, mappings));
    CHECK(system_source_active(frame, source::touch_fallback, mappings));
    frame.pad.left_trigger = 0.74F;
    CHECK(!system_source_active(frame, source::left_trigger, mappings));
}

TEST_CASE("profiles.input_parses_motion_only_touchpad_opt_in_separately_from_click_routes",
    "[unit][profiles]") {
    const auto enabled = GENERATE(false, true);
    const auto parsed = parse_profile(enabled ? R"(
[input]
remap = [
    { from = "touchpad_left", to = "disabled" },
    { from = "touchpad_right", to = "disabled" },
    { from = "touchpad_unknown_side", to = "disabled" },
]
[input.touchpad_cursor]
enabled = true
)"
                                              : "[input.touchpad_cursor]\nenabled = false");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    CHECK(parsed->settings.input.touchpad_cursor_enabled() == enabled);
    if (enabled) {
        CHECK(!parsed->settings.input.has_touch_routes());
        CHECK(!parsed->settings.input.has_system_routes());
        CHECK(!parsed->settings.input.is_identity());
    }
}

TEST_CASE("profiles.input_rejects_invalid_touchpad_cursor_options", "[unit][profiles]") {
    constexpr std::array<std::string_view, 4U> invalid{
        "[input.touchpad_cursor]\nenabled = 'true'",
        "[input.touchpad_cursor]\nenabled = true\nsensitivity = 1.0",
        "[input.touchpad_cursor]\nsensitivity = 1.0",
        "input.touchpad_cursor = true",
    };
    for (const auto document : invalid) {
        CAPTURE(document);
        const auto parsed = parse_profile(document);
        REQUIRE(parsed.has_value());
        REQUIRE(!parsed->diagnostics.empty());
        CHECK(!parsed->settings.input.touchpad_cursor_enabled());
    }
}

TEST_CASE("profiles.input_combines_touchpad_cursor_and_mouse_button_routes", "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
remap = [
    { from = "touchpad_left",  to = { mouse_button = "left" } },
    { from = "touchpad_right", to = { mouse_button = "right" } },
]
[input.touchpad_cursor]
enabled = true
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& mappings = parsed->settings.input;
    CHECK(mappings.touchpad_cursor_enabled());
    CHECK(first_system_action(mappings, source::touch_left).kind == system_action_kind::mouse);
    CHECK(first_system_action(mappings, source::touch_left).value ==
          static_cast<std::uint16_t>(mouse_button::left));
    CHECK(first_system_action(mappings, source::touch_right).kind == system_action_kind::mouse);
    CHECK(first_system_action(mappings, source::touch_right).value ==
          static_cast<std::uint16_t>(mouse_button::right));
}

TEST_CASE("profiles.input_enables_each_bound_swipe_independently_of_cursor", "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
layout = "playstation"
remap = [
    { from = "swipe_left", to = { key = "q" } },
    { from = "swipe_right", to = { mouse_button = "middle" } },
    { from = "swipe_up", to = { key = "up" } },
    { from = "swipe_down", to = "disabled" },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& mappings = parsed->settings.input;
    CHECK(mappings.uses_touchpad_contacts());
    CHECK(mappings.has_system_routes());
    CHECK(!mappings.has_discrete_system_routes());
    CHECK(!mappings.touchpad_cursor_enabled());
    CHECK(mappings.is_ordinary_identity());
    CHECK(first_system_action(mappings, source::swipe_left).value == 0x10U);
    CHECK(first_system_action(mappings, source::swipe_right).value ==
          static_cast<std::uint16_t>(mouse_button::middle));
    CHECK(first_system_action(mappings, source::swipe_up).value == 0xe048U);
    CHECK(first_system_action(mappings, source::swipe_down).kind == system_action_kind::none);
    CHECK(!system_source_active(physical_frame{}, source::swipe_left, mappings));
    CHECK(project(*parsed, 0U, touch_source::right).buttons ==
          static_cast<button_mask>(gamepad_button::menu));

    const auto disabled = parse_profile(R"(
[input]
remap = [{ from = "swipe_right", to = "disabled" }]
)");
    REQUIRE(disabled.has_value());
    REQUIRE(disabled->diagnostics.empty());
    CHECK(!disabled->settings.input.uses_touchpad_contacts());
    CHECK(!disabled->settings.input.has_system_routes());
}

TEST_CASE("profiles.input_rejects_gamepad_targets_and_analog_thresholds_for_swipes",
    "[unit][profiles]") {
    const auto pad_targets = parse_profile(R"(
[input]
remap = [
    { from = "swipe_up", to = "face_bottom" },
    { from = "swipe_down", to = "right_trigger" },
]
)");
    REQUIRE(pad_targets.has_value());
    CHECK(pad_targets->diagnostics.size() == 2U);
    CHECK(has_diagnostic(*pad_targets,
        "A touchpad gesture must map to a key, mouse button, mouse wheel, or disabled"));
    CHECK(!pad_targets->settings.input.uses_touchpad_contacts());

    const auto threshold = parse_profile(R"(
[input]
remap = [{ from = "swipe_left", to = { key = "q" }, threshold = 0.5 }]
)");
    REQUIRE(threshold.has_value());
    CHECK(has_diagnostic(*threshold, "Threshold is allowed only for an analog trigger"));
    CHECK(!threshold->settings.input.uses_touchpad_contacts());
}

TEST_CASE("profiles.input_configures_taps_drag_scrolling_and_wheel_routes", "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
remap = [
    { from = "tap", to = { mouse_button = "left" } },
    { from = "two_finger_tap", to = { mouse_button = "right" } },
    { from = "right_trigger", to = { mouse_wheel = "down" }, threshold = 0.7 },
    { from = "swipe_left", to = { mouse_wheel = "left" } },
]
[input.touchpad_cursor]
enabled = true
tap_drag = true
[input.touchpad_scroll]
enabled = true
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& mappings = parsed->settings.input;
    CHECK(mappings.touchpad_cursor_enabled());
    CHECK(mappings.tap_drag_enabled());
    CHECK(mappings.touchpad_scroll_enabled());
    CHECK(mappings.needs_gesture_click_observation());
    CHECK(mappings.has_discrete_system_routes());
    CHECK(first_system_action(mappings, source::tap).value ==
          static_cast<std::uint16_t>(mouse_button::left));
    CHECK(first_system_action(mappings, source::two_finger_tap).value ==
          static_cast<std::uint16_t>(mouse_button::right));
    CHECK(first_system_action(mappings, source::swipe_left).value ==
          static_cast<std::uint16_t>(wheel_direction::left));
    CHECK(first_system_action(mappings, source::right_trigger).value ==
          static_cast<std::uint16_t>(wheel_direction::down));
    CHECK(mappings.rule_for(source::right_trigger).threshold == 0.7);

    const auto scroll_only = parse_profile("[input.touchpad_scroll]\nenabled = true");
    REQUIRE(scroll_only.has_value());
    REQUIRE(scroll_only->diagnostics.empty());
    const auto& scrolling = scroll_only->settings.input;
    CHECK(scrolling.uses_touchpad_contacts());
    CHECK(scrolling.needs_gesture_click_observation());
    CHECK(!scrolling.touchpad_cursor_enabled());
    CHECK(!scrolling.has_system_routes());
}

TEST_CASE("profiles.input_rejects_incompatible_drag_and_invalid_wheel_routes", "[unit][profiles]") {
    constexpr auto drag_cases = std::to_array<std::string_view>({
        "[input.touchpad_cursor]\nenabled = true\ntap_drag = true",
        "[input]\nremap = [{ from = 'tap', to = { mouse_button = 'right' } }]\n"
        "[input.touchpad_cursor]\nenabled = true\ntap_drag = true",
        "[input]\nremap = [{ from = 'tap', to = { mouse_button = 'left' } }]\n"
        "[input.touchpad_cursor]\nenabled = false\ntap_drag = true",
    });
    for (const auto document : drag_cases) {
        CAPTURE(document);
        const auto parsed = parse_profile(document);
        REQUIRE(parsed.has_value());
        CHECK(has_diagnostic(*parsed, "tap_drag requires an enabled cursor"));
        CHECK(!parsed->settings.input.uses_touchpad_contacts());
    }

    constexpr auto invalid_cases = std::to_array<std::string_view>({
        "[input]\nremap = [{ from = 'tap', to = { mouse_wheel = 'diagonal' } }]",
        "[input]\nremap = [{ from = 'tap', to = { mouse_wheel = 2 } }]",
        "[input]\nremap = [{ from = 'tap', to = { mouse_wheel = 'up', key = 'e' } }]",
        "[input.touchpad_scroll]\nenabled = true\ntap_drag = true",
    });
    for (const auto document : invalid_cases) {
        CAPTURE(document);
        const auto parsed = parse_profile(document);
        REQUIRE(parsed.has_value());
        CHECK(!parsed->diagnostics.empty());
        CHECK(!parsed->settings.input.uses_touchpad_contacts());
    }
}
