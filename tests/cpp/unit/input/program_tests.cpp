#include "input/gyro_settings.hpp"
#include "input/keyboard_key.hpp"
#include "input/program.hpp"
#include "input/system_bindings.hpp"

#include "values/required_value.hpp"
#include <catch2/catch_test_macros.hpp>

#include <inputnext/gamepad_state.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>

using namespace inputnext;
using namespace inputnext::input;
using inputnext::test::required_value;

namespace {

[[nodiscard]] system_action first_system_action(const program& mappings, const source input) {
    const auto& effect = mappings.rule_for(input);
    return effect.action_count == 0U ? system_action{}
                                     : mappings.system_actions()[effect.first_action];
}

[[nodiscard]] system_action first_chord_action(const program& mappings, const std::size_t index) {
    const auto& effect = mappings.chords()[index].effect;
    return effect.action_count == 0U ? system_action{}
                                     : mappings.system_actions()[effect.first_action];
}

} // namespace

TEST_CASE("input.identity_projector_preserves_all_existing_fields", "[unit][input]") {
    const gamepad_state state{
        .buttons = static_cast<button_mask>(gamepad_button::south) |
                   static_cast<button_mask>(gamepad_button::guide),
        .left_stick = {.x = -0.75F, .y = 0.5F},
        .right_stick = {.x = 0.25F, .y = -1.0F},
        .left_trigger = 0.4F,
        .right_trigger = 0.9F,
    };
    CHECK(project(physical_frame{.pad = state}, program::identity(), {}) == state);
}

TEST_CASE("input.gyro_program_requests_pointer_input_without_changing_ordinary_identity",
    "[unit][input][gyro]") {
    program_builder builder{program::identity()};
    const gyro_settings settings{.enabled = true,
        .activation = source::right_trigger,
        .threshold = 0.7,
        .sensitivity_x = 450.0,
        .sensitivity_y = 510.0,
        .invert_x = true,
        .deadzone = 0.04};
    builder.set_gyro(settings);
    const auto mappings = required_value(builder.build());

    CHECK(mappings.gyro() == settings);
    CHECK(mappings.uses_pointer_input());
    CHECK(!mappings.uses_touchpad_contacts());
    CHECK(mappings.has_system_routes());
    CHECK(mappings.needs_system_input());
    CHECK(!mappings.is_identity());
    CHECK(mappings.is_ordinary_identity());
    CHECK(project(physical_frame{.pad = {.right_trigger = 0.8F}}, mappings, {}) ==
          gamepad_state{.right_trigger = 0.8F});
}

TEST_CASE("input.projector_applies_simultaneous_routes_without_cascading", "[unit][input]") {
    program_builder builder{program::identity()};
    REQUIRE(builder.set(source::face_bottom,
        route{.kind = target_kind::button, .button = gamepad_button::east}));
    REQUIRE(builder.set(source::face_right,
        route{.kind = target_kind::button, .button = gamepad_button::south}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;

    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::south) |
                        static_cast<button_mask>(gamepad_button::guide);
    frame.pad.left_stick = {.x = 0.3F, .y = -0.4F};
    auto state = project(frame, compiled, {});
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::east)) != 0U);
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::south)) == 0U);
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::guide)) != 0U);
    CHECK(state.left_stick == frame.pad.left_stick);

    frame.pad.buttons |= static_cast<button_mask>(gamepad_button::east);
    state = project(frame, compiled, {});
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::south)) != 0U);
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::east)) != 0U);
}

