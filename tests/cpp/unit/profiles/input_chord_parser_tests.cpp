#include "input_parser_test_support.hpp"

#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "profiles/parser.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <inputnext/gamepad_state.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

using namespace inputnext;
using namespace inputnext::input;
using namespace inputnext::profiles;
using inputnext::profiles_test_support::has_diagnostic;

namespace {
[[nodiscard]] system_action first_chord_action(const program& mappings, const std::size_t index) {
    const auto& effect = mappings.chords()[index].effect;
    return effect.action_count == 0U ? system_action{}
                                     : mappings.system_actions()[effect.first_action];
}

[[nodiscard]] std::string profile_with_chords(const std::size_t count) {
    constexpr std::array<std::string_view, 12U> controls{"dpad_up",
        "dpad_down",
        "dpad_left",
        "dpad_right",
        "menu",
        "select",
        "left_stick_click",
        "right_stick_click",
        "left_shoulder",
        "right_shoulder",
        "face_bottom",
        "face_right"};
    std::string document{"[input]\nremap = [\n"};
    std::size_t added{};
    for (std::size_t first = 0U; first < controls.size() && added < count; ++first) {
        for (std::size_t second = first + 1U; second < controls.size() && added < count; ++second) {
            document.append("{ from = ['")
                .append(controls[first])
                .append("', '")
                .append(controls[second])
                .append("'], to = { key = 'f5' } },\n");
            ++added;
        }
    }
    document.append("]\n");
    return document;
}

} // namespace

TEST_CASE("profiles.input_compiles_from_arrays_as_ordered_physical_chords", "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
layout = "xbox"
remap = [
    { from = ["lb", "dpad_up"], to = { key = "f5" } },
    { from = ["left_shoulder", "dpad_left", "right_shoulder"], to = "face_top" },
    { from = ["lt", "dpad_down"], to = { mouse_wheel = "down" }, threshold = 0.65 },
    { from = ["touchpad_left", "face_bottom"], to = { key = "right" } },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& mappings = parsed->settings.input;
    REQUIRE(mappings.chords().size() == 4U);
    CHECK(mappings.system_bindings().size() == 3U);
    CHECK(mappings.needs_gesture_click_observation());
    CHECK(std::popcount(mappings.chords()[0U].members) == 3);
    CHECK(std::popcount(mappings.chords()[1U].members) == 2);
    CHECK(std::popcount(mappings.chords()[2U].members) == 2);
    CHECK(std::popcount(mappings.chords()[3U].members) == 2);
    CHECK(mappings.chords()[0U].effect.virtual_buttons ==
          static_cast<button_mask>(gamepad_button::north));
    CHECK(mappings.chords()[0U].effect.system_binding_id == std::nullopt);
    CHECK(mappings.chords()[1U].members ==
          ((std::uint32_t{1U} << static_cast<std::uint32_t>(source::left_shoulder)) |
              (std::uint32_t{1U} << static_cast<std::uint32_t>(source::dpad_up))));
    CHECK(first_chord_action(mappings, 1U).value == 0x3fU);
    CHECK(mappings.chords()[1U].effect.system_binding_id == 0U);
    CHECK(mappings.chords()[2U].effect.threshold == 0.65);
    CHECK(mappings.chords()[2U].effect.system_binding_id == 1U);
    CHECK(first_chord_action(mappings, 3U).value == 0xe04dU);
    CHECK(mappings.chords()[3U].effect.system_binding_id == 2U);

    physical_frame frame;
    chord_state chords;
    frame.pad.buttons = static_cast<button_mask>(gamepad_button::left_shoulder) |
                        static_cast<button_mask>(gamepad_button::dpad_up);
    resolve_chords(frame, mappings, chords);
    CHECK(inputnext::input::project(frame, mappings, chords).buttons == 0U);

    frame.pad.buttons = static_cast<button_mask>(gamepad_button::south);
    frame.touch = touch_source::left;
    frame.touch_known = true;
    resolve_chords(frame, mappings, chords);
    CHECK(inputnext::input::project(frame, mappings, chords).buttons == 0U);
}

TEST_CASE("profiles.input_rejects_invalid_chord_rules", "[unit][profiles]") {
    constexpr auto invalid_rules = std::to_array<std::string_view>({
        "{ from = 1, to = 'face_top' }",
        "{ from = [], to = 'face_top' }",
        "{ from = ['face_bottom'], to = 'face_top' }",
        "{ from = ['face_bottom', 1], to = 'face_top' }",
        "{ from = ['unknown', 'face_bottom'], to = 'face_top' }",
        "{ from = ['tap', 'face_bottom'], to = { key = 'f5' } }",
        "{ from = ['swipe_left', 'face_bottom'], to = { key = 'f5' } }",
        "{ from = ['touchpad_left', 'touchpad_right'], to = { key = 'f5' } }",
        "{ from = ['face_bottom', 'face_bottom'], to = 'face_top' }",
        "{ from = ['face_bottom', 'face_top'], to = { key = 'f5' }, threshold = 0.5 }",
        "{ from = ['left_trigger', 'face_bottom'], to = { key = 'f5' }, threshold = 0 }",
        "{ from = ['face_bottom', 'face_top'], to = 'menu', mode = 'tap' }",
        "{ from = ['face_bottom', 'face_top'], to = 'menu', modifiers = ['left_shoulder'] }",
        "{ from = ['face_bottom', 'face_top'], to = 'menu', priority = 1 }",
    });
    for (const auto invalid_rule : invalid_rules) {
        CAPTURE(invalid_rule);
        const std::string document{"[input]\nremap = [" + std::string{invalid_rule} + "]\n"};
        const auto parsed = parse_profile(document);
        REQUIRE(parsed.has_value());
        REQUIRE(!parsed->diagnostics.empty());
        CHECK(parsed->settings.input == program::defaults());
    }

    const auto alias_duplicate = parse_profile(R"(
[input]
layout = "xbox"
remap = [{ from = ["a", "face_bottom"], to = "face_top" }]
)");
    REQUIRE(alias_duplicate.has_value());
    CHECK(has_diagnostic(*alias_duplicate, "Duplicate input chord member after name resolution"));
}

TEST_CASE("profiles.input_rejects_reordered_aliases_of_the_same_chord", "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
layout = "xbox"
remap = [
    { from = ["lb", "dpad_up"], to = { key = "f5" } },
    { from = ["dpad_up", "left_shoulder"], to = { key = "f6" } },
]
)");
    REQUIRE(parsed.has_value());
    CHECK(has_diagnostic(*parsed, "Invalid or duplicate input chord assignment"));
    CHECK(parsed->settings.input == program::defaults());
}

