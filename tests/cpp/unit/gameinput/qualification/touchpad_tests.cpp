#include "gameinput/input_profile.hpp"
#include "gameinput/input_qualification.hpp"
#include "gameinput/reading_capture.hpp"
#include "input/gyro_settings.hpp"
#include "input/program.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <inputnext/device_metadata.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

using namespace inputnext;
using namespace inputnext::gameinput_detail;

namespace {

[[nodiscard]] input_qualification_facts candidate_facts() noexcept {
    static constexpr std::array<std::uint32_t, 15U>
        labels{80U, 78U, 79U, 81U, 112U, 118U, 0U, 0U, 100U, 99U, 114U, 120U, 0U, 0U, 0U};
    return input_qualification_facts{
        .runtime_version = {.availability = metadata_availability::available,
            .value = {.major = 4U, .minor = 1U, .build = 315U, .revision = 0U}},
        .vendor_id = {.availability = metadata_availability::available, .value = 0x054CU},
        .product_id = {.availability = metadata_availability::available, .value = 0x0CE6U},
        .gamepad_supported = true,
        .controller_button_supported = true,
        .touch_supported = true,
        .button_count = 15U,
        .button_labels_complete = true,
        .button_labels = std::span<const std::uint32_t>{labels},
        .touch_surface_count = 1U,
        .touchpad_surface =
            touchpad_surface_shape{.width = 1920U, .height = 1080U, .max_contacts = 2U},
        .transport = {.availability = metadata_availability::available,
            .value = {.value = physical_transport::usb,
                .provenance = transport_provenance::native_bus_type}},
    };
}

[[nodiscard]] std::array<std::uint16_t, 4U> expected_runtime_version(
    const input_qualification_facts& facts) noexcept {
    if (!facts.runtime_version.has_value()) {
        return {};
    }
    const auto& version = facts.runtime_version.value;
    return {version.major, version.minor, version.build, version.revision};
}

void require_composite_touchpad(const input_qualification_facts& facts) {
    const auto profile = qualify_native_input(facts);
    CHECK(profile.history == input_history_path::composite);
    CHECK(profile.reason == input_fallback_reason::none);
    CHECK(profile.callback_coherent);
    CHECK(profile.touch_enabled());
    CHECK(profile.click_button == 13U);
    CHECK(profile.button_count == 15U);
    CHECK(profile.coordinates == touch_coordinate_source::surface);
    CHECK(profile.surface_index == 0U);
    CHECK(profile.surface_width == 1920U);
    CHECK(profile.surface_height == 1080U);
    CHECK(profile.runtime_version == expected_runtime_version(facts));
    CHECK(profile.transport == physical_transport::usb);
}

void require_gamepad_fallback(const input_qualification_facts& facts,
    const input_fallback_reason reason) {
    const auto profile = qualify_native_input(facts);
    CHECK(profile.history == input_history_path::gamepad);
    CHECK(profile.reason == reason);
    CHECK(!profile.touch_enabled());
    CHECK(profile.coordinates == touch_coordinate_source::none);

    const auto expected_transport =
        facts.transport.has_value() ? facts.transport.value.value : physical_transport::unknown;
    CHECK(profile.runtime_version == expected_runtime_version(facts));
    CHECK(profile.transport == expected_transport);
}

} // namespace

TEST_CASE("gameinput.qualification_gyro_requires_native_usb_and_is_independent_of_touch",
    "[unit][gameinput][qualification][gyro]") {
    auto facts = candidate_facts();
    facts.product_id.value = GENERATE(std::uint16_t{0x0CE6U}, std::uint16_t{0x0DF2U});
    CHECK_FALSE(qualify_native_input(facts).gyro_capable);
    facts.gyrometer_supported = true;
    REQUIRE(qualify_native_input(facts).gyro_capable);

    SECTION("missing touch descriptor still permits motion") {
        facts.touchpad_surface.reset();
        facts.transport.value.provenance = transport_provenance::native_enumerator;
        const auto profile = qualify_native_input(facts);
        CHECK(profile.gyro_capable);
        CHECK_FALSE(profile.touch_enabled());
    }
    SECTION("heuristic USB identification") {
        facts.transport.value.provenance = transport_provenance::pnp_path_heuristic;
        CHECK_FALSE(qualify_native_input(facts).gyro_capable);
    }
    SECTION("Bluetooth") {
        facts.transport.value.value = physical_transport::bluetooth;
        CHECK_FALSE(qualify_native_input(facts).gyro_capable);
    }
    SECTION("different Sony product") {
        facts.product_id.value ^= 1U;
        CHECK_FALSE(qualify_native_input(facts).gyro_capable);
    }
    SECTION("sensor device without gamepad input") {
        facts.gamepad_supported = false;
        CHECK_FALSE(qualify_native_input(facts).gyro_capable);
    }
}

