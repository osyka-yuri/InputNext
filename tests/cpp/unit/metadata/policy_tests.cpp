#include <inputnext/device_metadata.hpp>

#include <metadata/policy.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

using namespace inputnext;
using namespace inputnext::metadata_detail;

namespace {

constexpr metadata_field<transport_metadata> missing_transport_properties{
    .availability = metadata_availability::not_present};

[[nodiscard]] std::vector<char16_t> terminated_text(const std::size_t content_units,
    const char16_t value) {
    std::vector<char16_t> result(content_units + 1U, value);
    result.back() = u'\0';
    return result;
}

[[nodiscard]] native_device_facts dualsense_facts(const std::uint16_t product) {
    native_device_facts facts{};
    facts.vendor_id = {.availability = metadata_availability::available,
        .value = 0x054CU,
        .native_code = 0U};
    facts.product_id = {.availability = metadata_availability::available,
        .value = product,
        .native_code = 0U};
    return facts;
}

} // namespace

TEST_CASE("metadata.bounds.headset_utf16_uses_buffer_including_nul", "[unit][metadata][bounds]") {
    const auto maximum = terminated_text(headset_endpoint_content_code_units, u'x');
    const auto accepted = copy_bounded_utf16({.data = maximum.data(), .code_units = maximum.size()},
        headset_endpoint_content_code_units);
    REQUIRE(accepted.has_value());
    CHECK(accepted.value.size() == headset_endpoint_content_code_units);

    const auto over_limit = terminated_text(headset_endpoint_content_code_units + 1U, u'x');
    const auto rejected =
        copy_bounded_utf16({.data = over_limit.data(), .code_units = over_limit.size()},
            headset_endpoint_content_code_units);
    CHECK(rejected.availability == metadata_availability::capacity_exceeded);
    CHECK(rejected.value.empty());

    const std::array<char16_t, 1U> empty{u'\0'};
    CHECK(copy_bounded_utf16({.data = empty.data(), .code_units = empty.size()},
              headset_endpoint_content_code_units)
              .availability == metadata_availability::not_present);
    CHECK(copy_bounded_utf16({.data = nullptr, .code_units = empty.size()},
              headset_endpoint_content_code_units)
              .availability == metadata_availability::unavailable);

    const std::array<char16_t, 3U> unterminated{u'a', u'b', u'c'};
    const auto malformed =
        copy_bounded_utf16({.data = unterminated.data(), .code_units = unterminated.size()}, 2U);
    CHECK(malformed.availability == metadata_availability::unavailable);
    CHECK(malformed.value.empty());
}

TEST_CASE("metadata.bounds.haptic_utf16_uses_its_smaller_buffer", "[unit][metadata][bounds]") {
    const auto maximum = terminated_text(haptic_endpoint_content_code_units, u'h');
    const auto accepted = copy_bounded_utf16({.data = maximum.data(), .code_units = maximum.size()},
        haptic_endpoint_content_code_units);
    REQUIRE(accepted.has_value());
    CHECK(accepted.value.size() == haptic_endpoint_content_code_units);

    const auto over_limit = terminated_text(haptic_endpoint_content_code_units + 1U, u'h');
    const auto rejected =
        copy_bounded_utf16({.data = over_limit.data(), .code_units = over_limit.size()},
            haptic_endpoint_content_code_units);
    CHECK(rejected.availability == metadata_availability::capacity_exceeded);
    CHECK(rejected.value.empty());

    const auto empty_content = copy_bounded_utf16_content({}, haptic_endpoint_content_code_units);
    CHECK(empty_content.availability == metadata_availability::not_present);
    const std::u16string embedded_nul{u'a', u'\0', u'b'};
    CHECK(
        copy_bounded_utf16_content(embedded_nul, haptic_endpoint_content_code_units).availability ==
        metadata_availability::unavailable);
}