TEST_CASE("input.projector_merges_sources_and_projects_trigger_values", "[unit][input]") {
    program_builder builder{program::identity()};
    REQUIRE(builder.set(source::face_bottom,
        route{.kind = target_kind::button, .button = gamepad_button::view}));
    REQUIRE(builder.set(source::left_shoulder,
        route{.kind = target_kind::button, .button = gamepad_button::view}));
    REQUIRE(builder.set(source::left_trigger,
        route{.kind = target_kind::button, .button = gamepad_button::menu, .threshold = 0.7F}));
    REQUIRE(builder.set(source::right_trigger,
        route{.kind = target_kind::trigger, .right_trigger = false}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;

    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::south);
    frame.pad.left_trigger = 0.69F;
    frame.pad.right_trigger = 0.85F;
    auto state = project(frame, compiled, {});
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::view)) != 0U);
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::menu)) == 0U);
    CHECK(state.left_trigger == 0.85F);

    frame.pad.buttons = static_cast<button_mask>(gamepad_button::left_shoulder);
    frame.pad.left_trigger = 0.7F;
    state = project(frame, compiled, {});
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::view)) != 0U);
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::menu)) != 0U);
}

TEST_CASE("input.one_rule_can_project_gamepad_outputs_and_ordered_system_actions",
    "[unit][input]") {
    const std::array outputs{
        route{.kind = target_kind::button, .button = gamepad_button::east},
        route{.kind = target_kind::trigger, .right_trigger = true},
        route{.kind = target_kind::keyboard, .key = 0x3fU},
    };
    program_builder builder{program::identity()};
    REQUIRE(builder.set(source::face_bottom, outputs));
    const auto compiled = builder.build();
    REQUIRE(compiled.has_value());
    const auto& mappings = required_value(compiled);
    REQUIRE(mappings.system_bindings().size() == 1U);
    REQUIRE(mappings.system_actions().size() == 1U);
    CHECK(mappings.system_bindings()[0U].count == 1U);
    CHECK(mappings.system_actions()[0U] ==
          system_action{.kind = system_action_kind::key, .value = 0x3fU});
    CHECK(mappings.rule_for(source::face_bottom).virtual_buttons ==
          static_cast<button_mask>(gamepad_button::east));
    CHECK(mappings.rule_for(source::face_bottom).virtual_triggers != 0U);

    const physical_frame frame{.pad = {.buttons = static_cast<button_mask>(gamepad_button::south)}};
    const auto projected = project(frame, mappings, {});
    CHECK((projected.buttons & static_cast<button_mask>(gamepad_button::east)) != 0U);
    CHECK((projected.buttons & static_cast<button_mask>(gamepad_button::south)) == 0U);
    CHECK(projected.right_trigger == 1.0F);
}

TEST_CASE("input.projector_routes_buttons_to_binary_trigger_values", "[unit][input]") {
    program_builder builder{program::identity()};
    REQUIRE(builder.set(source::face_bottom,
        route{.kind = target_kind::trigger, .right_trigger = true}));
    REQUIRE(builder.set(source::right_trigger,
        route{.kind = target_kind::trigger, .right_trigger = false}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;

    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::south);
    frame.pad.right_trigger = 0.25F;
    auto state = project(frame, compiled, {});
    CHECK(state.right_trigger == 1.0F);
    CHECK(state.left_trigger == 0.25F);

    frame.pad.buttons = 0U;
    state = project(frame, compiled, {});
    CHECK(state.right_trigger == 0.0F);
}

TEST_CASE("input.default_touch_routes_are_independent_physical_sources", "[unit][input]") {
    const auto mappings = program::defaults();
    REQUIRE(mappings.has_touch_routes());
    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::view);
    frame.touch = touch_source::left;
    const auto state = project(frame, mappings, {});
    CHECK((state.buttons & static_cast<button_mask>(gamepad_button::view)) != 0U);

    frame.pad.buttons = 0U;
    frame.touch = touch_source::left;
    CHECK((project(frame, mappings, {}).buttons & static_cast<button_mask>(gamepad_button::view)) !=
          0U);
    frame.touch = touch_source::right;
    CHECK((project(frame, mappings, {}).buttons & static_cast<button_mask>(gamepad_button::menu)) !=
          0U);
    frame.touch = touch_source::fallback;
    CHECK((project(frame, mappings, {}).buttons & static_cast<button_mask>(gamepad_button::view)) !=
          0U);
    CHECK(program::identity().is_identity());
}