TEST_CASE("gameinput.qualification_accepts_dualsense_usb_touchpad",
    "[unit][gameinput][qualification]") {
    auto facts = candidate_facts();
    facts.product_id.value = GENERATE(std::uint16_t{0x0CE6U}, std::uint16_t{0x0DF2U});
    std::array<std::uint32_t, 15U> labels{};
    std::ranges::copy(facts.button_labels, labels.begin());
    facts.button_labels = labels;

    SECTION("labeled click on the observed x86 layout") {
        labels[13U] = gameinput_touchpad_button_label;
    }
    SECTION("unlabeled click on the observed x64 layout") {
    }
    SECTION("USB identified by the native enumerator") {
        facts.transport.value.provenance = transport_provenance::native_enumerator;
    }
    SECTION("different GameInput runtime version still qualifies when capabilities match") {
        facts.runtime_version.value = {.major = 4U, .minor = 2U, .build = 1U, .revision = 7U};
    }
    SECTION("unavailable runtime version metadata still qualifies when capabilities match") {
        facts.runtime_version.availability = metadata_availability::unavailable;
    }

    require_composite_touchpad(facts);
}

TEST_CASE("gameinput.edge_usb_exposes_default_click_routes_and_gyro_together",
    "[unit][gameinput][qualification][gyro]") {
    auto facts = candidate_facts();
    facts.product_id.value = 0x0DF2U;
    facts.gyrometer_supported = true;
    std::array<std::uint32_t, 15U> labels{};
    std::ranges::copy(facts.button_labels, labels.begin());
    labels[13U] = gameinput_touchpad_button_label;
    facts.button_labels = labels;

    const auto profile = qualify_native_input(facts);
    REQUIRE(profile.touch_enabled());
    CHECK(profile.click_button == 13U);
    CHECK(profile.pointer_capable());
    CHECK(profile.gyro_capable);

    const auto defaults = input::program::defaults();
    CHECK(select_reading_capture(defaults, profile).touch_click);
    CHECK_FALSE(select_reading_capture(defaults, profile).gyro);
    const auto builder = std::make_unique<input::program_builder>(defaults);
    builder->set_gyro(input::gyro_settings{.enabled = true});
    const auto mappings = builder->build();
    if (!mappings) {
        FAIL("Expected the default touch bindings and gyro settings to compile");
        return;
    }
    const auto capture = select_reading_capture(*mappings, profile);
    CHECK(capture.touch_click);
    CHECK(capture.gyro);

    facts.gyrometer_supported = false;
    const auto click_only = select_reading_capture(*mappings, qualify_native_input(facts));
    CHECK(click_only.touch_click);
    CHECK_FALSE(click_only.gyro);
}

TEST_CASE("gameinput.qualification_rejects_unverified_dualsense_usb_touchpad",
    "[unit][gameinput][qualification]") {
    auto facts = candidate_facts();
    facts.product_id.value = GENERATE(std::uint16_t{0x0CE6U}, std::uint16_t{0x0DF2U});
    std::array<std::uint32_t, 15U> labels{};
    std::ranges::copy(facts.button_labels, labels.begin());
    facts.button_labels = labels;

    SECTION("missing or unsupported surface descriptor") {
        facts.touchpad_surface.reset();
    }
    SECTION("zero surfaces") {
        facts.touch_surface_count = 0U;
    }
    SECTION("multiple surfaces") {
        facts.touch_surface_count = 2U;
    }
    SECTION("different surface width") {
        facts.touchpad_surface =
            touchpad_surface_shape{.width = 1919U, .height = 1080U, .max_contacts = 2U};
    }
    SECTION("different surface height") {
        facts.touchpad_surface =
            touchpad_surface_shape{.width = 1920U, .height = 1079U, .max_contacts = 2U};
    }
    SECTION("different contact capacity") {
        facts.touchpad_surface =
            touchpad_surface_shape{.width = 1920U, .height = 1080U, .max_contacts = 3U};
    }
    SECTION("the only touchpad label is at index 14") {
        labels[14U] = gameinput_touchpad_button_label;
    }
    SECTION("multiple touchpad button labels") {
        labels[13U] = gameinput_touchpad_button_label;
        labels[14U] = gameinput_touchpad_button_label;
    }
    SECTION("a touch label replaces a distinct control") {
        labels[9U] = gameinput_touchpad_button_label;
    }
    SECTION("the unlabeled layout changes") {
        labels[13U] = 1U;
    }
    SECTION("a different controller reports the same descriptor") {
        facts.product_id.value = 0x09CCU;
    }
    SECTION("the descriptor appears on Bluetooth") {
        facts.transport.value.value = physical_transport::bluetooth;
    }

    require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);
}

