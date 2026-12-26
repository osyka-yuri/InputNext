#include "input/gestures/types.hpp"
#include "input/program.hpp"
#include "input/system_bindings.hpp"

#include "values/required_value.hpp"
#include <catch2/catch_test_macros.hpp>

#include <inputnext/gamepad_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

using namespace inputnext::input;
using inputnext::test::required_value;

namespace {

[[nodiscard]] gesture_selector diagonal_swipe() noexcept {
    return {.gesture = gesture_type::swipe_up_left};
}

[[nodiscard]] std::uint32_t chord_members(const std::size_t first,
    const std::size_t second) noexcept {
    return (std::uint32_t{1U} << first) | (std::uint32_t{1U} << second);
}

[[nodiscard]] bool add_gesture_route(program_builder& builder,
    const gesture_selector selector,
    const route output) noexcept {
    return builder.add_gesture(selector, std::span<const route>{&output, 1U});
}

// Tests comparing several compiled catalogues keep them off the same stack frame.
[[nodiscard]] std::unique_ptr<const program> compile_snapshot(const program_builder& builder) {
    return std::make_unique<const program>(required_value(builder.build()));
}

} // namespace

TEST_CASE("input.structured_gestures_compile_after_legacy_routes_with_indexed_kinds",
    "[unit][input][gesture]") {
    program_builder builder{program::identity()};
    REQUIRE(builder.set(source::swipe_left,
        route{.kind = target_kind::wheel, .wheel = wheel_direction::up}));

    auto selector = diagonal_swipe();
    selector.zone = {.left = 0.2, .top = 0.1, .right = 0.8, .bottom = 0.9};
    selector.long_swipe = true;
    const std::array outputs{route{.kind = target_kind::keyboard, .key = 0x3fU},
        route{.kind = target_kind::wheel, .wheel = wheel_direction::right}};
    REQUIRE(builder.add_gesture(selector, outputs));
    builder.set_swipe_settings(gesture_motion_settings{.minimum_distance = 120U,
        .long_distance = 700U,
        .maximum_duration_ms = 900U,
        .exclusive = true});

    const auto compiled = builder.build();
    REQUIRE(compiled.has_value());
    const auto& mappings = required_value(compiled);
    REQUIRE(mappings.gestures().size() == 1U);
    CHECK(mappings.gestures()[0U].selector == selector);
    CHECK(mappings.gestures()[0U].effect.action_count == 2U);
    CHECK(mappings.gestures()[0U].effect.system_binding_id == 1U);
    CHECK(mappings.swipes() == gesture_motion_settings{.minimum_distance = 120U,
                                   .long_distance = 700U,
                                   .maximum_duration_ms = 900U,
                                   .exclusive = true});

    REQUIRE(mappings.system_bindings().size() == 2U);
    CHECK(mappings.system_bindings()[0U].kind == system_binding_kind::swipe_left);
    CHECK(mappings.system_bindings()[1U].kind == indexed_gesture_kind(1U));
    CHECK_FALSE(mappings.system_bindings()[1U].touch_dependent);
    CHECK(mappings.gestures()[0U].effect.first_action == 1U);
    CHECK(mappings.system_actions()[0U] ==
          system_action{.kind = system_action_kind::wheel,
              .value = static_cast<std::uint16_t>(wheel_direction::up)});
    CHECK(mappings.system_actions()[1U] ==
          system_action{.kind = system_action_kind::key, .value = 0x3fU});
    CHECK(mappings.system_actions()[2U] ==
          system_action{.kind = system_action_kind::wheel,
              .value = static_cast<std::uint16_t>(wheel_direction::right)});
    CHECK(mappings.uses_touchpad_contacts());
    CHECK(mappings.has_system_routes());
    CHECK(mappings.needs_system_input());
    CHECK_FALSE(mappings.needs_gesture_click_observation());
    CHECK(mappings.is_ordinary_identity());
    CHECK_FALSE(mappings.is_identity());
}