TEST_CASE("input.projector_rejects_guide_and_invalid_threshold_routes", "[unit][input]") {
    program_builder guide_builder{program::identity()};
    CHECK_FALSE(guide_builder.set(source::face_bottom,
        route{.kind = target_kind::button, .button = gamepad_button::guide}));
    CHECK_FALSE(guide_builder.build().has_value());

    program_builder threshold_builder{program::identity()};
    CHECK_FALSE(threshold_builder.set(source::face_bottom,
        route{.kind = target_kind::button, .button = gamepad_button::east, .threshold = 0.4F}));
    CHECK_FALSE(threshold_builder.build().has_value());
}

TEST_CASE("input.keyboard_keys_use_a_closed_set1_scan_code_catalogue", "[unit][input]") {
    CHECK(parse_keyboard_key("f5") == 0x3fU);
    CHECK(parse_keyboard_key("enter") == 0x1cU);
    CHECK(parse_keyboard_key("numpad_enter") == 0xe01cU);
    CHECK(parse_keyboard_key("enter") != parse_keyboard_key("numpad_enter"));
    CHECK(parse_keyboard_key("right") == 0xe04dU);
    CHECK(parse_keyboard_key("sysrq") == std::nullopt);
    CHECK(parse_keyboard_key("F5") == std::nullopt);
    CHECK(parse_keyboard_key("0x3f") == std::nullopt);

    CHECK(valid_keyboard_key(0x01U));
    CHECK(valid_keyboard_key(0x1cU));
    CHECK(valid_keyboard_key(0x53U));
    CHECK(valid_keyboard_key(0x57U));
    CHECK(valid_keyboard_key(0x58U));
    CHECK(valid_keyboard_key(0xe01cU));
    CHECK_FALSE(valid_keyboard_key(0U));
    CHECK_FALSE(valid_keyboard_key(0x54U));
    CHECK_FALSE(valid_keyboard_key(0x55U));
    CHECK_FALSE(valid_keyboard_key(0x56U));
    CHECK_FALSE(valid_keyboard_key(0x59U));
    CHECK_FALSE(valid_keyboard_key(0x7fU));
    CHECK_FALSE(valid_keyboard_key(0xe01eU));
    CHECK_FALSE(valid_keyboard_key(0xe054U));
    CHECK_FALSE(valid_keyboard_key(0xe000U));
    CHECK_FALSE(valid_keyboard_key(0xe100U));
}

