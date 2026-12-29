#include "state.hpp"

#include "gameinput/core/discrete_input_tracker.hpp"
#include "gameinput/core/publication_source.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/native/port.hpp"
#include <inputnext/gameinput_runtime.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

namespace inputnext {

bool gameinput_runtime::gyro_aim_active() const {
    const auto& runtime = *implementation_;
    std::scoped_lock lock{runtime.table_gate};
    if (runtime.state != implementation::phase::running || !runtime.pointer_owner ||
        runtime.system_input_sink == nullptr) {
        return false;
    }
    const auto selected = *runtime.pointer_owner;
    const auto& owner = runtime.owners[selected.slot_index];
    const auto grant = runtime.system_input_sink->grant();
    return grant != 0U && grant == runtime.pointer_owner_generation &&
           owner.generation == selected.generation &&
           owner.state == implementation::owner_phase::active && !owner.retire_requested &&
           owner.source != nullptr && owner.source->gyro_aim_active(grant);
}

void gameinput_runtime::implementation::service_system_input_sources(maintenance_time now) {
    if (system_input_sink == nullptr || !input_program.needs_system_input()) {
        return;
    }

    const auto generation = system_input_sink->grant();
    if (generation == 0U) {
        revoke_system_input_sources();
        return;
    }

    if (input_program.uses_pointer_input()) {
        std::scoped_lock lock{table_gate};
        if (pointer_owner_generation != generation) {
            pointer_owner.reset();
            pointer_owner_generation = generation;
        }
    }

    if (!begin_system_input_generation(generation, now)) {
        return;
    }
    service_system_input_baselines(now);
    service_pointer_source(generation);
}

void gameinput_runtime::implementation::revoke_system_input_sources() {
    std::scoped_lock lock{table_gate};
    for (auto& owner : owners) {
        if (owner.source == nullptr) {
            continue;
        }
        if (owner.source->system_input_generation() != 0U) {
            owner.source->revoke_system_input_generation();
            owner.system_input_baseline_pending = false;
            owner.system_input_baseline_retry_at.reset();
        }
    }
    pointer_owner.reset();
    pointer_owner_generation = 0U;
}

std::optional<gameinput_runtime::implementation::owner_identity>
gameinput_runtime::implementation::select_pointer_owner_locked() {
    if (pointer_owner.has_value()) {
        const auto& current = owners[pointer_owner->slot_index];
        if (current.generation == pointer_owner->generation && current.source != nullptr &&
            !current.source->status().closed) {
            return pointer_owner;
        }
        pointer_owner.reset();
    }

    auto candidate = owners.end();
    for (auto current = owners.begin(); current != owners.end(); ++current) {
        if (current->state != owner_phase::active || current->retire_requested ||
            current->source == nullptr || !current->source->has_pointer_tracker() ||
            !current->target.valid() || !current->reading_token.valid() ||
            current->reading_registration_inflight || current->registration_failed) {
            continue;
        }
        // An enabled gyro profile prefers a qualified controller when choosing a new owner.
        // The current grant keeps its selected controller while that source stays open.
        if (candidate == owners.end() ||
            std::pair{!current->reading_context.capture.gyro, current->target.connection.value} <
                std::pair{!candidate->reading_context.capture.gyro,
                    candidate->target.connection.value}) {
            candidate = current;
        }
    }
    if (candidate != owners.end()) {
        pointer_owner = owner_identity{
            .slot_index = static_cast<std::size_t>(candidate - owners.begin()),
            .generation = candidate->generation,
        };
    }
    return pointer_owner;
}

void gameinput_runtime::implementation::service_pointer_source(const std::uint64_t generation) {
    if (system_input_sink == nullptr || !input_program.uses_pointer_input() || generation == 0U) {
        return;
    }

    owner_identity selected{};
    {
        std::scoped_lock lock{table_gate};
        const auto choice = select_pointer_owner_locked();
        if (!choice.has_value()) {
            return;
        }
        selected = *choice;
        const auto& owner = owners[selected.slot_index];
        if (owner.state != owner_phase::active || owner.retire_requested ||
            !owner.source->needs_pointer_clock(generation)) {
            return;
        }
    }

    const auto clock = native->sample_history_clock();
    if (!clock.has_value() || clock->timestamp_us == 0U ||
        system_input_sink->grant() != generation) {
        return;
    }

    std::scoped_lock lock{table_gate};
    const auto& owner = owners[selected.slot_index];
    if (owner.generation != selected.generation || owner.state != owner_phase::active ||
        owner.retire_requested || owner.source == nullptr || !owner.reading_token.valid() ||
        owner.reading_registration_inflight || owner.registration_failed ||
        system_input_sink->grant() != generation) {
        return;
    }
    static_cast<void>(owner.source->service_pointer_clock(
        {.generation = generation, .timestamp_us = clock->timestamp_us}));
}

bool gameinput_runtime::implementation::begin_system_input_generation(
    const std::uint64_t generation,
    const maintenance_time now) {
    bool needs_generation{};
    {
        std::scoped_lock lock{table_gate};
        needs_generation = std::ranges::any_of(owners, [generation](const owner_slot& owner) {
            return owner.state == owner_phase::active && !owner.retire_requested &&
                   owner.source != nullptr && owner.source->has_discrete_input_tracker() &&
                   owner.source->system_input_generation() != generation;
        });
    }

    if (!needs_generation) {
        return system_input_sink->grant() == generation;
    }

    // Sample the GameInput clock without holding the owner table or source lock. The service
    // gate keeps the native API resident, and callbacks serialize at table_gate.
    const auto cut = native->sample_history_clock();
    if (!cut.has_value() || cut->timestamp_us == 0U || system_input_sink->grant() != generation) {
        return false;
    }
    std::scoped_lock lock{table_gate};
    for (auto& owner : owners) {
        if (owner.state != owner_phase::active || owner.retire_requested ||
            owner.source == nullptr || !owner.source->has_discrete_input_tracker() ||
            owner.source->system_input_generation() == generation) {
            continue;
        }
        if (owner.source->begin_system_input_generation(
                gameinput_detail::system_input_generation_seed{
                    .generation = generation,
                    .cut = cut->timestamp_us,
                })) {
            owner.system_input_baseline_pending = true;
            owner.system_input_baseline_retry_at = now;
        }
    }
    return true;
}

void gameinput_runtime::implementation::service_system_input_baselines(const maintenance_time now) {
    if (system_input_sink == nullptr || system_input_sink->grant() == 0U) {
        return;
    }

    for (std::size_t index = 0U; index < owners.size(); ++index) {
        service_system_input_baseline(index, now);
    }
}

void gameinput_runtime::implementation::service_system_input_baseline(const std::size_t index,
    const maintenance_time now) {
    const auto generation = system_input_sink == nullptr ? 0U : system_input_sink->grant();
    if (generation == 0U) {
        return;
    }
    gameinput_detail::native_device_handle device{};
    gameinput_detail::publication_source* source{};
    gameinput_detail::native_input_profile profile{};
    gameinput_detail::system_input_seed_ticket system_input_seed{};
    std::uint64_t owner_generation{};
    {
        std::scoped_lock lock{table_gate};
        auto& owner = owners[index];
        if (owner.state != owner_phase::active || owner.retire_requested ||
            owner.source == nullptr || !owner.source->has_discrete_input_tracker() ||
            !owner.system_input_baseline_pending ||
            (owner.system_input_baseline_retry_at.has_value() &&
                *owner.system_input_baseline_retry_at > now)) {
            return;
        }
        source = owner.source;
        if (source->system_input_generation() != generation) {
            owner.system_input_baseline_pending = false;
            owner.system_input_baseline_retry_at.reset();
            return;
        }
        device = owner.device;
        profile = owner.reading_context.input_profile;
        if (!input_program.has_touch_routes()) {
            profile = {};
        }
        system_input_seed = source->before_system_input_seed();
        owner_generation = owner.generation;
    }

    auto current = native->current(device, gameinput_detail::native_reading_lane::gamepad, profile);
    bool disconnected{};
    if (!current.has_value()) {
        disconnected = runtime_detail::is_device_disconnected(current.error());
    }
    const bool grant_current = system_input_sink->grant() == generation;

    {
        std::scoped_lock lock{table_gate};
        auto& owner = owners[index];
        if (owner.generation != owner_generation || owner.state != owner_phase::active ||
            owner.retire_requested || owner.source != source) {
            return;
        }
        if (current.has_value() && grant_current) {
            source->seed_system_input(system_input_seed, *current);
        }
        if (source->system_input_baseline_established()) {
            owner.system_input_baseline_pending = false;
            owner.system_input_baseline_retry_at.reset();
        } else {
            owner.system_input_baseline_retry_at = now + runtime_detail::maintenance_period;
        }
    }
    if (disconnected) {
        mark_retiring(index, owner_generation);
    }
}

} // namespace inputnext