TEST_CASE("gameinput.qualification_rejects_missing_identity_and_transport_evidence",
    "[unit][gameinput][qualification][gyro]") {
    auto facts = candidate_facts();
    facts.product_id.value = GENERATE(std::uint16_t{0x0CE6U}, std::uint16_t{0x0DF2U});
    facts.gyrometer_supported = true;
    SECTION("wrong vendor with an identical product ID") {
        facts.vendor_id.value ^= 1U;
    }
    SECTION("missing vendor with a stale value") {
        facts.vendor_id.availability = metadata_availability::unavailable;
    }
    SECTION("ambiguous transport with a stale USB value") {
        facts.transport.availability = metadata_availability::ambiguous;
    }
    SECTION("missing product ID with a stale value") {
        facts.product_id.availability = metadata_availability::unavailable;
    }
    SECTION("USB inferred from path only") {
        facts.transport.value.provenance = transport_provenance::pnp_path_heuristic;
    }
    SECTION("missing transport") {
        facts.transport.availability = metadata_availability::unavailable;
    }
    SECTION("non-USB transport") {
        facts.transport.value.value = GENERATE(physical_transport::bluetooth,
            physical_transport::other_wireless,
            physical_transport::other);
    }
    require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);
    CHECK_FALSE(qualify_native_input(facts).gyro_capable);
}

TEST_CASE("gameinput.qualification_rejects_identifier_and_capability_changes",
    "[unit][gameinput][qualification]") {
    auto facts = candidate_facts();
    facts.vendor_id.value ^= 1U;
    require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);

    facts = candidate_facts();
    facts.product_id.value ^= 1U;
    require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);

    facts = candidate_facts();
    facts.gamepad_supported = false;
    require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);

    facts = candidate_facts();
    facts.controller_button_supported = false;
    require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);

    facts = candidate_facts();
    facts.touch_supported = false;
    require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);

    facts = candidate_facts();
    facts.touch_supported = false;
    facts.button_labels_complete = false;
    require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);
}

TEST_CASE("gameinput.qualification_rejects_incomplete_or_changed_descriptor",
    "[unit][gameinput][qualification]") {
    auto facts = candidate_facts();
    facts.button_labels_complete = false;
    require_gamepad_fallback(facts, input_fallback_reason::incoherent_reading);

    facts = candidate_facts();
    facts.button_count = 0U;
    facts.button_labels = {};
    require_gamepad_fallback(facts, input_fallback_reason::incoherent_reading);

    facts = candidate_facts();
    facts.button_count = 14U;
    require_gamepad_fallback(facts, input_fallback_reason::incoherent_reading);

    facts = candidate_facts();
    facts.button_labels = facts.button_labels.first(14U);
    require_gamepad_fallback(facts, input_fallback_reason::incoherent_reading);

    const auto expected_button_count = facts.button_count;
    for (std::size_t changed_index = 0U; changed_index < expected_button_count; ++changed_index) {
        facts = candidate_facts();
        std::array<std::uint32_t, 15U> changed_labels{};
        std::ranges::copy(facts.button_labels, changed_labels.begin());
        changed_labels[changed_index] ^= 1U;
        facts.button_labels = std::span<const std::uint32_t>{changed_labels};
        require_gamepad_fallback(facts, input_fallback_reason::unsupported_capability);
    }

    facts = candidate_facts();
    facts.button_count = 65U;
    facts.button_labels = {};
    require_gamepad_fallback(facts, input_fallback_reason::incoherent_reading);
}