TEST_CASE("input.keyboard_system_routes_consume_only_their_physical_contribution",
    "[unit][input]") {
    program_builder builder{program::identity()};
    REQUIRE(builder.set(source::face_bottom, route{.kind = target_kind::keyboard, .key = 0x3fU}));
    REQUIRE(builder.set(source::left_trigger,
        route{.kind = target_kind::keyboard, .threshold = 0.75, .key = 0xe01cU}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;
    CHECK(compiled.has_system_routes());
    CHECK_FALSE(compiled.is_identity());
    CHECK_FALSE(program::identity().has_system_routes());
    CHECK(first_system_action(compiled, source::face_bottom).kind == system_action_kind::key);
    CHECK(first_system_action(compiled, source::face_bottom).value == 0x3fU);

    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::south) |
                        static_cast<button_mask>(gamepad_button::east) |
                        static_cast<button_mask>(gamepad_button::guide);
    frame.pad.left_trigger = 0.75F;
    frame.pad.right_trigger = 0.3F;
    auto state = project(frame, compiled, {});
    CHECK(state.buttons == (static_cast<button_mask>(gamepad_button::east) |
                               static_cast<button_mask>(gamepad_button::guide)));
    CHECK(state.left_trigger == 0.0F);
    CHECK(state.right_trigger == 0.3F);
    CHECK(system_source_active(frame, source::face_bottom, compiled));
    CHECK(system_source_active(frame, source::left_trigger, compiled));

    frame.pad.buttons &= ~static_cast<button_mask>(gamepad_button::south);
    frame.pad.left_trigger = 0.74F;
    state = project(frame, compiled, {});
    CHECK(state.buttons == (static_cast<button_mask>(gamepad_button::east) |
                               static_cast<button_mask>(gamepad_button::guide)));
    CHECK_FALSE(system_source_active(frame, source::face_bottom, compiled));
    CHECK_FALSE(system_source_active(frame, source::left_trigger, compiled));
    CHECK_FALSE(system_source_active(frame, static_cast<source>(source::count), compiled));
    CHECK_FALSE(compiled.system_binding_id(static_cast<source>(source::count)).has_value());
    CHECK_FALSE(compiled.has_system_binding(static_cast<source>(source::count)));
}

TEST_CASE("input.singleton_binding_order_tracks_first_live_system_declaration",
    "[unit][input][priority]") {
    const auto builder_storage = std::make_unique<program_builder>();
    auto& builder = *builder_storage;
    REQUIRE(builder.set(source::face_top, route{.kind = target_kind::keyboard, .key = 0x3fU}));
    REQUIRE(builder.set(source::face_bottom, route{.kind = target_kind::keyboard, .key = 0x40U}));
    REQUIRE(builder.set(source::face_top, route{.kind = target_kind::keyboard, .key = 0x41U}));
    const auto first_build = builder.build();
    const auto& first_program = required_value(first_build);
    CHECK(first_program.system_binding_id(source::face_top) == 0U);
    CHECK(first_program.system_binding_id(source::face_bottom) == 1U);
    CHECK(first_program.system_actions()[0U].value == 0x41U);

    REQUIRE(builder.set(source::face_top, route{.kind = target_kind::disabled}));
    REQUIRE(builder.set(source::face_top, route{.kind = target_kind::keyboard, .key = 0x3fU}));
    const auto second_build = builder.build();
    const auto& second_program = required_value(second_build);
    CHECK(second_program.system_binding_id(source::face_bottom) == 0U);
    CHECK(second_program.system_binding_id(source::face_top) == 1U);
}

TEST_CASE("input.mouse_routes_consume_their_physical_contribution", "[unit][input]") {
    static_assert(static_cast<std::uint8_t>(mouse_button::none) == 0U);
    static_assert(static_cast<std::uint8_t>(mouse_button::left) == 1U);
    static_assert(static_cast<std::uint8_t>(mouse_button::right) == 2U);
    static_assert(static_cast<std::uint8_t>(mouse_button::middle) == 3U);
    static_assert(static_cast<std::uint8_t>(mouse_button::x1) == 4U);
    static_assert(static_cast<std::uint8_t>(mouse_button::x2) == 5U);

    program_builder builder{program::identity()};
    REQUIRE(builder.set(source::face_bottom,
        route{.kind = target_kind::mouse, .mouse = mouse_button::right}));
    REQUIRE(builder.set(source::left_trigger,
        route{.kind = target_kind::mouse, .threshold = 0.75, .mouse = mouse_button::x1}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;
    CHECK(compiled.has_system_routes());
    CHECK(is_system_target(target_kind::mouse));
    CHECK_FALSE(is_system_target(target_kind::button));
    CHECK(first_system_action(compiled, source::face_bottom).value ==
          static_cast<std::uint16_t>(mouse_button::right));

    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::south) |
                        static_cast<button_mask>(gamepad_button::east) |
                        static_cast<button_mask>(gamepad_button::guide);
    frame.pad.left_trigger = 0.75F;
    const auto state = project(frame, compiled, {});
    CHECK(state.buttons == (static_cast<button_mask>(gamepad_button::east) |
                               static_cast<button_mask>(gamepad_button::guide)));
    CHECK(state.left_trigger == 0.0F);
    CHECK(system_source_active(frame, source::face_bottom, compiled));
    CHECK(system_source_active(frame, source::left_trigger, compiled));

    frame.pad.buttons &= ~static_cast<button_mask>(gamepad_button::south);
    frame.pad.left_trigger = 0.74F;
    CHECK_FALSE(system_source_active(frame, source::face_bottom, compiled));
    CHECK_FALSE(system_source_active(frame, source::left_trigger, compiled));
    CHECK_FALSE(system_source_active(frame, static_cast<source>(source::count), compiled));
}

TEST_CASE("input.mouse_route_validation_rejects_missing_button_and_invalid_threshold",
    "[unit][input]") {
    program_builder missing{program::identity()};
    CHECK_FALSE(missing.set(source::face_bottom, route{.kind = target_kind::mouse}));

    program_builder invalid_digital_threshold{program::identity()};
    CHECK_FALSE(invalid_digital_threshold.set(source::face_bottom,
        route{.kind = target_kind::mouse, .threshold = 0.4, .mouse = mouse_button::left}));
}

TEST_CASE("input.touchpad_cursor_option_does_not_create_physical_routes", "[unit][input]") {
    program_builder builder{program::identity()};
    builder.set_touchpad_cursor_enabled(true);
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());
    CHECK(required_value(mappings).touchpad_cursor_enabled());
    CHECK_FALSE(required_value(mappings).has_system_routes());
    CHECK_FALSE(required_value(mappings).has_touch_routes());
    CHECK(required_value(mappings).needs_system_input());
    CHECK_FALSE(required_value(mappings).is_identity());
    CHECK(required_value(mappings).is_ordinary_identity());
}

TEST_CASE("input.scroll_feature_requires_system_input_without_system_routes", "[unit][input]") {
    program_builder builder{program::identity()};
    builder.set_touchpad_scroll_enabled(true);
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());
    CHECK(required_value(mappings).uses_touchpad_contacts());
    CHECK_FALSE(required_value(mappings).has_system_routes());
    CHECK(required_value(mappings).needs_system_input());
}

