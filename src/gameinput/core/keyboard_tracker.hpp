#pragma once

#include "gameinput/reading_parts.hpp"
#include "input/keyboard_events.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"

#include <array>
#include <cstdint>

namespace inputnext::gameinput_detail {

struct keyboard_seed_ticket final {
    std::uint64_t generation{};
    std::uint64_t connection{};
    std::uint64_t cut{};
    std::uint64_t sequence{};
    bool baseline_required{};
};

struct keyboard_generation_seed final {
    std::uint64_t generation{};
    std::uint64_t cut{};
};

// Per-connection live keyboard contribution. Called only under publication_source's lock.
class keyboard_tracker final {
public:
    keyboard_tracker(keyboard::input_sink& sink, input::program mappings) noexcept;

    void set_connection(std::uint64_t connection) noexcept;
    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] bool baseline_established() const noexcept;
    [[nodiscard]] bool begin_generation(keyboard_generation_seed seed) noexcept;
    void revoke_generation() noexcept;
    [[nodiscard]] keyboard_seed_ticket before_seed() const noexcept;
    void seed(keyboard_seed_ticket ticket,
        const reading_parts& parts,
        bool accept_pad,
        bool accept_touch) noexcept;
    void observe(const reading_parts& parts, bool accept_pad, bool accept_touch) noexcept;
    void invalidate_touch() noexcept;
    void close() noexcept;

private:
    [[nodiscard]] bool has_touch_keyboard_routes() const noexcept;
    [[nodiscard]] bool source_is_active(input::source source) const noexcept;
    [[nodiscard]] std::uint32_t active_mask() const noexcept;
    void establish_baseline(std::uint64_t observation_qpc) noexcept;
    void update_activity(std::uint64_t observation_qpc) noexcept;
    void update_touch(const reading_parts& parts, bool accept_pad, bool accept_touch) noexcept;
    void arm_released_sources() noexcept;
    void reset_local() noexcept;
    void emit_activity(std::uint32_t active, std::uint64_t observation_qpc) noexcept;
    void continuity_fault() noexcept;

    keyboard::input_sink& sink_;
    const input::program mappings_;
    std::array<bool, static_cast<std::size_t>(input::source::count)> armed_{};
    input::touch_resolver touch_;
    gamepad_state pad_{};
    std::uint64_t generation_{};
    std::uint64_t blocked_generation_{};
    std::uint64_t connection_{};
    std::uint64_t cut_{};
    std::uint64_t sequence_{};
    std::uint64_t last_pad_timestamp_{};
    std::uint64_t last_touch_timestamp_{};
    std::uint32_t active_{};
    bool pad_known_{};
    bool baseline_established_{};
    bool touch_group_armed_{};
    bool touch_lost_sent_{};
};

} // namespace inputnext::gameinput_detail
