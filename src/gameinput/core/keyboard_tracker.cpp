#include "keyboard_tracker.hpp"

#include "gameinput/reading_parts.hpp"
#include "input/program.hpp"
#include "input/touch_resolver.hpp"
#include <input/keyboard_events.hpp>
#include <inputnext/gamepad_state.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>

namespace inputnext::gameinput_detail {

keyboard_tracker::keyboard_tracker(keyboard::input_sink& sink, input::program mappings) noexcept
    : sink_(sink),
      mappings_(mappings) {
}

void keyboard_tracker::set_connection(const std::uint64_t connection) noexcept {
    connection_ = connection;
}

std::uint64_t keyboard_tracker::generation() const noexcept {
    return generation_;
}

bool keyboard_tracker::baseline_established() const noexcept {
    return baseline_established_ && generation_ != blocked_generation_;
}

bool keyboard_tracker::begin_generation(const keyboard_generation_seed seed) noexcept {
    if (seed.generation == 0U || seed.generation == generation_ ||
        seed.generation == blocked_generation_) {
        return false;
    }
    reset_local();
    generation_ = seed.generation;
    blocked_generation_ = 0U;
    cut_ = seed.cut;
    return true;
}

void keyboard_tracker::revoke_generation() noexcept {
    reset_local();
    generation_ = 0U;
    blocked_generation_ = 0U;
    cut_ = 0U;
}

keyboard_seed_ticket keyboard_tracker::before_seed() const noexcept {
    return keyboard_seed_ticket{
        .generation = generation_,
        .connection = connection_,
        .cut = cut_,
        .sequence = sequence_,
        .baseline_required = !baseline_established_,
    };
}

void keyboard_tracker::seed(const keyboard_seed_ticket ticket,
    const reading_parts& parts,
    const bool accept_pad,
    const bool accept_touch) noexcept {
    if (generation_ == 0U || generation_ == blocked_generation_ ||
        ticket.generation != generation_ || ticket.connection != connection_ ||
        ticket.cut != cut_ || ticket.sequence != sequence_ || !accept_pad ||
        !parts.pad.has_value() || !is_valid_gamepad_state(*parts.pad) ||
        parts.observation_qpc == 0U) {
        return;
    }

    if (baseline_established_) {
        if (parts.source_timestamp_us <= cut_) {
            return;
        }
        if ((pad_known_ && parts.source_timestamp_us < last_pad_timestamp_) ||
            (accept_touch && last_touch_timestamp_ != 0U &&
                parts.source_timestamp_us < last_touch_timestamp_)) {
            continuity_fault();
            return;
        }
        if (sequence_ == std::numeric_limits<std::uint64_t>::max()) {
            continuity_fault();
            return;
        }
        ++sequence_;
        pad_ = *parts.pad;
        pad_known_ = true;
        last_pad_timestamp_ = parts.source_timestamp_us;
        if (has_touch_keyboard_routes()) {
            update_touch(parts, true, accept_touch);
        }
        arm_released_sources();
        update_activity(parts.observation_qpc);
        return;
    }

    if (!ticket.baseline_required) {
        return;
    }
    // A seed must be at least as recent as the latest accepted pad or touch callback.
    if ((last_pad_timestamp_ != 0U && parts.source_timestamp_us < last_pad_timestamp_) ||
        (last_touch_timestamp_ != 0U && parts.source_timestamp_us < last_touch_timestamp_)) {
        return;
    }

    pad_ = *parts.pad;
    pad_known_ = true;
    last_pad_timestamp_ = parts.source_timestamp_us;
    if (has_touch_keyboard_routes()) {
        update_touch(parts, true, accept_touch);
    }
    establish_baseline(parts.observation_qpc);
}

void keyboard_tracker::observe(const reading_parts& parts,
    const bool accept_pad,
    const bool accept_touch) noexcept {
    if (generation_ == 0U || generation_ == blocked_generation_ ||
        parts.source_timestamp_us <= cut_ || (!accept_pad && !accept_touch)) {
        return;
    }
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) {
        continuity_fault();
        return;
    }
    ++sequence_;

    if (accept_pad && pad_known_ && parts.source_timestamp_us < last_pad_timestamp_) {
        continuity_fault();
        return;
    }
    if (accept_touch && last_touch_timestamp_ != 0U &&
        parts.source_timestamp_us < last_touch_timestamp_) {
        continuity_fault();
        return;
    }

    if (accept_pad) {
        if (!parts.pad.has_value() || !is_valid_gamepad_state(*parts.pad)) {
            return;
        }
        pad_ = *parts.pad;
        pad_known_ = true;
        last_pad_timestamp_ = parts.source_timestamp_us;
    }
    if (has_touch_keyboard_routes() && (accept_touch || accept_pad)) {
        update_touch(parts, accept_pad, accept_touch);
    }
    if (!pad_known_) {
        return;
    }
    if (!baseline_established_) {
        if (accept_pad) {
            establish_baseline(parts.observation_qpc);
        }
        return;
    }
    if (accept_pad) {
        arm_released_sources();
    }
    update_activity(parts.observation_qpc);
}

void keyboard_tracker::invalidate_touch() noexcept {
    if (!has_touch_keyboard_routes() || generation_ == 0U || generation_ == blocked_generation_) {
        return;
    }
    static_cast<void>(touch_.invalidate(input::touch_loss_reason::missing_click));
    touch_group_armed_ = false;
    constexpr std::uint32_t touch_mask =
        (std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::touch_left)) |
        (std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::touch_right)) |
        (std::uint32_t{1U} << static_cast<std::uint32_t>(input::source::touch_fallback));
    active_ &= ~touch_mask;
    if (baseline_established_ && !touch_lost_sent_) {
        sink_.submit(keyboard::frame{
            .kind = keyboard::frame_kind::touch_lost,
            .generation = generation_,
            .connection = connection_,
            .observation_qpc = 0U,
            .active = 0U,
        });
        touch_lost_sent_ = true;
    }
}

