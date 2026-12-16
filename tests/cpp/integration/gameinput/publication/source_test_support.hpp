#pragma once

#include "gameinput/core/publication_source.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"
#include <inputnext/device_identity.hpp>
#include <inputnext/device_registry.hpp>
#include <inputnext/gamepad_state.hpp>
#include <inputnext/source_lifetime.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace inputnext::gameinput_test_support {

[[nodiscard]] inline input::touch_observation
observed_click(const bool pressed, const std::uint64_t timestamp, const bool same_reading) {
    return input::touch_observation{
        .click_status = input::observation_status::observed,
        .click_pressed = pressed,
        .contacts_status = input::observation_status::unsupported,
        .same_reading = same_reading,
        .source_timestamp = timestamp,
    };
}

[[nodiscard]] inline gameinput_detail::reading_parts touch_pad_read(bool clicked,
    std::uint64_t timestamp,
    std::uint64_t qpc,
    bool same_reading = false) {
    return gameinput_detail::reading_parts{
        .pad = gamepad_state{},
        .source_timestamp_us = timestamp,
        .observation_qpc = qpc,
        .touch = observed_click(clicked, timestamp, same_reading),
    };
}

[[nodiscard]] inline gamepad_state make_pad(button_mask buttons, float axis = 0.25F) {
    return gamepad_state{
        .buttons = buttons,
        .left_stick = {.x = axis, .y = -axis},
        .right_stick = {.x = 1.0F - axis, .y = axis - 1.0F},
        .left_trigger = axis,
        .right_trigger = 1.0F - axis,
    };
}

[[nodiscard]] inline gameinput_detail::reading_parts
pad_read(gamepad_state pad, std::uint64_t timestamp = 100U, std::uint64_t qpc = 1000U) {
    return gameinput_detail::reading_parts{
        .pad = pad,
        .guide = std::nullopt,
        .source_timestamp_us = timestamp,
        .observation_qpc = qpc,
    };
}

class publication_fixture final {
public:
    explicit publication_fixture(gameinput_detail::publication_epoch_seed seed = {})
        : publication_fixture(std::make_unique<gameinput_detail::publication_source>(seed)) {}

    publication_fixture(const input::program& mappings,
        gameinput_detail::native_input_profile profile,
        system_input::input_sink* system_input_sink)
        : publication_fixture(std::make_unique<gameinput_detail::publication_source>(
              gameinput_detail::publication_epoch_seed{},
              mappings,
              profile,
              system_input_sink)) {
        if (source != nullptr) {
            source->set_system_input_connection(connection.target.connection.value);
        }
    }

    [[nodiscard]] bool ready() const noexcept {
        return bind_result == gameinput_detail::bind_outcome::bound;
    }

    device_registry registry;
    gameinput_detail::publication_source* source{};
    admitted_connection connection{};
    gameinput_detail::bind_outcome bind_result{gameinput_detail::bind_outcome::closed};

private:
    explicit publication_fixture(std::unique_ptr<gameinput_detail::publication_source> candidate)
        : registry(make_runtime()) {
        auto* const publication = candidate.get();
        std::unique_ptr<source_lifetime> owner{std::move(candidate)};
        const auto admitted = registry.admit(owner);
        if (admitted.has_value()) {
            source = publication;
            connection = admitted.value();
            bind_result = source->bind(connection.producer);
        }
    }

    [[nodiscard]] static runtime_id make_runtime() {
        runtime_id value{};
        value.bytes[0U] = std::byte{0xA5};
        return value;
    }
};

} // namespace inputnext::gameinput_test_support
