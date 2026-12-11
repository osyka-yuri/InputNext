#pragma once

#include <inputnext/device_metadata.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace inputnext::metadata_detail {

struct utf16_buffer_view final {
    const char16_t* data{};
    std::size_t code_units{};
};

struct pnp_transport_evidence final {
    metadata_field<transport_metadata> properties;
    std::u16string_view device;
    std::u16string_view parent;
};

[[nodiscard]] physical_transport classify_transport_enumerator(std::u16string_view name) noexcept;
[[nodiscard]] metadata_field<transport_metadata> resolve_transport_properties(
    const metadata_field<std::u16string>& enumerator,
    const metadata_field<physical_transport>& bus) noexcept;
[[nodiscard]] bool needs_pnp_instance_ids(
    const metadata_field<transport_metadata>& properties) noexcept;

// Inspect the exact device and at most four ancestors. Reaching the limit
// without finding a transport preserves the absence required by the PnP fallback.
template <typename Node>
[[nodiscard]] metadata_field<transport_metadata> walk_transport_properties(Node device,
    metadata_field<Node>& immediate_parent,
    const auto& read_transport,
    const auto& read_parent) {
    constexpr unsigned int max_nodes = 5U;
    metadata_field<transport_metadata> read_error{
        .availability = metadata_availability::not_present};
    for (unsigned int remaining = max_nodes;; --remaining) {
        const auto transport = read_transport(device);
        if (transport.has_value() || transport.availability == metadata_availability::ambiguous) {
            // Native USB on the starting node still needs the immediate parent for the
            // Bluetooth veto. Do not query that parent's transport properties.
            if (remaining == max_nodes && needs_pnp_instance_ids(transport)) {
                immediate_parent = read_parent(device);
            }
            return transport;
        }
        if (transport.availability != metadata_availability::not_present &&
            read_error.availability == metadata_availability::not_present) {
            read_error = transport;
        }
        if (remaining == 1U) {
            return read_error;
        }
        const auto parent = read_parent(device);
        if (remaining == max_nodes) {
            immediate_parent = parent;
        }
        if (!parent.has_value()) {
            if (parent.availability == metadata_availability::not_present) {
                return read_error;
            }
            return {.availability = parent.availability, .native_code = parent.native_code};
        }
        device = parent.value;
    }
}

[[nodiscard]] metadata_field<std::string> copy_bounded_pnp_path(std::string_view input,
    std::uint32_t native_code = 0U);
[[nodiscard]] metadata_field<std::u16string> copy_bounded_utf16(utf16_buffer_view input,
    std::size_t max_content_code_units);
[[nodiscard]] metadata_field<std::u16string> copy_bounded_utf16_content(std::u16string_view input,
    std::size_t max_content_code_units);
[[nodiscard]] metadata_field<transport_metadata> infer_transport_from_pnp_path(
    std::string_view pnp_path);
[[nodiscard]] metadata_field<transport_metadata> resolve_pnp_transport(
    pnp_transport_evidence evidence) noexcept;
[[nodiscard]] metadata_field<metadata_device_model> classify_device_model(
    const native_device_facts& facts) noexcept;
[[nodiscard]] metadata_field<hardware_capabilities> derive_hardware_capabilities(
    const native_device_facts& facts) noexcept;

} // namespace inputnext::metadata_detail