TEST_CASE("profiles.input_table_budget_accepts_63_chords_and_rejects_64",
    "[unit][profiles][limits]") {
    const auto at_profile_limit = parse_profile(profile_with_chords(63U));
    REQUIRE(at_profile_limit.has_value());
    REQUIRE(at_profile_limit->diagnostics.empty());
    CHECK(at_profile_limit->settings.input.system_bindings().size() == 63U);

    const auto over_profile_limit = parse_profile(profile_with_chords(64U));
    REQUIRE_FALSE(over_profile_limit.has_value());
    CHECK(over_profile_limit.error().message.contains("table count of 128"));
}

TEST_CASE("profiles.disabled_chord_still_requires_its_mechanical_click_source",
    "[unit][profiles]") {
    const auto parsed = parse_profile(R"(
[input]
remap = [
    { from = "touchpad_left", to = "disabled" },
    { from = "touchpad_right", to = "disabled" },
    { from = "touchpad_unknown_side", to = "disabled" },
    { from = ["touchpad_left", "face_bottom"], to = "disabled" },
]
)");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& mappings = parsed->settings.input;
    CHECK(mappings.has_touch_routes());
    CHECK_FALSE(mappings.has_system_routes());
    const physical_frame frame{.pad = {.buttons = static_cast<button_mask>(gamepad_button::south)},
        .touch = touch_source::left,
        .touch_known = true};
    chord_state chords;
    resolve_chords(frame, mappings, chords);
    const auto state = input::project(frame, mappings, chords);
    CHECK(state.buttons == 0U);
}
