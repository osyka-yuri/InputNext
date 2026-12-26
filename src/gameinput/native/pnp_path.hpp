#pragma once

#include <inputnext/device_metadata.hpp>

#include <string>
#include <string_view>
#include <utility>

namespace inputnext::gameinput_detail {

template <typename Device>
[[nodiscard]] inline metadata_field<std::string> read_checked_pnp_path(Device& device) {
    const auto required = device.GetPnpPath(0U, nullptr);
    if (required == 0U) {
        return metadata_field<std::string>{.availability = metadata_availability::unavailable};
    }
    if (required > max_pnp_path_utf8_bytes + 1U) {
        return metadata_field<std::string>{
            .availability = metadata_availability::capacity_exceeded};
    }

    std::string path(required, '\x7f');
    const auto returned = device.GetPnpPath(required, path.data());
    if (returned == 0U || returned > required) {
        return metadata_field<std::string>{.availability = metadata_availability::unavailable};
    }

    const auto returned_view = std::string_view{path.data(), returned};
    const auto length = returned_view.find('\0');
    if (length == std::string_view::npos) {
        return metadata_field<std::string>{
            .availability = metadata_availability::capacity_exceeded};
    }
    path.resize(length);
    if (path.empty()) {
        return metadata_field<std::string>{.availability = metadata_availability::not_present};
    }
    return metadata_field<std::string>{.availability = metadata_availability::available,
        .value = std::move(path)};
}

} // namespace inputnext::gameinput_detail