TEST_CASE("input.gesture_route_requires_system_input", "[unit][input]") {
    program_builder builder{program::identity()};
    REQUIRE(builder.set(source::swipe_left, route{.kind = target_kind::keyboard, .key = 0x3fU}));
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());
    CHECK(required_value(mappings).uses_touchpad_contacts());
    CHECK(required_value(mappings).has_system_routes());
    CHECK(required_value(mappings).needs_system_input());
}

TEST_CASE("input.keyboard_route_validation_rejects_noncanonical_codes_and_thresholds",
    "[unit][input]") {
    constexpr std::array invalid_routes{
        std::pair{source::face_bottom, route{.kind = target_kind::keyboard, .key = 0x54U}},
        std::pair{source::face_bottom, route{.kind = target_kind::keyboard}},
        std::pair{source::face_bottom,
            route{.kind = target_kind::keyboard, .threshold = 0.4, .key = 0x3fU}},
        std::pair{source::right_trigger,
            route{.kind = target_kind::keyboard, .threshold = 1.1, .key = 0x3fU}},
    };
    for (const auto& [input, destination] : invalid_routes) {
        program_builder builder;
        CHECK_FALSE(builder.set(input, destination));
        CHECK_FALSE(builder.build().has_value());
    }
}

TEST_CASE("input.chords_choose_longest_rules_and_rearm_each_loser_independently", "[unit][input]") {
    constexpr auto bit = [](const source input) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(input);
    };
    constexpr auto pad_bit = [](const gamepad_button button) {
        return static_cast<button_mask>(button);
    };
    program_builder builder{program::identity()};
    REQUIRE(builder.add_chord(bit(source::left_shoulder) | bit(source::dpad_up) |
                                  bit(source::right_shoulder),
        route{.kind = target_kind::keyboard, .key = 0x40U}));
    REQUIRE(builder.add_chord(bit(source::left_shoulder) | bit(source::dpad_up),
        route{.kind = target_kind::keyboard, .key = 0x3fU}));
    REQUIRE(builder.add_chord(bit(source::right_stick_click) | bit(source::face_bottom),
        route{.kind = target_kind::keyboard, .key = 0x41U}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;
    REQUIRE(compiled.chords().size() == 3U);
    CHECK(std::popcount(compiled.chords()[0U].members) == 3);
    CHECK(compiled.chords()[0U].effect.system_binding_id == 0U);
    CHECK(compiled.chords()[1U].effect.system_binding_id == 1U);
    CHECK(compiled.chords()[2U].effect.system_binding_id == 2U);

    chord_state state;
    physical_frame frame;
    frame.pad.buttons = pad_bit(gamepad_button::left_shoulder) | pad_bit(gamepad_button::dpad_up) |
                        pad_bit(gamepad_button::right_shoulder) |
                        pad_bit(gamepad_button::right_stick) | pad_bit(gamepad_button::south);
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == ((std::uint64_t{1U} << 0U) | (std::uint64_t{1U} << 2U)));

    frame.pad.buttons &= ~pad_bit(gamepad_button::right_shoulder);
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == (std::uint64_t{1U} << 2U));
    CHECK((state.suppressed & (bit(source::left_shoulder) | bit(source::dpad_up))) ==
          (bit(source::left_shoulder) | bit(source::dpad_up)));
    const auto projected = project(frame, compiled, state);
    CHECK((projected.buttons & static_cast<button_mask>(gamepad_button::south)) == 0U);
    CHECK((projected.buttons & static_cast<button_mask>(gamepad_button::left_shoulder)) == 0U);

    frame.pad.buttons &= ~pad_bit(gamepad_button::dpad_up);
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == (std::uint64_t{1U} << 2U));
    CHECK((state.suppressed & bit(source::left_shoulder)) != 0U);
    frame.pad.buttons |= pad_bit(gamepad_button::dpad_up);
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == ((std::uint64_t{1U} << 1U) | (std::uint64_t{1U} << 2U)));
}