TEST_CASE("input.structured_gestures_reject_invalid_legacy_duplicate_and_conflicting_rules",
    "[unit][input][gesture]") {
    program_builder builder;
    const auto selector = diagonal_swipe();
    const route key{.kind = target_kind::keyboard, .key = 0x3fU};

    SECTION("empty zone") {
        auto invalid_zone = selector;
        invalid_zone.zone.right = 0.0;
        CHECK_FALSE(add_gesture_route(builder, invalid_zone, key));
    }
    SECTION("legacy kind") {
        CHECK_FALSE(
            add_gesture_route(builder, gesture_selector{.gesture = gesture_type::swipe_left}, key));
    }
    SECTION("duplicate disabled selector") {
        REQUIRE(add_gesture_route(builder, selector, route{.kind = target_kind::disabled}));
        CHECK_FALSE(add_gesture_route(builder, selector, key));
    }
    SECTION("crossing zones") {
        auto left_zone = selector;
        left_zone.zone = {.left = 0.1, .top = 0.0, .right = 0.6, .bottom = 1.0};
        auto right_zone = selector;
        right_zone.zone = {.left = 0.4, .top = 0.0, .right = 0.9, .bottom = 1.0};
        REQUIRE(conflicting_gestures(left_zone, right_zone));
        REQUIRE(add_gesture_route(builder, left_zone, key));
        CHECK_FALSE(add_gesture_route(builder, right_zone, key));
    }
    SECTION("gamepad target") {
        CHECK_FALSE(add_gesture_route(builder,
            selector,
            route{.kind = target_kind::button, .button = inputnext::gamepad_button::east}));
    }
    CHECK_FALSE(builder.build().has_value());
}

TEST_CASE("input.disabled_gesture_masks_are_retained_without_compiling_bindings",
    "[unit][input][gesture]") {
    program_builder builder{program::identity()};
    const std::array disabled{route{.kind = target_kind::disabled}};
    REQUIRE(builder.add_gesture(diagonal_swipe(), disabled));
    const auto compiled = builder.build();
    REQUIRE(compiled.has_value());
    const auto& mappings = required_value(compiled);

    REQUIRE(mappings.gestures().size() == 1U);
    CHECK(mappings.gestures()[0U].selector.gesture == gesture_type::swipe_up_left);
    CHECK(mappings.gestures()[0U].effect.action_count == 0U);
    CHECK_FALSE(mappings.gestures()[0U].effect.system_binding_id.has_value());
    CHECK(mappings.system_bindings().empty());
    CHECK(mappings.system_actions().empty());
    CHECK_FALSE(mappings.uses_touchpad_contacts());
    CHECK_FALSE(mappings.has_system_routes());
}

TEST_CASE("input.structured_taps_and_two_finger_rules_request_click_observation",
    "[unit][input][gesture]") {
    auto tap = gesture_selector{.gesture = gesture_type::tap};
    tap.zone.right = 0.5;
    auto two_finger = diagonal_swipe();
    two_finger.fingers = 2U;
    const route key{.kind = target_kind::keyboard, .key = 0x3fU};
    for (const auto& selector : std::array{tap,
             two_finger,
             gesture_selector{.gesture = gesture_type::double_tap},
             gesture_selector{.gesture = gesture_type::long_press}}) {
        program_builder builder;
        REQUIRE(add_gesture_route(builder, selector, key));
        CHECK(required_value(builder.build()).needs_gesture_click_observation());
    }

    program_builder swipe;
    REQUIRE(add_gesture_route(swipe, diagonal_swipe(), key));
    CHECK(!required_value(swipe.build()).needs_gesture_click_observation());
}

TEST_CASE("input.double_tap_cannot_be_combined_with_tap_drag", "[unit][input][gesture]") {
    program_builder builder{program::identity()};
    builder.set_touchpad_cursor_enabled(true);
    builder.set_tap_drag_enabled(true);
    REQUIRE(
        builder.set(source::tap, route{.kind = target_kind::mouse, .mouse = mouse_button::left}));
    REQUIRE(add_gesture_route(builder,
        gesture_selector{.gesture = gesture_type::double_tap},
        route{.kind = target_kind::keyboard, .key = 0x3fU}));
    CHECK_FALSE(builder.build().has_value());
}

