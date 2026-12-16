#include "input/gestures/types.hpp"
#include "input/program.hpp"
#include "profiles/parser.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

using namespace inputnext::input;
using namespace inputnext::profiles;

namespace {

[[nodiscard]] bool has_diagnostic(const parsed_profile& parsed, const std::string_view text) {
    return std::ranges::any_of(parsed.diagnostics,
        [text](const diagnostic& value) { return value.message.contains(text); });
}

[[nodiscard]] bool has_any_diagnostic(const parsed_profile& parsed) {
    return !parsed.diagnostics.empty();
}

[[nodiscard]] std::string profile_for_zone(const std::string_view zone) {
    return "[input]\nremap = [{ from = { gesture = 'swipe_up_left', zone = '" + std::string{zone} +
           "' }, to = { key = 'f5' } }]\n";
}

} // namespace

TEST_CASE("profiles.structured_gesture_selector_parses_all_optional_fields",
    "[unit][profiles][gestures]") {
    const auto parsed = parse_profile(R"(
[input]
remap = [{ from = { gesture = "swipe_up", zone = "left", fingers = 2, modifiers = ["left_shoulder"], long = true }, to = { key = "f5" } }]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    REQUIRE(parsed->settings.input.gestures().size() == 1U);
    const auto& selector = parsed->settings.input.gestures().front().selector;
    CHECK(selector.gesture == gesture_type::swipe_up);
    CHECK(selector.zone == (gesture_zone{.left = 0.0, .top = 0.0, .right = 0.5, .bottom = 1.0}));
    CHECK(selector.fingers == 2U);
    CHECK(selector.modifiers ==
          (std::uint32_t{1U} << static_cast<std::uint32_t>(source::left_shoulder)));
    CHECK(selector.long_swipe);
    CHECK(selector.then == gesture_type::none);
    CHECK(parsed->settings.input.gestures().front().effect.action_count == 1U);
}

TEST_CASE("profiles.gesture_selector_field_type_mutations_fail_as_a_unit",
    "[unit][profiles][gestures]") {
    constexpr auto malformed_fields = std::to_array<std::string_view>({"gesture = 1",
        "gesture = 'swipe_up', fingers = '1'",
        "gesture = 'swipe_up', zone = 1",
        "gesture = 'swipe_up', modifiers = 'left_shoulder'",
        "gesture = 'swipe_up', long = 'false'",
        "gesture = 'swipe_up', then = 1"});

    for (const auto field : malformed_fields) {
        const std::string document{
            "[input]\nremap = [{ from = { " + std::string{field} + " }, to = { key = 'f5' } }]"};
        CAPTURE(field);
        const auto parsed = parse_profile(document);
        REQUIRE(parsed.has_value());
        REQUIRE(has_any_diagnostic(*parsed));
        CHECK(parsed->diagnostics.front().line == 2U);
        CHECK(parsed->settings.input == program::defaults());
    }

    const auto valid_boundary = parse_profile(
        "[input]\nremap = [{ from = { gesture = 'swipe_up', fingers = 1, "
        "zone = [0.0, 0.0, 1.0, 1.0], modifiers = [], long = false, then = 'swipe_left' }, "
        "to = { key = 'f5' } }]");
    REQUIRE(valid_boundary.has_value());
    REQUIRE(valid_boundary->diagnostics.empty());
    REQUIRE(valid_boundary->settings.input.gestures().size() == 1U);
    const auto& selector = valid_boundary->settings.input.gestures().front().selector;
    CHECK(selector.zone == (gesture_zone{.left = 0.0, .top = 0.0, .right = 1.0, .bottom = 1.0}));
    CHECK(selector.modifiers == 0U);
    CHECK(selector.then == gesture_type::swipe_left);
}

TEST_CASE("profiles.truncated_gesture_selector_documents_never_leak_partial_rules",
    "[unit][profiles][gestures]") {
    constexpr std::string_view document =
        "[input]\nremap = [{ from = { gesture = 'rotate_cw', fingers = 2, "
        "zone = [0.0, 0.0, 1.0, 1.0] }, to = { key = 'f5' } }]";

    for (std::size_t length = 0U; length < document.size(); ++length) {
        const auto prefix = document.substr(0U, length);
        CAPTURE(length);
        const auto parsed = parse_profile(prefix);
        const bool complete_header = prefix == "[input]" || prefix == "[input]\n";
        const bool valid_prefix = prefix.empty() || complete_header;
        REQUIRE(parsed.has_value() == valid_prefix);
        if (valid_prefix) {
            CHECK(parsed->settings.input == program::defaults());
        } else {
            CHECK(!parsed.error().message.empty());
        }
    }

    const auto complete = parse_profile(document);
    REQUIRE(complete.has_value());
    REQUIRE(complete->diagnostics.empty());
    REQUIRE(complete->settings.input.gestures().size() == 1U);
    CHECK(complete->settings.input.gestures().front().selector.gesture == gesture_type::rotate_cw);
}

TEST_CASE("profiles.structured_gestures_accept_all_named_types_and_defaults",
    "[unit][profiles][gestures]") {
    constexpr auto names = std::to_array<std::string_view>({"swipe_left",
        "swipe_right",
        "swipe_up",
        "swipe_down",
        "swipe_up_left",
        "swipe_up_right",
        "swipe_down_left",
        "swipe_down_right",
        "tap",
        "double_tap",
        "long_press",
        "circle_cw",
        "circle_ccw",
        "pinch_in",
        "pinch_out",
        "rotate_cw",
        "rotate_ccw"});

    std::string document{"[input]\nremap = [\n"};
    for (const auto name : names) {
        document.append("{ from = { gesture = '")
            .append(name)
            .append("' }, to = { key = 'f5' } },\n");
    }
    document.append("]\n");

    const auto parsed = parse_profile(document);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& mappings = parsed->settings.input;
    CHECK(mappings.rule_for(source::swipe_left).action_count == 1U);
    CHECK(mappings.rule_for(source::swipe_right).action_count == 1U);
    CHECK(mappings.rule_for(source::swipe_up).action_count == 1U);
    CHECK(mappings.rule_for(source::swipe_down).action_count == 1U);
    CHECK(mappings.rule_for(source::tap).action_count == 1U);
    CHECK(mappings.gestures().size() == names.size() - 5U);

    for (const auto& rule : mappings.gestures()) {
        const bool defaults_to_two = rule.selector.gesture == gesture_type::pinch_in ||
                                     rule.selector.gesture == gesture_type::pinch_out ||
                                     rule.selector.gesture == gesture_type::rotate_cw ||
                                     rule.selector.gesture == gesture_type::rotate_ccw;
        CHECK(rule.selector.fingers == (defaults_to_two ? 2U : 1U));
    }
    CHECK(std::ranges::any_of(mappings.gestures(), [](const gesture_rule& rule) {
        return rule.selector.gesture == gesture_type::double_tap;
    }));

    std::string string_document{"[input]\nremap = [\n"};
    for (const auto name : names) {
        string_document.append("{ from = '").append(name).append("', to = { key = 'f5' } },\n");
    }
    string_document.append("]\n");
    const auto string_parsed = parse_profile(string_document);
    REQUIRE(string_parsed.has_value());
    REQUIRE(string_parsed->diagnostics.empty());
    CHECK(string_parsed->settings.input.rule_for(source::swipe_left).action_count == 1U);
    CHECK(string_parsed->settings.input.rule_for(source::tap).action_count == 1U);
    CHECK(string_parsed->settings.input.gestures().size() == names.size() - 5U);
    CHECK(
        std::ranges::any_of(string_parsed->settings.input.gestures(), [](const gesture_rule& rule) {
            return rule.selector.gesture == gesture_type::pinch_out && rule.selector.fingers == 2U;
        }));
}

TEST_CASE("profiles.new_gesture_names_are_also_accepted_as_remap_source_strings",
    "[unit][profiles][gestures]") {
    const auto parsed = parse_profile(R"(
[input]
remap = [
    { from = "swipe_up_left", to = { key = "f5" } },
    { from = "double_tap", to = { key = "f6" } },
    { from = "pinch_out", to = { key = "f7" } },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    REQUIRE(parsed->settings.input.gestures().size() == 3U);
    CHECK(parsed->settings.input.gestures()[0U].selector.gesture == gesture_type::swipe_up_left);
    CHECK(parsed->settings.input.gestures()[0U].selector.fingers == 1U);
    CHECK(parsed->settings.input.gestures()[1U].selector.gesture == gesture_type::double_tap);
    CHECK(parsed->settings.input.gestures()[1U].selector.fingers == 1U);
    CHECK(parsed->settings.input.gestures()[2U].selector.gesture == gesture_type::pinch_out);
    CHECK(parsed->settings.input.gestures()[2U].selector.fingers == 2U);
}

TEST_CASE("profiles.structured_tap_with_two_fingers_uses_the_legacy_source",
    "[unit][profiles][gestures]") {
    const auto parsed = parse_profile(R"(
[input]
remap = [
    { from = { gesture = "tap" }, to = { key = "f5" } },
    { from = { gesture = "tap", fingers = 2 }, to = { mouse_button = "right" } },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    CHECK(parsed->settings.input.rule_for(source::tap).action_count == 1U);
    CHECK(parsed->settings.input.rule_for(source::two_finger_tap).action_count == 1U);
    CHECK(parsed->settings.input.gestures().empty());
}

TEST_CASE("profiles.legacy_gesture_strings_and_structured_aliases_share_duplicate_tracking",
    "[unit][profiles][gestures]") {
    auto parsed = parse_profile(R"(
[input]
remap = [{ from = "swipe_left", to = { key = "f5" } }]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    CHECK(parsed->settings.input.rule_for(source::swipe_left).action_count == 1U);
    CHECK(parsed->settings.input.gestures().empty());

    parsed = parse_profile(R"(
[input]
remap = [
    { from = { gesture = "swipe_left" }, to = { key = "f5" } },
    { from = "swipe_left", to = { key = "f6" } },
]
)");
    REQUIRE(parsed.has_value());
    CHECK(has_diagnostic(*parsed, "Duplicate input remap source"));
    CHECK(parsed->settings.input == program::defaults());
}

TEST_CASE("profiles.structured_gesture_followups_and_layout_modifiers_are_normalized",
    "[unit][profiles][gestures]") {
    const auto parsed = parse_profile(R"(
[input]
layout = "xbox"
remap = [{ from = { gesture = "swipe_up", then = "swipe_right", modifiers = ["lb"] }, to = { key = "f5" } }]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    REQUIRE(parsed->settings.input.gestures().size() == 1U);
    const auto& selector = parsed->settings.input.gestures().front().selector;
    CHECK(selector.gesture == gesture_type::swipe_up);
    CHECK(selector.then == gesture_type::swipe_right);
    CHECK(selector.fingers == 1U);
    CHECK(selector.modifiers ==
          (std::uint32_t{1U} << static_cast<std::uint32_t>(source::left_shoulder)));
}

TEST_CASE("profiles.gesture_builtin_and_normalized_zones_have_expected_bounds",
    "[unit][profiles][gestures]") {
    struct zone_case final {
        std::string_view name;
        gesture_zone expected;
    };

    constexpr auto zones = std::array{
        zone_case{.name = "left",
            .expected = {.left = 0.0, .top = 0.0, .right = 0.5, .bottom = 1.0}},
        zone_case{.name = "right",
            .expected = {.left = 0.5, .top = 0.0, .right = 1.0, .bottom = 1.0}},
        zone_case{.name = "top",
            .expected = {.left = 0.0, .top = 0.0, .right = 1.0, .bottom = 0.5}},
        zone_case{.name = "bottom",
            .expected = {.left = 0.0, .top = 0.5, .right = 1.0, .bottom = 1.0}},
        zone_case{.name = "top_left",
            .expected = {.left = 0.0, .top = 0.0, .right = 0.5, .bottom = 0.5}},
        zone_case{.name = "top_right",
            .expected = {.left = 0.5, .top = 0.0, .right = 1.0, .bottom = 0.5}},
        zone_case{.name = "bottom_left",
            .expected = {.left = 0.0, .top = 0.5, .right = 0.5, .bottom = 1.0}},
        zone_case{.name = "bottom_right",
            .expected = {.left = 0.5, .top = 0.5, .right = 1.0, .bottom = 1.0}},
        zone_case{.name = "center",
            .expected = {.left = 0.25, .top = 0.25, .right = 0.75, .bottom = 0.75}},
        zone_case{.name = "edge_left",
            .expected = {.left = 0.0, .top = 0.0, .right = 0.125, .bottom = 1.0}},
        zone_case{.name = "edge_right",
            .expected = {.left = 0.875, .top = 0.0, .right = 1.0, .bottom = 1.0}},
        zone_case{.name = "edge_top",
            .expected = {.left = 0.0, .top = 0.0, .right = 1.0, .bottom = 0.125}},
        zone_case{.name = "edge_bottom",
            .expected = {.left = 0.0, .top = 0.875, .right = 1.0, .bottom = 1.0}},
    };

    for (const auto& scenario : zones) {
        const auto parsed = parse_profile(profile_for_zone(scenario.name));
        INFO(scenario.name);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->diagnostics.empty());
        REQUIRE(parsed->settings.input.gestures().size() == 1U);
        CHECK(parsed->settings.input.gestures().front().selector.zone == scenario.expected);
    }

    const auto normalized = parse_profile(
        "[input]\nremap = [{ from = { gesture = 'swipe_up_left', zone = [0.1, 0.2, 0.8, 0.9] }, "
        "to = { key = 'f5' } }]\n");
    REQUIRE(normalized.has_value());
    REQUIRE(normalized->diagnostics.empty());
    REQUIRE(normalized->settings.input.gestures().size() == 1U);
    CHECK(normalized->settings.input.gestures().front().selector.zone ==
          (gesture_zone{.left = 0.1, .top = 0.2, .right = 0.8, .bottom = 0.9}));
}

TEST_CASE("profiles.gesture_zone_priority_accepts_nesting_and_rejects_incomparable_overlap",
    "[unit][profiles][gestures]") {
    auto parsed = parse_profile(R"(
[input]
remap = [
    { from = { gesture = "swipe_up_left" }, to = { key = "f5" } },
    { from = { gesture = "swipe_up_left", zone = "center" }, to = { key = "f6" } },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    REQUIRE(parsed->settings.input.gestures().size() == 2U);

    parsed = parse_profile(R"(
[input]
remap = [
    { from = { gesture = "swipe_up_left", zone = "left" }, to = { key = "f5" } },
    { from = { gesture = "swipe_up_left", zone = "top" }, to = { key = "f6" } },
]
)");
    REQUIRE(parsed.has_value());
    CHECK(has_diagnostic(*parsed, "Invalid or duplicate gesture assignment"));
    CHECK(parsed->settings.input == program::defaults());
}

TEST_CASE("profiles.touchpad_swipe_settings_keep_defaults_or_apply_explicit_values",
    "[unit][profiles][gestures]") {
    auto parsed = parse_profile("");
    REQUIRE(parsed.has_value());
    CHECK(parsed->settings.input.swipes() == gesture_motion_settings{});

    parsed = parse_profile(R"(
[input.touchpad_swipes]
minimum_distance = 41
long_distance = 2000
maximum_duration_ms = 1000
exclusive = true
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    CHECK(parsed->settings.input.swipes() == (gesture_motion_settings{.minimum_distance = 41U,
                                                 .long_distance = 2000U,
                                                 .maximum_duration_ms = 1000U,
                                                 .exclusive = true}));

    parsed =
        parse_profile("[input.touchpad_swipes]\nminimum_distance = 100\nlong_distance = 500\n");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    CHECK(parsed->settings.input.swipes().minimum_distance == 100U);
    CHECK(parsed->settings.input.swipes().long_distance == 500U);
    CHECK(parsed->settings.input.swipes().maximum_duration_ms == 0U);
    CHECK_FALSE(parsed->settings.input.swipes().exclusive);
}

TEST_CASE("profiles.invalid_touchpad_swipe_settings_are_located_and_fall_back",
    "[unit][profiles][gestures]") {
    constexpr auto invalid_settings =
        std::to_array<std::string_view>({"input.touchpad_swipes = true",
            "[input.touchpad_swipes]\nminimum_distance = 39",
            "[input.touchpad_swipes]\nminimum_distance = 4097",
            "[input.touchpad_swipes]\nminimum_distance = 100\nlong_distance = 100",
            "[input.touchpad_swipes]\nlong_distance = 8193",
            "[input.touchpad_swipes]\nminimum_distance = 500",
            "[input.touchpad_swipes]\nmaximum_duration_ms = 0",
            "[input.touchpad_swipes]\nmaximum_duration_ms = 10001",
            "[input.touchpad_swipes]\nexclusive = 'true'",
            "[input.touchpad_swipes]\nunknown = 1"});
    for (const auto section : invalid_settings) {
        const std::string document{section};
        const auto parsed = parse_profile(document);
        CAPTURE(document);
        REQUIRE(parsed.has_value());
        REQUIRE(has_any_diagnostic(*parsed));
        CHECK(parsed->diagnostics.front().line != 0U);
        CHECK(parsed->settings.input == program::defaults());
        CHECK(parsed->settings.input.swipes() == gesture_motion_settings{});
    }
}

TEST_CASE("profiles.structured_gesture_selectors_reject_invalid_combinations_and_targets",
    "[unit][profiles][gestures]") {
    constexpr auto invalid_rules = std::to_array<std::string_view>({
        "{ from = { gesture = 'not_a_gesture' }, to = { key = 'f5' } }",
        "{ from = { gesture = 'long_swipe' }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', fingers = 3 }, to = { key = 'f5' } }",
        "{ from = { gesture = 'long_press', fingers = 2 }, to = { key = 'f5' } }",
        "{ from = { gesture = 'pinch_in', fingers = 1 }, to = { key = 'f5' } }",
        "{ from = { gesture = 'tap', long = true }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', long = true, then = 'swipe_right' }, to = { key = 'f5' } "
        "}",
        "{ from = { gesture = 'swipe_up_left', then = 'swipe_right' }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', then = 'swipe_down' }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', zone = 'unknown' }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', zone = [0.8, 0.2, 0.1, 0.9] }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', zone = [-0.1, 0.2, 0.8, 0.9] }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', modifiers = ['unknown'] }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', modifiers = ['left_trigger'] }, to = { key = 'f5' } }",
        "{ from = { gesture = 'swipe_up', modifiers = ['left_shoulder', 'l1'] }, to = { key = 'f5' "
        "} }",
        "{ from = { gesture = 'swipe_up' }, to = 'face_bottom' }",
        "{ from = { gesture = 'swipe_up' }, to = 'left_trigger' }",
        "{ from = { gesture = 'swipe_up' }, to = { key = 'unknown_key' } }",
        "{ from = { gesture = 'swipe_up' }, to = { key = 'f5' }, threshold = 0.5 }",
    });
    for (const auto rule : invalid_rules) {
        const std::string document{"[input]\nremap = [" + std::string{rule} + "]\n"};
        CAPTURE(rule);
        const auto parsed = parse_profile(document);
        REQUIRE(parsed.has_value());
        REQUIRE(has_any_diagnostic(*parsed));
        CHECK(parsed->settings.input == program::defaults());
    }
}

TEST_CASE("profiles.tap_drag_reports_its_conflict_with_double_tap_remaps",
    "[unit][profiles][gestures]") {
    const auto parsed = parse_profile(R"(
[input]
remap = [{ from = { gesture = "double_tap" }, to = { key = "f5" } }]
[input.touchpad_cursor]
enabled = true
tap_drag = true
)");
    REQUIRE(parsed.has_value());
    CHECK(has_diagnostic(*parsed, "tap_drag cannot be combined with a double_tap gesture remap"));
    CHECK(parsed->settings.input == program::defaults());
}
