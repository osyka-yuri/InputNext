#include "bridge_configuration.hpp"

#include "input/program.hpp"
#include "input/system_input_events.hpp"
#include "wire.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace inputnext::system_input::detail {

std::optional<bridge_configuration> bridge_configuration::from_program(
    const input::program& mappings) noexcept {
    bridge_configuration config;
    auto& catalogue = config.catalogue_;
    const auto bindings = mappings.system_bindings();
    const auto actions = mappings.system_actions();
    if (bindings.size() > catalogue.bindings.size() || actions.size() > catalogue.actions.size()) {
        return std::nullopt;
    }
    catalogue.binding_count = static_cast<std::uint8_t>(bindings.size());
    catalogue.action_count = static_cast<std::uint8_t>(actions.size());
    catalogue.pointer_enabled = mappings.touchpad_cursor_enabled() || mappings.gyro().enabled;
    catalogue.scroll_enabled = mappings.touchpad_scroll_enabled();
    catalogue.drag_enabled = mappings.tap_drag_enabled();
    std::ranges::copy(bindings, catalogue.bindings.begin());
    std::ranges::copy(actions, catalogue.actions.begin());
    const auto masks = wire::inspect(catalogue);
    if (!masks.has_value() || (bindings.empty() && !masks->contacts)) {
        return std::nullopt;
    }
    config.masks_ = *masks;
    return config;
}

wire::handshake bridge_configuration::hello(
    const std::array<std::uint8_t, 16U>& nonce) const noexcept {
    return {.type = wire::kind::hello, .nonce = nonce, .configuration = catalogue_};
}

bool bridge_configuration::allows(const frame& event) const noexcept {
    switch (event.kind) {
    case frame_kind::observation: {
        if ((event.active & ~masks_.held) != 0U || (event.wheel_edges & ~masks_.wheel_only) != 0U) {
            return false;
        }
        if (!has_gesture(event)) {
            return true;
        }
        const auto bindings = std::span{catalogue_.bindings}.first(catalogue_.binding_count);
        return std::ranges::find(bindings.rbegin(),
                   bindings.rend(),
                   event.gesture,
                   &wire::system_binding::kind) != bindings.rend();
    }
    case frame_kind::pointer_ready:
    case frame_kind::pointer_lost:
        return masks_.contacts;
    case frame_kind::move:
        return catalogue_.pointer_enabled;
    case frame_kind::scroll:
        return catalogue_.scroll_enabled;
    case frame_kind::drag:
        return catalogue_.drag_enabled;
    case frame_kind::baseline:
    case frame_kind::retire:
        return true;
    }
    return false;
}

} // namespace inputnext::system_input::detail
