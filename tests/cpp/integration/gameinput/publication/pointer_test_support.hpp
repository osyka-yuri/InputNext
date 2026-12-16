#pragma once

#include "gameinput/input_profile.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/pointer_tracker.hpp"
#include "input/touch_resolver.hpp"

#include <inputnext/device_metadata.hpp>
#include <inputnext/gamepad_state.hpp>

#include <cstdint>
#include <optional>

namespace inputnext::gameinput_test_support {

[[nodiscard]] inline gameinput_detail::native_input_profile pointer_profile() {
    return gameinput_detail::native_input_profile{
        .history = gameinput_detail::input_history_path::composite,
        .reason = gameinput_detail::input_fallback_reason::none,
        .callback_coherent = true,
        .coordinates = gameinput_detail::touch_coordinate_source::surface,
        .surface_width = 1920U,
        .surface_height = 1080U,
        .transport = physical_transport::usb,
    };
}

[[nodiscard]] inline input::pointer_contacts_observation empty_contacts(
    const std::uint64_t timestamp) {
    return input::pointer_contacts_observation{
        .status = input::observation_status::observed,
        .complete = true,
        .surface_width = 1920.0,
        .surface_height = 1080.0,
        .source_timestamp = timestamp,
    };
}

[[nodiscard]] inline input::pointer_contacts_observation one_contact(const std::uint64_t timestamp,
    input::touch_contact contact) {
    auto result = empty_contacts(timestamp);
    contact.active = true;
    result.contacts[0U] = contact;
    result.contact_count = 1U;
    return result;
}

[[nodiscard]] inline gameinput_detail::reading_parts pointer_read(const std::uint64_t qpc,
    const input::pointer_contacts_observation& contacts,
    const std::optional<gamepad_state>& pad = std::nullopt) {
    return gameinput_detail::reading_parts{
        .pad = pad,
        .source_timestamp_us = contacts.source_timestamp,
        .observation_qpc = qpc,
        .pointer_contacts = contacts,
    };
}

} // namespace inputnext::gameinput_test_support
