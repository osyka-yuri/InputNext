#pragma once

#include "gameinput/reading_parts.hpp"
#include "input/program.hpp"
#include "input/system_input_events.hpp"
#include "input/touch_resolver.hpp"
#include <inputnext/gamepad_state.hpp>

#include <array>
#include <cstdint>
#include <optional>

namespace inputnext::gameinput_detail {

struct system_input_seed_ticket final {
    std::uint64_t generation{};
    std::uint64_t connection{};
    std::uint64_t cut{};
    std::uint64_t sequence{};
    bool baseline_required{};
};

struct system_input_generation_seed final {
    std::uint64_t generation{};
    std::uint64_t cut{};
};

// Per-connection live system-input contribution. Called only under publication_source's lock.
class discrete_input_tracker final {
public:
    discrete_input_tracker(system_input::input_sink& sink, const input::program& mappings) noexcept;

    void set_connection(std::uint64_t connection) noexcept;
    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] bool baseline_established() const noexcept;
    [[nodiscard]] button_mask gesture_modifiers(std::uint64_t contact_timestamp) const noexcept;
    void invalidate_gesture_modifiers() noexcept;
    [[nodiscard]] bool begin_generation(system_input_generation_seed seed) noexcept;
    void revoke_generation() noexcept;
    [[nodiscard]] system_input_seed_ticket before_seed() const noexcept;
    void seed(system_input_seed_ticket ticket,
        const reading_parts& parts,
        bool accept_pad,
        bool accept_touch,
        const input::chord_state* committed = nullptr) noexcept;
    void observe(const reading_parts& parts,
        bool accept_pad,
        bool accept_touch,
        const input::chord_state& committed) noexcept;
    void invalidate_touch() noexcept;
    void invalidate_touch(const reading_parts& parts) noexcept;
    [[nodiscard]] std::optional<system_input::frame> take_pending_observation() noexcept;
    void close() noexcept;

private:
    [[nodiscard]] bool has_touch_system_routes() const noexcept;
    [[nodiscard]] input::physical_frame physical() const noexcept;
    [[nodiscard]] bool source_is_active(input::source source) const noexcept;
    [[nodiscard]] std::uint64_t active_mask(std::uint32_t suppressed) const noexcept;
    [[nodiscard]] bool advance_sequence() noexcept;
    [[nodiscard]] bool
    begin_observation(const reading_parts& parts, bool accept_pad, bool accept_touch) noexcept;
    void establish_baseline(std::uint64_t observation_qpc) noexcept;
    void update_pad(const gamepad_state& state, std::uint64_t timestamp) noexcept;
    void update_activity(std::uint64_t observation_qpc,
        const input::chord_state& committed) noexcept;
    void update_touch(const reading_parts& parts, bool accept_pad, bool accept_touch) noexcept;
    void arm_released_sources() noexcept;
    void clear_touch_state() noexcept;
    void reset_local() noexcept;
    void emit_observation(std::uint64_t active,
        std::uint64_t wheel_edges,
        std::uint64_t observation_qpc,
        bool replace_held) noexcept;
    void continuity_fault() noexcept;

    system_input::input_sink& sink_;
    const input::program& mappings_;
    const std::uint64_t wheel_only_bindings_;
    const std::uint64_t touch_bindings_;
    std::array<bool, input::physical_source_count> armed_{};
    input::touch_resolver touch_;
    gamepad_state pad_{};
    std::uint64_t generation_{};
    std::uint64_t blocked_generation_{};
    std::uint64_t connection_{};
    std::uint64_t cut_{};
    std::uint64_t sequence_{};
    std::uint64_t last_pad_timestamp_{};
    std::uint64_t last_touch_timestamp_{};
    std::uint64_t armed_chords_{};
    std::uint64_t active_{};
    std::optional<system_input::frame> pending_observation_;
    bool pad_known_{};
    bool gesture_modifiers_valid_{};
    bool baseline_established_{};
    bool touch_group_armed_{};
    bool touch_known_{};
    bool touch_lost_sent_{};
};

} // namespace inputnext::gameinput_detail