TEST_CASE("input.chords_resolve_equal_size_overlaps_by_declaration_order", "[unit][input]") {
    constexpr auto bit = [](const source input) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(input);
    };
    program_builder builder{program::identity()};
    REQUIRE(builder.add_chord(bit(source::left_shoulder) | bit(source::dpad_up),
        route{.kind = target_kind::keyboard, .key = 0x3fU}));
    REQUIRE(builder.add_chord(bit(source::left_shoulder) | bit(source::dpad_left),
        route{.kind = target_kind::keyboard, .key = 0x40U}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;
    REQUIRE(first_chord_action(compiled, 0U).value == 0x3fU);
    REQUIRE(first_chord_action(compiled, 1U).value == 0x40U);

    physical_frame frame;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::left_shoulder) |
                        static_cast<button_mask>(gamepad_button::dpad_up) |
                        static_cast<button_mask>(gamepad_button::dpad_left);
    chord_state state;
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == 1U);

    frame.pad.buttons &= ~static_cast<button_mask>(gamepad_button::dpad_up);
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == 0U);
}

TEST_CASE("input.unknown_touch_drops_a_chord_and_requires_a_coherent_rearm", "[unit][input]") {
    constexpr auto bit = [](const source input) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(input);
    };
    program_builder builder{program::identity()};
    REQUIRE(builder.add_chord(bit(source::left_shoulder) | bit(source::touch_left),
        route{.kind = target_kind::keyboard, .key = 0x3fU}));
    const auto mappings = builder.build();
    if (!mappings.has_value()) {
        FAIL("The remaps compile");
        return;
    }
    const auto& compiled = *mappings;

    chord_state state;
    physical_frame frame{
        .pad = {.buttons = static_cast<button_mask>(gamepad_button::left_shoulder)},
        .touch = touch_source::left,
        .touch_known = true};
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == 1U);

    frame.touch_known = false;
    frame.touch = touch_source::none;
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == 0U);

    frame.pad.buttons = 0U;
    resolve_chords(frame, compiled, state);
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::left_shoulder);
    resolve_chords(frame, compiled, state);
    frame.touch_known = true;
    frame.touch = touch_source::left;
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == 0U);

    frame.touch = touch_source::none;
    resolve_chords(frame, compiled, state);
    frame.touch = touch_source::left;
    resolve_chords(frame, compiled, state);
    CHECK(state.system_active == 1U);
}

