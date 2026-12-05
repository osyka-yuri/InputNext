#pragma once

#include "input/system_input_events.hpp"
#include "wire.hpp"

#include <array>
#include <cstdint>
#include <optional>

namespace inputnext::input {
class program;
}

namespace inputnext::system_input::detail {

class bridge_configuration final {
public:
    [[nodiscard]] static std::optional<bridge_configuration> from_program(
        const input::program& mappings) noexcept;

    [[nodiscard]] wire::handshake hello(const std::array<std::uint8_t, 16U>& nonce) const noexcept;
    [[nodiscard]] bool allows(const frame& event) const noexcept;

private:
    wire::catalogue catalogue_{};
    wire::catalogue_masks masks_{};
};

} // namespace inputnext::system_input::detail
