#include "discrete_input_tracker.hpp"

#include "gameinput/reading_parts.hpp"
#include "input/program.hpp"
#include "input/system_bindings.hpp"
#include "input/touch_resolver.hpp"
#include <input/system_input_events.hpp>
#include <inputnext/gamepad_state.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace inputnext::gameinput_detail {
namespace {

[[nodiscard]] std::uint64_t wheel_only_binding_mask(const input::program& mappings) noexcept {
    std::uint64_t mask{};
    const auto bindings = mappings.system_bindings();
    const auto actions = mappings.system_actions();
    for (std::size_t id = 0U; id < bindings.size(); ++id) {
        const auto& binding = bindings[id];
        const auto bit = std::uint64_t{1U} << id;
        bool has_wheel{};
        bool has_held{};
        for (std::size_t index = binding.first;
            index < static_cast<std::size_t>(binding.first) + binding.count;
            ++index) {
            if (actions[index].kind == input::system_action_kind::wheel) {
                has_wheel = true;
            } else {
                has_held = true;
            }
        }
        if (has_wheel && !has_held) {
            mask |= bit;
        }
    }
    return mask;
}

[[nodiscard]] std::uint64_t touch_binding_mask(const input::program& mappings) noexcept {
    std::uint64_t mask{};
    const auto bindings = mappings.system_bindings();
    for (std::size_t id = 0U; id < bindings.size(); ++id) {
        if (bindings[id].touch_dependent) {
            mask |= std::uint64_t{1U} << id;
        }
    }
    return mask;
}

} // namespace

discrete_input_tracker::discrete_input_tracker(system_input::input_sink& sink,
    const input::program& mappings) noexcept
    : sink_(sink),
      mappings_(mappings),
      wheel_only_bindings_(wheel_only_binding_mask(mappings_)),
      touch_bindings_(touch_binding_mask(mappings_)) {
}

void discrete_input_tracker::set_connection(const std::uint64_t connection) noexcept {
    connection_ = connection;
}

std::uint64_t discrete_input_tracker::generation() const noexcept {
    return generation_;
}

bool discrete_input_tracker::baseline_established() const noexcept {
    return baseline_established_ && generation_ != blocked_generation_;
}

button_mask discrete_input_tracker::gesture_modifiers(
    const std::uint64_t contact_timestamp) const noexcept {
    // Use the accepted pad for this generation, including private baseline seeds.
    // Later touch-only readings inherit the level until a release or loss of coverage.
    return gesture_modifiers_valid_ && last_pad_timestamp_ <= contact_timestamp ? pad_.buttons : 0U;
}

void discrete_input_tracker::invalidate_gesture_modifiers() noexcept {
    gesture_modifiers_valid_ = false;
}

void discrete_input_tracker::update_pad(const gamepad_state& state,
    const std::uint64_t timestamp) noexcept {
    pad_ = state;
    pad_known_ = true;
    last_pad_timestamp_ = timestamp;
    gesture_modifiers_valid_ = true;
}