TEST_CASE("input.chords_that_lose_on_their_first_complete_frame_wait_for_their_own_break",
    "[unit][input]") {
    constexpr auto bit = [](const source input) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(input);
    };
    constexpr auto pad_bit = [](const gamepad_button button) {
        return static_cast<button_mask>(button);
    };
    program_builder builder{program::identity()};
    REQUIRE(builder.add_chord(bit(source::left_shoulder) | bit(source::dpad_up) |
                                  bit(source::right_shoulder),
        route{.kind = target_kind::keyboard, .key = 0x40U}));
    REQUIRE(builder.add_chord(bit(source::left_shoulder) | bit(source::dpad_up),
        route{.kind = target_kind::keyboard, .key = 0x3fU}));
    const auto mappings = builder.build();
    REQUIRE(mappings.has_value());

    chord_state state;
    physical_frame frame;
    frame.pad.buttons = pad_bit(gamepad_button::left_shoulder) | pad_bit(gamepad_button::dpad_up) |
                        pad_bit(gamepad_button::right_shoulder);
    resolve_chords(frame, required_value(mappings), state);
    CHECK(state.system_active == (std::uint64_t{1U} << 0U));

    frame.pad.buttons &= ~pad_bit(gamepad_button::right_shoulder);
    resolve_chords(frame, required_value(mappings), state);
    CHECK(state.system_active == 0U);
    frame.pad.buttons &= ~pad_bit(gamepad_button::dpad_up);
    resolve_chords(frame, required_value(mappings), state);
    CHECK(state.system_active == 0U);
    frame.pad.buttons |= pad_bit(gamepad_button::dpad_up);
    resolve_chords(frame, required_value(mappings), state);
    CHECK(state.system_active == (std::uint64_t{1U} << 1U));
}

TEST_CASE("input.chord_trigger_threshold_uses_the_single_trigger_comparison_without_hysteresis",
    "[unit][input]") {
    const auto just_below = std::nextafter(0.5F, 0.0F);
    const auto just_above = std::nextafter(0.5F, 1.0F);
    constexpr auto bit = [](const source input) {
        return std::uint32_t{1U} << static_cast<std::uint32_t>(input);
    };
    for (const auto threshold : std::array{0.5, 0.5 + 1.0e-9}) {
        const route target{.kind = target_kind::keyboard, .threshold = threshold, .key = 0x3fU};
        program_builder builder{program::identity()};
        REQUIRE(builder.set(source::left_trigger, target));
        REQUIRE(builder.set(source::right_trigger, target));
        REQUIRE(builder.add_chord(bit(source::left_trigger) | bit(source::right_trigger), target));
        const auto mappings = builder.build();
        REQUIRE(mappings.has_value());
        const auto& compiled = required_value(mappings);
        const std::array readings{std::pair{just_below, false},
            std::pair{0.5F, threshold == 0.5},
            std::pair{just_above, true},
            std::pair{just_below, false},
            std::pair{just_above, true}};
        for (const auto trigger : std::array{source::left_trigger, source::right_trigger}) {
            chord_state state;
            physical_frame frame{.pad = {.left_trigger = just_above, .right_trigger = just_above}};
            auto& travel =
                trigger == source::left_trigger ? frame.pad.left_trigger : frame.pad.right_trigger;
            for (const auto& [value, active] : readings) {
                travel = value;
                CHECK(system_source_active(frame, trigger, compiled) == active);
                resolve_chords(frame, compiled, state);
                CHECK((state.system_active != 0U) == active);
            }
        }
    }
}

