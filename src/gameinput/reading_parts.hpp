#pragma once

#include "input/gyro_velocity.hpp"
#include "input/pointer_tracker.hpp"
#include "input/touch_resolver.hpp"
#include <inputnext/gamepad_state.hpp>

#include <cstdint>
#include <optional>

namespace inputnext::gameinput_detail {

struct reading_parts final {
    std::optional<gamepad_state> pad = std::nullopt;
    std::optional<bool> guide = std::nullopt;
    std::uint64_t source_timestamp_us{};
    std::uint64_t observation_qpc{};
    std::optional<input::gyro_velocity> gyro = std::nullopt;
    bool gyro_failed{};
    std::optional<input::touch_observation> touch = std::nullopt;
    std::optional<input::pointer_contacts_observation> pointer_contacts = std::nullopt;
    // Source-resolved state travels with the accepted physical frame into callback capture.
    std::optional<input::touch_snapshot> resolved_touch = std::nullopt;
};

[[nodiscard]] inline bool has_coherent_click(const reading_parts& parts) noexcept {
    return parts.touch.has_value() &&
           parts.touch->click_status == input::observation_status::observed &&
           parts.touch->same_reading && parts.touch->source_timestamp == parts.source_timestamp_us;
}

} // namespace inputnext::gameinput_detail
