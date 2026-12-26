#pragma once

#include "gameinput/input_profile.hpp"
#include "input/program.hpp"

namespace inputnext::gameinput_detail {

// Optional reading views enabled for this connection after device qualification.
struct reading_capture final {
    bool touch_click{};
    bool pointer_contacts{};
    bool gyro{};
};

[[nodiscard]] inline reading_capture select_reading_capture(const input::program& mappings,
    const native_input_profile& profile) noexcept {
    const bool contacts = mappings.uses_touchpad_contacts() && profile.pointer_capable();
    return {
        .touch_click = profile.touch_enabled() &&
                       (mappings.has_touch_routes() ||
                           (contacts && mappings.needs_gesture_click_observation())),
        .pointer_contacts = contacts,
        .gyro = mappings.gyro().enabled && profile.gyro_capable,
    };
}

} // namespace inputnext::gameinput_detail