TEST_CASE("input.builder_enforces_the_final_system_binding_capacity", "[unit][input][limits]") {
    constexpr auto button_count = static_cast<std::size_t>(source::left_trigger);
    std::array<std::uint32_t, 65U> members{};
    std::size_t count{};
    for (std::size_t first = 0U; first < button_count && count < members.size(); ++first) {
        for (std::size_t second = first + 1U; second < button_count && count < members.size();
            ++second) {
            members[count++] = (std::uint32_t{1U} << first) | (std::uint32_t{1U} << second);
        }
    }
    REQUIRE(count == members.size());

    program_builder at_capacity{program::identity()};
    for (std::size_t index = 0U; index < system_binding_capacity; ++index) {
        REQUIRE(at_capacity.add_chord(members[index],
            route{.kind = target_kind::keyboard, .key = 0x3fU}));
    }
    REQUIRE(at_capacity.add_chord(
        (std::uint32_t{1U} << static_cast<std::uint32_t>(source::face_bottom)) |
            (std::uint32_t{1U} << static_cast<std::uint32_t>(source::face_top)),
        route{.kind = target_kind::button, .button = gamepad_button::east}));
    const auto compiled = at_capacity.build();
    REQUIRE(compiled.has_value());
    const auto& mappings = required_value(compiled);
    CHECK(mappings.system_bindings().size() == system_binding_capacity);
    CHECK(mappings.chords()[system_binding_capacity - 1U].effect.system_binding_id ==
          system_binding_capacity - 1U);
    const physical_frame frame{
        .pad = {.buttons = static_cast<button_mask>(gamepad_button::south) |
                           static_cast<button_mask>(gamepad_button::north)},
    };
    chord_state chords;
    resolve_chords(frame, mappings, chords);
    CHECK(
        project(frame, mappings, chords).buttons == static_cast<button_mask>(gamepad_button::east));

    const auto over_capacity = std::make_unique<program_builder>();
    for (std::size_t index = 0U; index <= system_binding_capacity; ++index) {
        REQUIRE(over_capacity->add_chord(members[index],
            route{.kind = target_kind::keyboard, .key = 0x3fU}));
    }
    CHECK_FALSE(over_capacity->build().has_value());
}

TEST_CASE("input.builder_stores_flat_actions_up_to_the_independent_action_limit",
    "[unit][input][limits]") {
    std::array<route, system_action_capacity + 1U> actions{};
    actions.fill(route{.kind = target_kind::wheel, .wheel = wheel_direction::up});
    const auto at_capacity = std::make_unique<program_builder>();
    REQUIRE(
        at_capacity->set(source::face_bottom, std::span{actions}.first(system_action_capacity)));
    const auto compiled = at_capacity->build();
    if (!compiled.has_value()) {
        FAIL("The maximum-size rule compiles");
        return;
    }
    const auto& mappings = *compiled;
    REQUIRE(mappings.system_bindings().size() == 1U);
    REQUIRE(mappings.system_actions().size() == system_action_capacity);
    CHECK(mappings.system_bindings()[0U].count == system_action_capacity);

    const auto over = std::make_unique<program_builder>();
    CHECK_FALSE(over->set(source::face_bottom, actions));
    CHECK_FALSE(over->build().has_value());
}

TEST_CASE("input.builder_compacts_the_order_of_redeclared_system_singletons", "[unit][input]") {
    constexpr route key{.kind = target_kind::keyboard, .key = 0x3fU};
    program_builder builder;
    REQUIRE(builder.set(source::face_bottom, key));
    REQUIRE(builder.set(source::face_right, key));

    // Only two bindings stay live while the old declaration's position changes repeatedly.
    const std::array sources{source::face_bottom, source::face_right};
    const auto redeclare = [&](const source input) {
        return builder.set(input, route{}) && builder.set(input, key);
    };
    for (std::size_t index{}; index < 65'535U; ++index) {
        if (!redeclare(sources[index % sources.size()])) {
            FAIL("A valid replacement must fit without consuming a catalogue slot");
            return;
        }
    }
    const auto built = builder.build();
    const auto& mappings = required_value(built);
    CHECK(mappings.system_binding_id(source::face_right) == 0U);
    CHECK(mappings.system_binding_id(source::face_bottom) == 1U);
}
