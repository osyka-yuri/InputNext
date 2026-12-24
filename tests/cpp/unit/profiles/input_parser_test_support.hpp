#pragma once

#include "input/program.hpp"
#include "profiles/parser.hpp"

#include <inputnext/gamepad_state.hpp>

#include <algorithm>
#include <string_view>

namespace inputnext::profiles_test_support {

[[nodiscard]] inline gamepad_state project(const profiles::parsed_profile& parsed,
    const button_mask buttons,
    const input::touch_source touch = input::touch_source::none,
    const float left_trigger = 0.0F) {
    input::physical_frame frame;
    frame.pad.buttons = buttons;
    frame.pad.left_trigger = left_trigger;
    frame.touch = touch;
    return input::project(frame, parsed.settings.input, {});
}

[[nodiscard]] inline bool has_diagnostic(const profiles::parsed_profile& parsed,
    const std::string_view text) {
    return std::ranges::any_of(parsed.diagnostics,
        [text](const profiles::diagnostic& item) { return item.message.contains(text); });
}

} // namespace inputnext::profiles_test_support
