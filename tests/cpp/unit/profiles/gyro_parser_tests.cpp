#include "input/program.hpp"
#include "input_parser_test_support.hpp"
#include "profiles/parser.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string_view>

using namespace inputnext;
using namespace inputnext::input;
using namespace inputnext::profiles;
using inputnext::profiles_test_support::has_diagnostic;

namespace {

void check_rejected_gyro_profile(std::string_view profile, const char* expected_diagnostic) {
    const auto parsed = parse_profile(profile);
    REQUIRE(parsed.has_value());
    CHECK(has_diagnostic(*parsed, expected_diagnostic));
    CHECK_FALSE(parsed->settings.input.gyro().enabled);
}

} // namespace

TEST_CASE("profiles.gyro_settings_default_to_disabled_with_calibrated_defaults",
    "[unit][profiles][gyro]") {
    const auto parsed = parse_profile("");
    REQUIRE(parsed.has_value());
    const auto& mappings = parsed->settings.input;
    CHECK_FALSE(mappings.gyro().enabled);
    CHECK(mappings.gyro().activation == source::left_trigger);
    CHECK(mappings.gyro().threshold == 0.5);
    CHECK(mappings.gyro().sensitivity_x == 300.0);
    CHECK(mappings.gyro().sensitivity_y == 300.0);
    CHECK_FALSE(mappings.gyro().invert_x);
    CHECK_FALSE(mappings.gyro().invert_y);
    CHECK(mappings.gyro().deadzone == 0.02);
    CHECK_FALSE(mappings.uses_pointer_input());
    CHECK_FALSE(mappings.has_system_routes());
}

TEST_CASE("profiles.gyro_activation_uses_controller_layout_aliases", "[unit][profiles][gyro]") {
    constexpr std::string_view profile = R"(
[input]
layout = "playstation"

[input.gyro]
enabled = true
activation = "l2"
threshold = 0.65
sensitivity_x = 420.5
sensitivity_y = 800
invert_x = true
invert_y = false
deadzone = 0.04
)";
    const auto parsed = parse_profile(profile);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& mappings = parsed->settings.input;
    CHECK(mappings.gyro().enabled);
    CHECK(mappings.gyro().activation == source::left_trigger);
    CHECK(mappings.gyro().threshold == 0.65);
    CHECK(mappings.gyro().sensitivity_x == 420.5);
    CHECK(mappings.gyro().sensitivity_y == 800.0);
    CHECK(mappings.gyro().invert_x);
    CHECK_FALSE(mappings.gyro().invert_y);
    CHECK(mappings.gyro().deadzone == 0.04);
    CHECK(mappings.uses_pointer_input());
    CHECK_FALSE(mappings.uses_touchpad_contacts());
    CHECK(mappings.has_system_routes());
    CHECK_FALSE(mappings.is_identity());
    CHECK(mappings.is_ordinary_identity());
}

TEST_CASE("profiles.gyro_accepts_universal_trigger_names", "[unit][profiles][gyro]") {
    constexpr std::string_view profile = R"(
[input.gyro]
enabled = true
activation = "right_trigger"
threshold = 1.0
)";
    const auto parsed = parse_profile(profile);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    CHECK(parsed->settings.input.gyro().activation == source::right_trigger);
    CHECK(parsed->settings.input.gyro().threshold == 1.0);
}

TEST_CASE("profiles.gyro_accepts_physical_button_activation_and_closed_numeric_endpoints",
    "[unit][profiles][gyro]") {
    constexpr std::string_view profile = R"(
[input]
layout = "playstation"

[input.gyro]
enabled = true
activation = "cross"
sensitivity_x = 2000
sensitivity_y = 2000
deadzone = 0
)";
    const auto parsed = parse_profile(profile);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    const auto& settings = parsed->settings.input.gyro();
    CHECK(settings.enabled);
    CHECK(settings.activation == source::face_bottom);
    CHECK(settings.threshold == 0.5);
    CHECK(settings.sensitivity_x == 2000.0);
    CHECK(settings.sensitivity_y == 2000.0);
    CHECK(settings.deadzone == 0.0);
}

TEST_CASE("profiles.gyro_accepts_threshold_and_deadzone_upper_endpoints",
    "[unit][profiles][gyro]") {
    constexpr std::string_view profile = R"(
[input.gyro]
enabled = true
activation = "left_trigger"
threshold = 1
deadzone = 1
)";
    const auto parsed = parse_profile(profile);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->diagnostics.empty());
    CHECK(parsed->settings.input.gyro().threshold == 1.0);
    CHECK(parsed->settings.input.gyro().deadzone == 1.0);
}

TEST_CASE("profiles.gyro_rejects_nonphysical_activation_sources_and_button_thresholds",
    "[unit][profiles][gyro]") {
    SECTION("touch contacts are excluded") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = true
activation = "touchpad_left"
)",
            "ordinary button or analog trigger");
    }
    SECTION("gestures are excluded") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = true
activation = "tap"
)",
            "ordinary button or analog trigger");
    }
    SECTION("threshold is trigger-only") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = true
activation = "face_bottom"
threshold = 0.5
)",
            "allowed only for a trigger activation");
    }
}

TEST_CASE("profiles.gyro_malformed_settings_report_diagnostics_and_use_defaults",
    "[unit][profiles][gyro]") {
    SECTION("invalid bool") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = "yes"
)",
            "enabled must be a TOML boolean");
    }
    SECTION("sensitivity must be positive and bounded") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = true
sensitivity_x = 2001
)",
            "sensitivity_x");
    }
    SECTION("sensitivity lower bound is exclusive") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = true
sensitivity_y = 0
)",
            "sensitivity_y must be finite and in (0.000000, 2000.000000]");
    }
    SECTION("threshold lower bound is exclusive") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = true
threshold = 0
)",
            "threshold must be finite and in (0.000000, 1.000000]");
    }
    SECTION("nonfinite numbers are rejected") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = true
sensitivity_x = nan
)",
            "sensitivity_x must be finite and in (0.000000, 2000.000000]");
    }
    SECTION("deadzone is bounded") {
        check_rejected_gyro_profile(R"(
[input.gyro]
deadzone = -0.01
)",
            "deadzone");
    }
    SECTION("unknown fields are diagnosed") {
        check_rejected_gyro_profile(R"(
[input.gyro]
enabled = true
scale = 3
)",
            "Unknown input.gyro field");
    }
}