void keyboard_tracker::close() noexcept {
    if (baseline_established_ && generation_ != 0U && connection_ != 0U) {
        sink_.submit(keyboard::frame{
            .kind = keyboard::frame_kind::retire,
            .generation = generation_,
            .connection = connection_,
            .observation_qpc = 0U,
            .active = 0U,
        });
    }
    revoke_generation();
}

bool keyboard_tracker::has_touch_keyboard_routes() const noexcept {
    return mappings_.mapping(input::source::touch_left).kind == input::target_kind::keyboard ||
           mappings_.mapping(input::source::touch_right).kind == input::target_kind::keyboard ||
           mappings_.mapping(input::source::touch_fallback).kind == input::target_kind::keyboard;
}

bool keyboard_tracker::source_is_active(const input::source source) const noexcept {
    return input::keyboard_source_active(
        input::physical_frame{.pad = pad_, .touch = touch_.snapshot().source},
        source,
        mappings_);
}

std::uint32_t keyboard_tracker::active_mask() const noexcept {
    std::uint32_t result{};
    const auto count = static_cast<std::size_t>(input::source::count);
    for (std::size_t index = 0U; index < count; ++index) {
        const auto source = static_cast<input::source>(index);
        if (index >= static_cast<std::size_t>(input::source::touch_left) &&
            has_touch_keyboard_routes()) {
            if (touch_group_armed_ && source_is_active(source)) {
                result |= std::uint32_t{1U} << static_cast<std::uint32_t>(index);
            }
            continue;
        }
        if (armed_[index] && source_is_active(source)) {
            result |= std::uint32_t{1U} << static_cast<std::uint32_t>(index);
        }
    }
    return result;
}

void keyboard_tracker::establish_baseline(const std::uint64_t observation_qpc) noexcept {
    for (std::size_t index = 0U; index < static_cast<std::size_t>(input::source::touch_left);
        ++index) {
        const auto source = static_cast<input::source>(index);
        if (mappings_.mapping(source).kind == input::target_kind::keyboard) {
            armed_[index] = !source_is_active(source);
        }
    }
    baseline_established_ = true;
    active_ = 0U;
    sink_.submit(keyboard::frame{
        .kind = keyboard::frame_kind::baseline,
        .generation = generation_,
        .connection = connection_,
        .observation_qpc = observation_qpc,
        .active = 0U,
    });
}

void keyboard_tracker::update_activity(const std::uint64_t observation_qpc) noexcept {
    const auto next = active_mask();
    if (next == active_) {
        return;
    }
    active_ = next;
    emit_activity(next, observation_qpc);
}

void keyboard_tracker::update_touch(const reading_parts& parts,
    const bool accept_pad,
    const bool accept_touch) noexcept {
    if (!accept_touch) {
        static_cast<void>(touch_.invalidate(input::touch_loss_reason::missing_click));
        touch_group_armed_ = false;
        return;
    }
    auto observation = parts.touch.value_or(input::touch_observation{});
    if ((!accept_pad || observation.source_timestamp != parts.source_timestamp_us) &&
        observation.click_status == input::observation_status::observed) {
        observation.click_status = input::observation_status::unavailable;
    }
    observation.source_timestamp = parts.source_timestamp_us;
    static_cast<void>(touch_.observe(observation));
    if (observation.click_status == input::observation_status::observed) {
        touch_lost_sent_ = false;
        last_touch_timestamp_ = parts.source_timestamp_us;
        if (accept_pad && !observation.click_pressed) {
            touch_group_armed_ = true;
        }
    } else if (observation.click_status == input::observation_status::unavailable ||
               observation.click_status == input::observation_status::unsupported) {
        touch_group_armed_ = false;
    }
}

void keyboard_tracker::arm_released_sources() noexcept {
    for (std::size_t index = 0U; index < static_cast<std::size_t>(input::source::touch_left);
        ++index) {
        const auto source = static_cast<input::source>(index);
        if (mappings_.mapping(source).kind == input::target_kind::keyboard &&
            !source_is_active(source)) {
            armed_[index] = true;
        }
    }
}

void keyboard_tracker::reset_local() noexcept {
    armed_.fill(false);
    static_cast<void>(touch_.reset());
    pad_ = {};
    cut_ = 0U;
    sequence_ = 0U;
    last_pad_timestamp_ = 0U;
    last_touch_timestamp_ = 0U;
    active_ = 0U;
    pad_known_ = false;
    baseline_established_ = false;
    touch_group_armed_ = false;
    touch_lost_sent_ = false;
}

void keyboard_tracker::emit_activity(const std::uint32_t active,
    const std::uint64_t observation_qpc) noexcept {
    sink_.submit(keyboard::frame{
        .kind = keyboard::frame_kind::activity,
        .generation = generation_,
        .connection = connection_,
        .observation_qpc = observation_qpc,
        .active = active,
    });
}

void keyboard_tracker::continuity_fault() noexcept {
    const auto generation = generation_;
    reset_local();
    blocked_generation_ = generation;
    if (generation != 0U) {
        sink_.reset(generation);
    }
}

} // namespace inputnext::gameinput_detail
