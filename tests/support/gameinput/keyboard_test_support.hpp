#pragma once

#include "input/keyboard_events.hpp"
#include "input/program.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace inputnext::gameinput_test_support {

class recording_keyboard_sink final : public keyboard::input_sink {
public:
    explicit recording_keyboard_sink(std::uint64_t initial_generation) noexcept
        : generation(initial_generation) {}

    [[nodiscard]] std::uint64_t grant() const noexcept override { return generation; }

    void submit(const keyboard::frame& event) noexcept override {
        if (frame_count < frames.size()) {
            frames[frame_count++] = event;
        }
    }

    void reset(const std::uint64_t value) noexcept override {
        if (reset_count < resets.size()) {
            resets[reset_count++] = value;
        }
    }

    std::uint64_t generation;
    std::array<keyboard::frame, 16U> frames{};
    std::size_t frame_count{};
    std::array<std::uint64_t, 4U> resets{};
    std::size_t reset_count{};
};

[[nodiscard]] inline input::program keyboard_face_bottom_program() {
    input::program_builder builder{};
    static_cast<void>(builder.set(input::source::face_bottom,
        input::route{.kind = input::target_kind::keyboard, .key = 0x1eU}));
    return builder.build().value_or(input::program::identity());
}

} // namespace inputnext::gameinput_test_support