TEST_CASE("metadata.bounds.pnp_path_has_an_explicit_utf8_byte_cap", "[unit][metadata][bounds]") {
    const std::string maximum(max_pnp_path_utf8_bytes, 'x');
    const auto accepted = copy_bounded_pnp_path(maximum);
    REQUIRE(accepted.has_value());
    CHECK(accepted.value.size() == max_pnp_path_utf8_bytes);

    const std::string over_limit(max_pnp_path_utf8_bytes + 1U, 'x');
    const auto rejected = copy_bounded_pnp_path(over_limit);
    CHECK(rejected.availability == metadata_availability::capacity_exceeded);
    CHECK(rejected.value.empty());
    CHECK(copy_bounded_pnp_path({}).availability == metadata_availability::not_present);

    const std::string invalid_utf8{"\xC0\x80", 2U};
    CHECK(copy_bounded_pnp_path(invalid_utf8).availability == metadata_availability::unavailable);
    const std::string embedded_nul{"USB\0path", 8U};
    CHECK(copy_bounded_pnp_path(embedded_nul).availability == metadata_availability::unavailable);
}

TEST_CASE("metadata.policy.transport_heuristics_preserve_their_provenance",
    "[unit][metadata][policy]") {
    const auto usb = infer_transport_from_pnp_path(R"(\\?\HID#VID_054C&PID_0CE6#usb)");
    REQUIRE(usb.has_value());
    CHECK(usb.value.value == physical_transport::usb);
    CHECK(usb.value.provenance == transport_provenance::pnp_path_heuristic);

    const auto bluetooth = infer_transport_from_pnp_path(R"(\\?\BTHENUM#device)");
    REQUIRE(bluetooth.has_value());
    CHECK(bluetooth.value.value == physical_transport::bluetooth);

    const auto other_wireless = infer_transport_from_pnp_path(R"(\\?\ACPI#wireless-controller)");
    REQUIRE(other_wireless.has_value());
    CHECK(other_wireless.value.value == physical_transport::other_wireless);

    const auto unknown = infer_transport_from_pnp_path(R"(\\?\HID#controller)");
    CHECK(unknown.availability == metadata_availability::unavailable);
    CHECK(unknown.value.value == physical_transport::unknown);
    CHECK(unknown.value.provenance == transport_provenance::unavailable);
}

TEST_CASE("metadata.policy.native_transport_stops_at_the_first_conclusive_node",
    "[unit][metadata][policy]") {
    constexpr metadata_field<transport_metadata> usb{.availability =
                                                         metadata_availability::available,
        .value = {.value = physical_transport::usb,
            .provenance = transport_provenance::native_bus_type}};
    constexpr metadata_field<transport_metadata> bluetooth{.availability =
                                                               metadata_availability::available,
        .value = {.value = physical_transport::bluetooth,
            .provenance = transport_provenance::native_enumerator}};
    constexpr metadata_field<transport_metadata> failure{.native_code = 5U};
    for (const auto first : {usb, bluetooth, missing_transport_properties, failure}) {
        const std::array observations{first, usb, failure};
        metadata_field<std::size_t> immediate_parent{};
        std::size_t properties_read{};
        std::size_t parents_read{};
        const auto result = walk_transport_properties(
            std::size_t{0},
            immediate_parent,
            [&](const std::size_t node) {
                ++properties_read;
                return observations.at(node);
            },
            [&](const std::size_t node) {
                ++parents_read;
                return metadata_field<std::size_t>{.availability = metadata_availability::available,
                    .value = node + 1U};
            });
        const bool read_parent_properties = !first.has_value();
        const bool needed_parent =
            read_parent_properties || first.value.value == physical_transport::usb;
        const auto expected = read_parent_properties ? usb : first;
        CHECK(result.availability == expected.availability);
        CHECK(result.value == expected.value);
        CHECK(result.native_code == expected.native_code);
        CHECK(properties_read == (read_parent_properties ? 2U : 1U));
        CHECK(parents_read == (needed_parent ? 1U : 0U));
        CHECK(immediate_parent.has_value() == needed_parent);
        if (immediate_parent.has_value()) {
            const auto resolved = resolve_pnp_transport({.properties = result,
                .device = uR"(HID\VID_054C&PID_0CE6\1)",
                .parent = uR"(BTHENUM\VID_054C&PID_0CE6\2)"});
            CHECK(resolved.availability == metadata_availability::ambiguous);
        }
    }
}