TEST_CASE("input.program_builder_recompiles_gesture_action_offsets_from_a_base",
    "[unit][input][gesture]") {
    const auto initial = std::make_unique<program_builder>();
    const std::array physical_action{route{.kind = target_kind::keyboard, .key = 0x40U}};
    REQUIRE(initial->set(source::face_bottom, physical_action));
    REQUIRE(initial->set(source::swipe_left,
        route{.kind = target_kind::wheel, .wheel = wheel_direction::up}));
    const auto base = compile_snapshot(*initial);

    const auto rebuilt = std::make_unique<program_builder>(*base);
    REQUIRE(rebuilt->set(source::face_bottom, route{.kind = target_kind::disabled}));
    const std::array structured_actions{route{.kind = target_kind::keyboard, .key = 0x41U},
        route{.kind = target_kind::wheel, .wheel = wheel_direction::down}};
    REQUIRE(rebuilt->add_gesture(diagonal_swipe(), structured_actions));
    const auto first = compile_snapshot(*rebuilt);
    const auto second = compile_snapshot(*rebuilt);
    CHECK(*second == *first);

    const auto& mappings = *first;
    REQUIRE(mappings.gestures().size() == 1U);
    REQUIRE(mappings.system_bindings().size() == 2U);
    CHECK(mappings.system_bindings()[0U].kind == system_binding_kind::swipe_left);
    CHECK(mappings.system_bindings()[1U].kind == indexed_gesture_kind(1U));
    CHECK(mappings.gestures()[0U].effect.first_action == 1U);
    CHECK(mappings.system_actions().size() == 3U);
    CHECK(mappings.system_actions()[0U].value == static_cast<std::uint16_t>(wheel_direction::up));
    CHECK(mappings.system_actions()[1U].value == 0x41U);
    CHECK(mappings.system_actions()[2U].value == static_cast<std::uint16_t>(wheel_direction::down));
}

TEST_CASE("input.rebuilding_a_gesture_program_preserves_the_original_snapshot",
    "[unit][input][gesture]") {
    const auto initial = std::make_unique<program_builder>();
    REQUIRE(initial->set(source::face_bottom, route{.kind = target_kind::keyboard, .key = 0x40U}));
    REQUIRE(add_gesture_route(*initial,
        diagonal_swipe(),
        route{.kind = target_kind::keyboard, .key = 0x41U}));
    const auto original = compile_snapshot(*initial);
    const auto snapshot = std::make_unique<const program>(*original);
    const auto rules = snapshot->gestures();
    REQUIRE(rules.size() == 1U);

    const auto edited = std::make_unique<program_builder>(*snapshot);
    REQUIRE(edited->set(source::face_bottom, route{.kind = target_kind::disabled}));
    REQUIRE(add_gesture_route(*edited,
        gesture_selector{.gesture = gesture_type::circle_cw},
        route{.kind = target_kind::keyboard, .key = 0x42U}));
    const auto rebuilt = compile_snapshot(*edited);
    REQUIRE(rebuilt->gestures().size() == 2U);
    CHECK(rebuilt->gestures().front().effect.first_action == 0U);
    CHECK(rebuilt->gestures().front().effect.system_binding_id == 0U);
    CHECK(rebuilt->system_actions().front().value == 0x41U);
    CHECK(rules.front().effect.first_action == 1U);
    CHECK(rules.front().effect.system_binding_id == 1U);
    CHECK(*snapshot == *original);
    CHECK(*rebuilt != *snapshot);
}

