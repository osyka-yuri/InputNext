#pragma once

#include <inputnext/device_metadata.hpp>

#include <cstdint>
#include <optional>

namespace inputnext::metadata_detail {

struct vendor_product_id final {
    std::uint16_t vendor;
    std::uint16_t product;
};

[[nodiscard]] constexpr std::optional<metadata_device_model> dualsense_model(
    vendor_product_id id) noexcept {
    if (id.vendor != 0x054CU) {
        return std::nullopt;
    }
    switch (id.product) {
    case 0x0CE6U:
        return metadata_device_model::dualsense;
    case 0x0DF2U:
        return metadata_device_model::dualsense_edge;
    default:
        return std::nullopt;
    }
}

} // namespace inputnext::metadata_detail