TEST_CASE("metadata.policy.native_properties_preserve_independent_evidence",
    "[unit][metadata][policy]") {
    metadata_field<std::u16string> enumerator{.availability = metadata_availability::available,
        .value = u"USB"};
    metadata_field<physical_transport> bus{.native_code = 19U};
    CHECK(resolve_transport_properties(enumerator, bus).value.provenance ==
          transport_provenance::native_enumerator);

    bus = {.availability = metadata_availability::available, .value = physical_transport::usb};
    enumerator.value = u"BTHENUM";
    CHECK(resolve_transport_properties(enumerator, bus).availability ==
          metadata_availability::ambiguous);

    enumerator = {.native_code = 19U};
    CHECK(resolve_transport_properties(enumerator, bus).value.provenance ==
          transport_provenance::native_bus_type);
    bus = {.availability = metadata_availability::not_present};
    const auto failure = resolve_transport_properties(enumerator, bus);
    CHECK(failure.availability == metadata_availability::unavailable);
    CHECK(failure.native_code == 19U);
}

TEST_CASE("metadata.policy.incomplete_transport_walk_cannot_enable_instance_id_fallback",
    "[unit][metadata][policy]") {
    constexpr metadata_field<transport_metadata> usb{.availability =
                                                         metadata_availability::available,
        .value = {.value = physical_transport::usb,
            .provenance = transport_provenance::native_bus_type}};
    constexpr metadata_field<transport_metadata> property_error{.native_code = 19U};
    for (const auto first : {missing_transport_properties, property_error, usb}) {
        metadata_field<std::size_t> immediate_parent{};
        const auto result = walk_transport_properties(
            std::size_t{0},
            immediate_parent,
            [&](const std::size_t node) {
                return node == 0U ? first : missing_transport_properties;
            },
            [&](const std::size_t node) {
                if (first.native_code != 0U && node == 0U) {
                    return metadata_field<std::size_t>{.availability =
                                                           metadata_availability::available,
                        .value = 1U};
                }
                if (first.native_code != 0U) {
                    return metadata_field<std::size_t>{
                        .availability = metadata_availability::not_present};
                }
                return metadata_field<std::size_t>{.native_code = 13U};
            });
        const auto expected = first.has_value()
                                  ? first
                                  : metadata_field<transport_metadata>{
                                        .native_code = first.native_code != 0U ? 19U : 13U};
        CHECK(result.availability == expected.availability);
        CHECK(result.native_code == expected.native_code);
        if (first.has_value()) {
            CHECK(immediate_parent.availability == metadata_availability::unavailable);
            CHECK(immediate_parent.native_code == 13U);
        }
    }
}

TEST_CASE("metadata.policy.exhausted_transport_walk_keeps_missing_properties",
    "[unit][metadata][policy]") {
    metadata_field<std::size_t> immediate_parent{};
    std::size_t properties_read{};
    std::size_t parents_read{};
    const auto properties = walk_transport_properties(
        std::size_t{0},
        immediate_parent,
        [&](std::size_t) {
            ++properties_read;
            return missing_transport_properties;
        },
        [&](const std::size_t node) {
            ++parents_read;
            return metadata_field<std::size_t>{.availability = metadata_availability::available,
                .value = node + 1U};
        });
    CHECK(properties_read == 5U);
    CHECK(parents_read == 4U);
    REQUIRE(immediate_parent.has_value());
    CHECK(immediate_parent.value == 1U);
    CHECK(properties.availability == metadata_availability::not_present);
    const auto transport = resolve_pnp_transport({.properties = properties,
        .device = uR"(HID\VID_054C&PID_0CE6\1)",
        .parent = uR"(USB\VID_054C&PID_0CE6\1)"});
    CHECK(transport.has_value());
    CHECK(transport.value.value == physical_transport::usb);
}

TEST_CASE("metadata.policy.transport_enumerator_is_exact_and_case_insensitive",
    "[unit][metadata][policy]") {
    CHECK(classify_transport_enumerator(u"bThLeDeViCe") == physical_transport::bluetooth);
    CHECK(classify_transport_enumerator(u"bthenum") == physical_transport::bluetooth);
    CHECK(classify_transport_enumerator(u"xUsB") == physical_transport::usb);
    CHECK(classify_transport_enumerator(u"usb") == physical_transport::usb);
    CHECK(classify_transport_enumerator(u"pcI") == physical_transport::other);
    CHECK(classify_transport_enumerator(u"usbHub") == physical_transport::unknown);
}