TEST_CASE("input.gesture_rules_share_the_system_binding_limit", "[unit][input][gesture][limits]") {
    program_builder builder;
    const auto fill_chords = [&builder](const std::size_t count) {
        std::size_t added{};
        for (std::size_t first = 0U; first < 12U && added < count; ++first) {
            for (std::size_t second = first + 1U; second < 12U && added < count; ++second) {
                REQUIRE(builder.add_chord(chord_members(first, second),
                    route{.kind = target_kind::keyboard, .key = 0x3fU}));
                ++added;
            }
        }
        REQUIRE(added == count);
    };
    const route key{.kind = target_kind::keyboard, .key = 0x40U};
    SECTION("the last binding is available to a gesture") {
        fill_chords(system_binding_capacity - 1U);
        REQUIRE(compile_snapshot(builder)->system_bindings().size() == 63U);
        REQUIRE(add_gesture_route(builder, diagonal_swipe(), key));
        const auto mappings = compile_snapshot(builder);
        REQUIRE(mappings->system_bindings().size() == system_binding_capacity);
        CHECK(mappings->system_bindings().back().kind == indexed_gesture_kind(63U));
    }
    SECTION("the physical bindings already fill the catalogue") {
        fill_chords(system_binding_capacity);
        REQUIRE(add_gesture_route(builder, diagonal_swipe(), key));
        CHECK_FALSE(builder.build().has_value());
    }
}

TEST_CASE("input.gesture_rules_preserve_the_shared_action_limit",
    "[unit][input][gesture][limits]") {
    std::array<route, system_action_capacity> wheel_actions{};
    wheel_actions.fill(route{.kind = target_kind::wheel, .wheel = wheel_direction::up});
    const auto actions = std::span<const route>{wheel_actions};
    program_builder builder;
    SECTION("the gesture uses the final action") {
        REQUIRE(builder.set(source::face_bottom, actions.first(system_action_capacity - 1U)));
        REQUIRE(builder.add_gesture(diagonal_swipe(), actions.last(1U)));
        const auto mappings = compile_snapshot(builder);
        REQUIRE(mappings->system_actions().size() == system_action_capacity);
        CHECK(mappings->gestures()[0U].effect.action_count == 1U);
        CHECK(mappings->gestures()[0U].effect.first_action == system_action_capacity - 1U);
    }
    SECTION("all actions are already assigned") {
        REQUIRE(builder.set(source::face_bottom, wheel_actions));
        CHECK_FALSE(builder.add_gesture(diagonal_swipe(), actions.last(1U)));
        CHECK_FALSE(builder.build().has_value());
    }
}

TEST_CASE("input.gesture_settings_are_validated_during_build", "[unit][input][gesture]") {
    const gesture_motion_settings configured{.minimum_distance = 100U,
        .long_distance = 600U,
        .maximum_duration_ms = 1'500U,
        .exclusive = true};
    CHECK(valid_swipe_settings(configured));

    program_builder valid{program::identity()};
    valid.set_swipe_settings(configured);
    CHECK(required_value(valid.build()).swipes() == configured);

    program_builder invalid{program::identity()};
    invalid.set_swipe_settings(gesture_motion_settings{.minimum_distance = 10U});
    CHECK_FALSE(invalid.build().has_value());
}

TEST_CASE("input.gesture_rule_storage_is_bounded_at_64_selectors",
    "[unit][input][gesture][limits]") {
    program_builder builder{program::identity()};
    const std::array disabled{route{.kind = target_kind::disabled}};
    for (std::size_t index = 0U; index < gesture_rule_capacity; ++index) {
        auto selector = diagonal_swipe();
        selector.zone.left = static_cast<double>(index * 2U) / 128.0;
        selector.zone.right = selector.zone.left + (1.0 / 128.0);
        REQUIRE(builder.add_gesture(selector, disabled));
    }
    const auto compiled = builder.build();
    REQUIRE(compiled.has_value());
    CHECK(required_value(compiled).gestures().size() == gesture_rule_capacity);
    CHECK_FALSE(builder.add_gesture(diagonal_swipe(), disabled));
    CHECK_FALSE(builder.build().has_value());
}
