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
#include <string>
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
    const auto state = inputnext::input::project(frame, mappings, {});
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

TEST_CASE("profiles.input_compiles_multiple_actions_as_one_ordered_binding", "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
layout = "xbox"
remap = [
    { from = ["lb", "dpad_up"], to = [{ key = "left_ctrl" }, { key = "f5" }] },
    { from = "face_bottom", to = ["face_top", { mouse_button = "left" }] },
    { from = "swipe_left", to = [{ key = "q" }, { mouse_wheel = "up" }] },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& mappings = parsed->settings.input;
    REQUIRE(mappings.chords().size() == 1U);
    REQUIRE(mappings.system_bindings().size() == 3U);
    REQUIRE(mappings.system_actions().size() == 5U);

    const auto chord_binding_id =
        mappings.chords()[0U].effect.system_binding_id.value_or(system_binding_capacity);
    REQUIRE(chord_binding_id < mappings.system_bindings().size());
    const auto& chord_descriptor = mappings.system_bindings()[chord_binding_id];
    CHECK(chord_descriptor.kind == system_binding_kind::physical);
    CHECK_FALSE(chord_descriptor.touch_dependent);
    CHECK(chord_descriptor.count == 2U);
    CHECK(mappings.system_actions()[chord_descriptor.first].kind == system_action_kind::key);
    CHECK(mappings.system_actions()[chord_descriptor.first].value == 0x1dU);
    CHECK(mappings.system_actions()[chord_descriptor.first + 1U].kind == system_action_kind::key);
    CHECK(mappings.system_actions()[chord_descriptor.first + 1U].value == 0x3fU);

    const auto& singleton = mappings.rule_for(source::face_bottom);
    CHECK(singleton.virtual_buttons == static_cast<button_mask>(gamepad_button::north));
    REQUIRE(singleton.system_binding_id == 1U);
    const auto& singleton_descriptor = mappings.system_bindings()[1U];
    CHECK(singleton_descriptor.count == 1U);
    CHECK(mappings.system_actions()[singleton_descriptor.first].kind == system_action_kind::mouse);
    CHECK(mappings.system_actions()[singleton_descriptor.first].value ==
          static_cast<std::uint16_t>(mouse_button::left));

    const auto gesture_id = mappings.system_binding_id(source::swipe_left).value_or(64U);
    REQUIRE(gesture_id == 2U);
    const auto& gesture = mappings.system_bindings()[gesture_id];
    CHECK(gesture.kind == system_binding_kind::swipe_left);
    CHECK_FALSE(gesture.touch_dependent);
    CHECK(gesture.count == 2U);
}

TEST_CASE("profiles.input_scalar_and_single_action_array_have_identical_compiled_rules",
    "[unit][profiles]") {
    const auto disabled = GENERATE(false, true);
    const auto scalar = parse_profile(
        disabled ? "[input]\nremap = [{ from = 'face_bottom', to = 'disabled' }]\n" : R"(
[input]
remap = [{ from = "face_bottom", to = { key = "f5" } }]
)");
    const auto array = parse_profile(
        disabled ? "[input]\nremap = [{ from = 'face_bottom', to = ['disabled'] }]\n" : R"(
[input]
remap = [{ from = "face_bottom", to = [{ key = "f5" }] }]
)");
    REQUIRE(scalar.has_value());
    REQUIRE(array.has_value());
    REQUIRE(scalar->diagnostics.empty());
    REQUIRE(array->diagnostics.empty());
    CHECK(scalar->settings.input == array->settings.input);
}

TEST_CASE("profiles.input_rejects_invalid_action_arrays", "[unit][profiles]") {
    constexpr auto invalid = std::to_array<std::string_view>({
        "[]",
        "[[{ key = 'f5' }]]",
        "['disabled', { key = 'f5' }]",
        "[{ key = 'f5' }, { key = 'f5' }]",
        "[{ key = 'left_ctrl' }, { key = 'left_control' }]",
        "['face_top', 'north']",
        "['face_top', 'y']",
    });
    for (const auto target : invalid) {
        CAPTURE(target);
        const auto parsed =
            parse_profile("[input]\nlayout = 'xbox'\nremap = [{ from = 'face_bottom', to = " +
                          std::string{target} + " }]\n");
        REQUIRE(parsed.has_value());
        CHECK(!parsed->diagnostics.empty());
        CHECK(parsed->settings.input == program::defaults());
    }
}

TEST_CASE("profiles.input_preserves_repeated_wheel_pulses", "[unit][profiles]") {
    const auto wheels = parse_profile(R"(
[input]
remap = [{ from = "face_bottom", to = [
    { mouse_wheel = "up" }, { mouse_wheel = "up" }
] }]
)");
    REQUIRE(wheels.has_value());
    REQUIRE(wheels->diagnostics.empty());
    CHECK(wheels->settings.input.system_actions().size() == 2U);
    CHECK(wheels->settings.input.system_bindings()[0U].count == 2U);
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
    const auto state = inputnext::input::project(frame, mappings, {});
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