TEST_CASE("metadata.policy.pnp_instance_ids_confirm_the_transport_of_the_same_device",
    "[unit][metadata][policy]") {
    constexpr std::u16string_view dualsense = uR"(HID\VID_054C&PID_0CE6&MI_03\256&abc&0&0&0)";
    const auto usb = resolve_pnp_transport({.properties = missing_transport_properties,
        .device = dualsense,
        .parent = uR"(usb\vid_054c&pid_0ce6&mi_03\256&abc&0&0&0)"});
    REQUIRE(usb.has_value());
    CHECK(usb.value.value == physical_transport::usb);
    CHECK(usb.value.provenance == transport_provenance::native_enumerator);

    constexpr std::u16string_view bluetooth_id = uR"(BTHENUM\VID_054C&PID_0CE6\256&abc&0&0&0)";
    const auto bluetooth = resolve_pnp_transport(
        {.properties = missing_transport_properties, .device = dualsense, .parent = bluetooth_id});
    REQUIRE(bluetooth.has_value());
    CHECK(bluetooth.value.value == physical_transport::bluetooth);
    CHECK(bluetooth.value.provenance == transport_provenance::native_enumerator);
    CHECK(resolve_pnp_transport(
              {.properties = missing_transport_properties, .device = bluetooth_id, .parent = {}})
              .value.value == physical_transport::bluetooth);
}

TEST_CASE("metadata.policy.pnp_instance_ids_reject_unrelated_or_malformed_evidence",
    "[unit][metadata][policy]") {
    constexpr std::u16string_view dualsense = uR"(HID\VID_054C&PID_0CE6&MI_03\256&abc&0&0&0)";
    for (const std::u16string_view id : {uR"(USB\ROOT_HUB30\1)",
             uR"(USB\VID_8087&PID_0026\1)",
             uR"(USB\VID_054C&PID_0DF2\1)",
             uR"(WINEBUS\VID_054C&PID_0CE6\1)",
             uR"(HID\VID_054C&PID_0CE6\usb)",
             uR"(USB\VID_054C&PID_0CE60\1)"}) {
        CHECK(resolve_pnp_transport(
                  {.properties = missing_transport_properties, .device = dualsense, .parent = id})
                  .availability == metadata_availability::not_present);
    }
    CHECK(resolve_pnp_transport({.properties = missing_transport_properties,
                                    .device = uR"(HID\VID_054C&PID_0CEZ\1)",
                                    .parent = uR"(USB\VID_054C&PID_0CEZ\1)"})
              .availability == metadata_availability::not_present);
    CHECK(resolve_pnp_transport({.properties = missing_transport_properties,
                                    .device = uR"(USB\VID_054C&PID_0CE6\1)",
                                    .parent = uR"(BTHENUM\VID_054C&PID_0CE6\)"})
              .availability == metadata_availability::unavailable);
}

TEST_CASE("metadata.policy.pnp_transport_preserves_native_facts_and_read_failures",
    "[unit][metadata][policy]") {
    pnp_transport_evidence evidence{.properties = {},
        .device = uR"(HID\VID_054C&PID_0CE6\1)",
        .parent = uR"(USB\VID_054C&PID_0CE6\1)"};
    for (const auto availability : {metadata_availability::unavailable,
             metadata_availability::ambiguous,
             metadata_availability::capacity_exceeded}) {
        evidence.properties = {.availability = availability, .native_code = 5U};
        const auto transport = resolve_pnp_transport(evidence);
        CHECK(transport.availability == availability);
        CHECK(transport.native_code == 5U);
    }

    evidence.properties = {.availability = metadata_availability::available,
        .value = {.value = physical_transport::bluetooth,
            .provenance = transport_provenance::native_enumerator}};
    CHECK(resolve_pnp_transport(evidence).value == evidence.properties.value);

    evidence.properties.value = {.value = physical_transport::usb,
        .provenance = transport_provenance::native_bus_type};
    CHECK(resolve_pnp_transport(evidence).value == evidence.properties.value);
}