bool discrete_input_tracker::begin_generation(const system_input_generation_seed seed) noexcept {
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

void discrete_input_tracker::revoke_generation() noexcept {
    reset_local();
    generation_ = 0U;
    blocked_generation_ = 0U;
    cut_ = 0U;
}

system_input_seed_ticket discrete_input_tracker::before_seed() const noexcept {
    return system_input_seed_ticket{
        .generation = generation_,
        .connection = connection_,
        .cut = cut_,
        .sequence = sequence_,
        .baseline_required = !baseline_established_,
    };
}

void discrete_input_tracker::seed(const system_input_seed_ticket ticket,
    const reading_parts& parts,
    const bool accept_pad,
    const bool accept_touch,
    const input::chord_state* const committed) noexcept {
    if (generation_ == 0U || generation_ == blocked_generation_ ||
        ticket.generation != generation_ || ticket.connection != connection_ ||
        ticket.cut != cut_ || ticket.sequence != sequence_ || !accept_pad ||
        !parts.pad.has_value() || !is_valid_gamepad_state(*parts.pad) ||
        parts.observation_qpc == 0U) {
        return;
    }

    if (baseline_established_) {
        // A private delivery seed can establish a baseline. Advancing a live contribution
        // requires a successfully published observation and its resolved rules.
        if (committed == nullptr || parts.source_timestamp_us <= cut_) {
            return;
        }
        if ((pad_known_ && parts.source_timestamp_us < last_pad_timestamp_) ||
            (accept_touch && last_touch_timestamp_ != 0U &&
                parts.source_timestamp_us < last_touch_timestamp_)) {
            continuity_fault();
            return;
        }
        if (!advance_sequence()) {
            return;
        }
        update_pad(*parts.pad, parts.source_timestamp_us);
        if (has_touch_system_routes()) {
            update_touch(parts, true, accept_touch);
        }
        arm_released_sources();
        update_activity(parts.observation_qpc, *committed);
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

    update_pad(*parts.pad, parts.source_timestamp_us);
    if (has_touch_system_routes()) {
        update_touch(parts, true, accept_touch);
    }
    establish_baseline(parts.observation_qpc);
}

void discrete_input_tracker::observe(const reading_parts& parts,
    const bool accept_pad,
    const bool accept_touch,
    const input::chord_state& committed) noexcept {
    if (!begin_observation(parts, accept_pad, accept_touch)) {
        return;
    }

    if (accept_pad) {
        if (!parts.pad.has_value() || !is_valid_gamepad_state(*parts.pad)) {
            return;
        }
        update_pad(*parts.pad, parts.source_timestamp_us);
    }
    if (has_touch_system_routes() && (accept_touch || accept_pad)) {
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
    update_activity(parts.observation_qpc, committed);
}

void discrete_input_tracker::invalidate_touch() noexcept {
    // Coverage can resume before an in-flight seed returns. Invalidate its ticket at loss.
    if (generation_ == 0U || generation_ == blocked_generation_ || !advance_sequence()) {
        return;
    }
    clear_touch_state();
}

void discrete_input_tracker::invalidate_touch(const reading_parts& parts) noexcept {
    if (!begin_observation(parts, false, true)) {
        return;
    }
    last_touch_timestamp_ = parts.source_timestamp_us;
    clear_touch_state();
}

std::optional<system_input::frame> discrete_input_tracker::take_pending_observation() noexcept {
    return std::exchange(pending_observation_, std::nullopt);
}

bool discrete_input_tracker::advance_sequence() noexcept {
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) {
        continuity_fault();
        return false;
    }
    ++sequence_;
    return true;
}

bool discrete_input_tracker::begin_observation(const reading_parts& parts,
    const bool accept_pad,
    const bool accept_touch) noexcept {
    if (generation_ == 0U || generation_ == blocked_generation_ ||
        parts.source_timestamp_us <= cut_ || (!accept_pad && !accept_touch) ||
        !advance_sequence()) {
        return false;
    }

    if ((accept_pad && pad_known_ && parts.source_timestamp_us < last_pad_timestamp_) ||
        (accept_touch && last_touch_timestamp_ != 0U &&
            parts.source_timestamp_us < last_touch_timestamp_)) {
        continuity_fault();
        return false;
    }
    return true;
}

void discrete_input_tracker::clear_touch_state() noexcept {
    if (touch_bindings_ == 0U) {
        return;
    }
    static_cast<void>(touch_.invalidate(input::touch_loss_reason::missing_click));
    touch_group_armed_ = false;
    touch_known_ = false;
    active_ &= ~touch_bindings_;
    if (baseline_established_ && !touch_lost_sent_) {
        pending_observation_ = system_input::frame{
            .kind = system_input::frame_kind::observation,
            .generation = generation_,
            .connection = connection_,
            .observation_qpc = 0U,
            .held = system_input::held_update::drop_touch,
        };
        touch_lost_sent_ = true;
    }
}

void discrete_input_tracker::close() noexcept {
    if (baseline_established_ && generation_ != 0U && connection_ != 0U) {
        sink_.submit(system_input::frame{
            .kind = system_input::frame_kind::retire,
            .generation = generation_,
            .connection = connection_,
            .observation_qpc = 0U,
        });
    }
    revoke_generation();
}

bool discrete_input_tracker::has_touch_system_routes() const noexcept {
    return touch_bindings_ != 0U;
}

input::physical_frame discrete_input_tracker::physical() const noexcept {
    return {.pad = pad_, .touch = touch_.snapshot().source, .touch_known = touch_known_};
}

bool discrete_input_tracker::source_is_active(const input::source source) const noexcept {
    return input::system_source_active(physical(), source, mappings_);
}

std::uint64_t discrete_input_tracker::active_mask(const std::uint32_t suppressed) const noexcept {
    std::uint64_t result{};
    for (std::size_t index = 0U; index < armed_.size(); ++index) {
        const auto source = static_cast<input::source>(index);
        const auto binding = mappings_.system_binding_id(source);
        if (!binding.has_value() ||
            (index < static_cast<std::size_t>(input::source::touch_left) && !armed_[index]) ||
            (index >= static_cast<std::size_t>(input::source::touch_left) && !touch_group_armed_) ||
            (suppressed & (std::uint32_t{1U} << static_cast<std::uint32_t>(index))) != 0U ||
            !source_is_active(source)) {
            continue;
        }
        result |= std::uint64_t{1U} << *binding;
    }
    return result;
}

void discrete_input_tracker::establish_baseline(const std::uint64_t observation_qpc) noexcept {
    for (std::size_t index = 0U; index < static_cast<std::size_t>(input::source::touch_left);
        ++index) {
        const auto source = static_cast<input::source>(index);
        if (mappings_.has_system_binding(source)) {
            armed_[index] = !source_is_active(source);
        }
    }
    armed_chords_ = input::chord_system_released(physical(), mappings_);
    baseline_established_ = true;
    active_ = 0U;
    sink_.submit(system_input::frame{
        .kind = system_input::frame_kind::baseline,
        .generation = generation_,
        .connection = connection_,
        .observation_qpc = observation_qpc,
    });
}

void discrete_input_tracker::update_activity(const std::uint64_t observation_qpc,
    const input::chord_state& committed) noexcept {
    const auto next_singletons = active_mask(committed.suppressed);
    armed_chords_ |= committed.system_released;
    const auto eligible_chords =
        touch_group_armed_ ? armed_chords_ : armed_chords_ & ~touch_bindings_;
    const auto next_chords = committed.system_active & eligible_chords;
    const auto next = next_singletons | next_chords;
    const auto previous_held = active_ & ~wheel_only_bindings_;
    const auto next_held = next & ~wheel_only_bindings_;
    const auto changed = active_ ^ next;
    const auto wheel_edges = changed & next & wheel_only_bindings_;
    if (previous_held == next_held && wheel_edges == 0U) {
        active_ = next;
        return;
    }
    const bool replace_held = previous_held != next_held;
    active_ = next;
    emit_observation(next_held, wheel_edges, observation_qpc, replace_held);
}

void discrete_input_tracker::update_touch(const reading_parts& parts,
    const bool accept_pad,
    const bool accept_touch) noexcept {
    if (!accept_touch ||
        (mappings_.has_touch_chords() && (!accept_pad || !has_coherent_click(parts)))) {
        static_cast<void>(touch_.invalidate(input::touch_loss_reason::missing_click));
        touch_group_armed_ = false;
        touch_known_ = false;
        return;
    }
    auto observation = parts.touch.value_or(input::touch_observation{});
    if ((!accept_pad || observation.source_timestamp != parts.source_timestamp_us) &&
        observation.click_status == input::observation_status::observed) {
        observation.click_status = input::observation_status::unavailable;
    }
    observation.source_timestamp = parts.source_timestamp_us;
    const auto resolved = touch_.observe(observation);
    touch_known_ = observation.click_status == input::observation_status::observed &&
                   observation.same_reading && !resolved.awaiting_release &&
                   !resolved.epoch_exhausted;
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

void discrete_input_tracker::arm_released_sources() noexcept {
    for (std::size_t index = 0U; index < static_cast<std::size_t>(input::source::touch_left);
        ++index) {
        const auto source = static_cast<input::source>(index);
        if (mappings_.has_system_binding(source) && !source_is_active(source)) {
            armed_[index] = true;
        }
    }
}

void discrete_input_tracker::reset_local() noexcept {
    armed_.fill(false);
    static_cast<void>(touch_.reset());
    pad_ = {};
    cut_ = 0U;
    sequence_ = 0U;
    last_pad_timestamp_ = 0U;
    last_touch_timestamp_ = 0U;
    armed_chords_ = 0U;
    active_ = 0U;
    pending_observation_.reset();
    pad_known_ = false;
    gesture_modifiers_valid_ = false;
    baseline_established_ = false;
    touch_group_armed_ = false;
    touch_known_ = false;
    touch_lost_sent_ = false;
}

void discrete_input_tracker::emit_observation(const std::uint64_t active,
    const std::uint64_t wheel_edges,
    const std::uint64_t observation_qpc,
    const bool replace_held) noexcept {
    if (pending_observation_.has_value() &&
        pending_observation_->held == system_input::held_update::drop_touch) {
        // DropTouch is mandatory state; it cannot be folded into a wheel observation.
        sink_.submit(*pending_observation_);
        pending_observation_.reset();
    }
    pending_observation_ = system_input::frame{
        .kind = system_input::frame_kind::observation,
        .generation = generation_,
        .connection = connection_,
        .observation_qpc = observation_qpc,
        .active = replace_held ? active : 0U,
        .wheel_edges = wheel_edges,
        .held = replace_held ? system_input::held_update::replace
                             : system_input::held_update::unchanged,
    };
}

void discrete_input_tracker::continuity_fault() noexcept {
    const auto generation = generation_;
    reset_local();
    blocked_generation_ = generation;
    if (generation != 0U) {
        sink_.reset(generation);
    }
}

} // namespace inputnext::gameinput_detail
