#pragma once

#include "input/program.hpp"
#include "input/system_input_events.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace inputnext::gameinput_test_support {

class recording_system_input_sink final : public system_input::input_sink {
public:
    explicit recording_system_input_sink(std::uint64_t initial_generation) noexcept
        : generation(initial_generation) {}

    [[nodiscard]] std::uint64_t grant() const noexcept override { return generation; }

    void submit(const system_input::frame& event) noexcept override {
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
    std::array<system_input::frame, 16U> frames{};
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

[[nodiscard]] inline std::uint64_t system_binding_bit(const input::program& mappings,
    const input::source source) noexcept {
    const auto id = mappings.system_binding_id(source);
    return id.has_value() ? (std::uint64_t{1U} << id.value_or(0U)) : 0U;
}

[[nodiscard]] inline std::uint64_t system_chord_binding_bit(const input::program& mappings,
    const std::size_t chord_index) noexcept {
    const auto chords = mappings.chords();
    if (chord_index >= chords.size()) {
        return 0U;
    }
    const auto binding = chords[chord_index].effect.system_binding_id;
    return binding.has_value() ? (std::uint64_t{1U} << binding.value_or(0U)) : 0U;
}

[[nodiscard]] inline std::uint64_t system_chord_binding_bit_for_members(
    const input::program& mappings,
    const std::uint32_t members) noexcept {
    for (const auto& chord : mappings.chords()) {
        const auto binding = chord.effect.system_binding_id;
        if (chord.members == members) {
            return binding.has_value() ? (std::uint64_t{1U} << binding.value_or(0U)) : 0U;
        }
    }
    return 0U;
}

} // namespace inputnext::gameinput_test_support