TEST_CASE("metadata.policy.pnp_transport_blocks_usb_when_bluetooth_is_present",
    "[unit][metadata][policy]") {
    pnp_transport_evidence evidence{.properties = missing_transport_properties,
        .device = uR"(BTHENUM\VID_054C&PID_0CE6\1)",
        .parent = uR"(USB\VID_8087&PID_0026\2)"};
    CHECK(resolve_pnp_transport(evidence).value.value == physical_transport::bluetooth);

    evidence.parent = uR"(USB\VID_054C&PID_0CE6\1)";
    CHECK(resolve_pnp_transport(evidence).availability == metadata_availability::ambiguous);

    evidence.device = uR"(USB\VID_054C&PID_0CE6\1)";
    evidence.parent = uR"(BTHENUM\{SERVICE}_VID&0002054C_PID&0CE6\2)";
    CHECK(resolve_pnp_transport(evidence).availability == metadata_availability::ambiguous);

    evidence.properties = {.availability = metadata_availability::available,
        .value = {.value = physical_transport::usb,
            .provenance = transport_provenance::native_bus_type}};
    evidence.device = uR"(HID\VID_054C&PID_0CE6\1)";
    CHECK(resolve_pnp_transport(evidence).availability == metadata_availability::ambiguous);
}

TEST_CASE("metadata.policy.capabilities_copy_model_facts_without_creating_operations",
    "[unit][metadata][policy]") {
    const auto dualsense = dualsense_facts(0x0CE6U);
    const auto dualsense_model = classify_device_model(dualsense);
    REQUIRE(dualsense_model.has_value());
    CHECK(dualsense_model.value == metadata_device_model::dualsense);
    const auto dualsense_capabilities = derive_hardware_capabilities(dualsense);
    REQUIRE(dualsense_capabilities.has_value());
    CHECK(dualsense_capabilities.value.gamepad);
    CHECK(dualsense_capabilities.value.adaptive_left_trigger);
    CHECK(dualsense_capabilities.value.adaptive_right_trigger);
    CHECK(dualsense_capabilities.value.lightbar);
    CHECK(dualsense_capabilities.value.player_leds);
    CHECK(dualsense_capabilities.value.microphone_led);
    CHECK(dualsense_capabilities.value.gyroscope);
    CHECK(dualsense_capabilities.value.accelerometer);
    CHECK_FALSE(dualsense_capabilities.value.paddles);

    const auto edge = dualsense_facts(0x0DF2U);
    const auto edge_model = classify_device_model(edge);
    REQUIRE(edge_model.has_value());
    CHECK(edge_model.value == metadata_device_model::dualsense_edge);
    const auto edge_capabilities = derive_hardware_capabilities(edge);
    REQUIRE(edge_capabilities.has_value());
    CHECK(edge_capabilities.value.paddles);
    CHECK(edge_capabilities.value.adaptive_left_trigger);
    CHECK(edge_capabilities.value.gyroscope);

    native_device_facts generic{};
    generic.vendor_id = {.availability = metadata_availability::available,
        .value = 0x1234U,
        .native_code = 0U};
    generic.product_id = {.availability = metadata_availability::available,
        .value = 0x5678U,
        .native_code = 0U};
    generic.gameinput_capabilities = {.availability = metadata_availability::available,
        .value = native_gameinput_capabilities{.gamepad = true,
            .low_frequency_rumble = false,
            .high_frequency_rumble = true,
            .left_trigger_rumble = false,
            .right_trigger_rumble = true},
        .native_code = 0U};
    const auto generic_model = classify_device_model(generic);
    REQUIRE(generic_model.has_value());
    CHECK(generic_model.value == metadata_device_model::generic_gamepad);
    const auto generic_capabilities = derive_hardware_capabilities(generic);
    REQUIRE(generic_capabilities.has_value());
    CHECK(generic_capabilities.value.gamepad);
    CHECK_FALSE(generic_capabilities.value.low_frequency_rumble);
    CHECK(generic_capabilities.value.high_frequency_rumble);
    CHECK(generic_capabilities.value.trigger_rumble);
    CHECK_FALSE(generic_capabilities.value.adaptive_left_trigger);
    CHECK_FALSE(generic_capabilities.value.paddles);

    const auto unsupported_caps = derive_hardware_capabilities(native_device_facts{});
    CHECK(unsupported_caps.availability == metadata_availability::unavailable);
}

TEST_CASE("metadata.defaults_do_not_claim_battery_or_transport_facts", "[unit][metadata][policy]") {
    const metadata_snapshot snapshot{};
    CHECK(snapshot.battery_telemetry.availability == metadata_availability::unsupported);
    CHECK(snapshot.transport.availability == metadata_availability::unavailable);
    CHECK(snapshot.transport.value.value == physical_transport::unknown);
    CHECK(snapshot.transport.value.provenance == transport_provenance::unavailable);
}
