#include "state.hpp"

#include "gameinput/core/keyboard_tracker.hpp"
#include "gameinput/core/publication_source.hpp"
#include "gameinput/history/history_capture.hpp"
#include "gameinput/input_profile.hpp"
#include "gameinput/native/native_gameinput.hpp"
#include "gameinput/reading_parts.hpp"
#include <inputnext/gameinput_runtime.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <Windows.h>

namespace inputnext {
namespace {

using input_diagnostic_report =
    std::pair<gameinput_detail::input_diagnostics, runtime_detail::input_report_state>;

[[nodiscard]] runtime_detail::input_report_state make_input_report_state(
    const gameinput_detail::input_diagnostics& diagnostics) noexcept {
    const auto& profile = diagnostics.profile;
    auto touch_mode = gameinput_detail::input_touch_mode::disabled;
    if (profile.touch_enabled()) {
        touch_mode = profile.coordinates != gameinput_detail::touch_coordinate_source::none
                         ? gameinput_detail::input_touch_mode::split
                         : gameinput_detail::input_touch_mode::click_fallback;
    }
    return runtime_detail::input_report_state{
        .configured_path = diagnostics.configured_path,
        .last_selected_history = diagnostics.last_selected_history,
        .reason = diagnostics.last_reason,
        .runtime_version = profile.runtime_version,
        .transport = profile.transport,
        .touch_mode = touch_mode,
    };
}

[[nodiscard]] std::string runtime_version_text(const std::array<std::uint16_t, 4U>& version) {
    const auto known =
        std::ranges::any_of(version, [](const std::uint16_t part) { return part != 0U; });
    if (!known) {
        return "unknown";
    }
    return std::to_string(version[0U]) + "." + std::to_string(version[1U]) + "." +
           std::to_string(version[2U]) + "." + std::to_string(version[3U]);
}

[[nodiscard]] std::string input_diagnostic_message(std::size_t index,
    std::uint64_t generation,
    const input_diagnostic_report& report) {
    const auto& diagnostics = report.first;
    const auto& state = report.second;
    const auto selected_path =
        state.last_selected_history.has_value()
            ? gameinput_detail::input_history_path_name(*state.last_selected_history)
            : std::string_view{"not-selected"};
    std::string message =
        "InputNext input connection " + std::to_string(index) + "/" + std::to_string(generation) +
        " runtime=" + runtime_version_text(state.runtime_version) +
        " transport=" + std::string{gameinput_detail::input_transport_name(state.transport)} +
        " touch=" + std::string{gameinput_detail::input_touch_mode_name(state.touch_mode)} +
        " configured-history=" +
        std::string{gameinput_detail::input_history_path_name(state.configured_path)} +
        " last-selected-history=" + std::string{selected_path} +
        " reason=" + std::string{gameinput_detail::input_fallback_reason_name(state.reason)} +
        " reason-counts=";

    bool has_counts = false;
    for (std::size_t reason_index = 1U; reason_index < diagnostics.counts.size(); ++reason_index) {
        const auto count = diagnostics.counts[reason_index];
        if (count == 0U) {
            continue;
        }
        if (has_counts) {
            message += ',';
        }
        const auto reason = static_cast<gameinput_detail::input_fallback_reason>(reason_index);
        message += gameinput_detail::input_fallback_reason_name(reason);
        message += ':';
        message += std::to_string(count);
        has_counts = true;
    }
    if (!has_counts) {
        message += "none";
    }
    message += '\n';
    return message;
}

} // namespace

void gameinput_runtime::implementation::reading_event(void* context,
    const gameinput_detail::reading_parts& parts) noexcept {
    auto const* owner = static_cast<reading_owner*>(context);
    if (owner != nullptr && owner->runtime != nullptr) {
        owner->runtime->on_reading_event(
            owner_identity{.slot_index = owner->slot_index, .generation = owner->generation},
            parts);
    }
}

bool gameinput_runtime::implementation::polling_required_locked(const owner_slot& owner) {
    if (owner.state != owner_phase::active || owner.retire_requested ||
        owner.reading_registration_inflight || owner.source == nullptr) {
        return false;
    }
    const auto status = owner.source->status();
    return !owner.reading_token.valid() || owner.registration_failed || !status.pad_known;
}

void gameinput_runtime::implementation::on_reading_event(owner_identity identity,
    const gameinput_detail::reading_parts& parts) noexcept {
    std::scoped_lock lock{table_gate};
    if (identity.slot_index >= owners.size()) {
        return;
    }
    auto& owner = owners[identity.slot_index];
    if (owner.state != owner_phase::active || owner.generation != identity.generation ||
        owner.retire_requested || owner.source == nullptr) {
        return;
    }
    if (owner.source->on_callback(parts) == gameinput_detail::publication_outcome::closed) {
        owner.retire_requested = true;
        return;
    }
    if (!polling_required_locked(owner)) {
        owner.poll_at.reset();
    }
}

void gameinput_runtime::implementation::service_reading_drains(maintenance_time now) {
    for (auto& owner : owners) {
        gameinput_detail::native_callback_token token{};
        std::uint64_t generation{};
        {
            std::scoped_lock lock{table_gate};
            if (!owner.reading_token.valid() || owner.reading_registration_inflight ||
                (owner.reading_drain_retry_at.has_value() && *owner.reading_drain_retry_at > now)) {
                continue;
            }
            if (owner.state != owner_phase::retiring && !owner.retire_requested &&
                !owner.registration_failed) {
                continue;
            }
            owner.reading_registration_inflight = true;
            token = owner.reading_token;
            generation = owner.generation;
        }

        const bool drained = native->unregister_callback(token);
        {
            std::scoped_lock lock{table_gate};
            if (owner.generation != generation) {
                continue;
            }
            owner.reading_registration_inflight = false;
            if (drained) {
                owner.reading_token = {};
                owner.reading_drain_retry_at.reset();
                if (owner.state != owner_phase::retiring && !owner.retire_requested) {
                    owner.registration_failed = true;
                    owner.registration_retry_at = now + runtime_detail::retry_period;
                }
            } else {
                owner.reading_drain_retry_at = now + runtime_detail::retry_period;
            }
        }
    }
}

void gameinput_runtime::implementation::service_readings(maintenance_time now) {
    for (std::size_t index = 0; index < owners.size(); ++index) {
        std::uint64_t generation{};
        bool attempt_registration{};
        std::optional<input_diagnostic_report> report;
        {
            std::scoped_lock lock{table_gate};
            auto& owner = owners[index];
            if (owner.state != owner_phase::active || owner.retire_requested ||
                owner.source == nullptr || owner.reading_registration_inflight) {
                continue;
            }
            generation = owner.generation;
            attempt_registration =
                !owner.reading_token.valid() &&
                (!owner.registration_retry_at.has_value() || *owner.registration_retry_at <= now) &&
                (!owner.reading_drain_retry_at.has_value());
            if (input_program.has_touch_routes()) {
                const auto diagnostics = owner.source->history().diagnostics();
                const auto report_state = make_input_report_state(diagnostics);
                if (owner.reported_input_state != report_state) {
                    owner.reported_input_state = report_state;
                    report.emplace(diagnostics, report_state);
                }
            }
        }

        if (report.has_value()) {
            const auto message = input_diagnostic_message(index, generation, *report);
            OutputDebugStringA(message.c_str());
        }
        if (attempt_registration) {
            try_register_readings(index, generation, now);
        }
        bool poll{};
        {
            std::scoped_lock lock{table_gate};
            auto& owner = owners[index];
            if (owner.generation == generation) {
                if (polling_required_locked(owner)) {
                    poll = !owner.poll_at.has_value() || *owner.poll_at <= now;
                } else {
                    owner.poll_at.reset();
                }
            }
        }
        if (poll) {
            poll_current(index, generation, now);
        }
    }
}

void gameinput_runtime::implementation::service_keyboard_sources(maintenance_time now) {
    if (keyboard_sink == nullptr || !input_program.has_keyboard_routes()) {
        return;
    }

    const auto generation = keyboard_sink->grant();
    if (generation == 0U) {
        revoke_keyboard_sources();
        return;
    }

    if (!begin_keyboard_generation(generation, now)) {
        return;
    }
    service_keyboard_baselines(now);
}

void gameinput_runtime::implementation::revoke_keyboard_sources() {
    std::scoped_lock lock{table_gate};
    for (auto& owner : owners) {
        if (owner.state == owner_phase::active && owner.source != nullptr &&
            owner.source->keyboard_generation() != 0U) {
            owner.source->revoke_keyboard_generation();
            owner.keyboard_baseline_pending = false;
            owner.keyboard_baseline_retry_at.reset();
        }
    }
}

bool gameinput_runtime::implementation::begin_keyboard_generation(const std::uint64_t generation,
    const maintenance_time now) {
    bool needs_generation{};
    {
        std::scoped_lock lock{table_gate};
        needs_generation = std::ranges::any_of(owners, [generation](const owner_slot& owner) {
            return owner.state == owner_phase::active && !owner.retire_requested &&
                   owner.source != nullptr && owner.source->has_keyboard_tracker() &&
                   owner.source->keyboard_generation() != generation;
        });
    }

    if (!needs_generation) {
        return keyboard_sink->grant() == generation;
    }

    // Sample the GameInput clock without holding the owner table or source lock. The service
    // gate keeps the native API resident, and callbacks serialize at table_gate.
    const auto cut = native->sample_history_clock();
    if (!cut.has_value() || cut->timestamp_us == 0U || keyboard_sink->grant() != generation) {
        return false;
    }
    std::scoped_lock lock{table_gate};
    for (auto& owner : owners) {
        if (owner.state != owner_phase::active || owner.retire_requested ||
            owner.source == nullptr || !owner.source->has_keyboard_tracker() ||
            owner.source->keyboard_generation() == generation) {
            continue;
        }
        if (owner.source->begin_keyboard_generation(gameinput_detail::keyboard_generation_seed{
                .generation = generation,
                .cut = cut->timestamp_us,
            })) {
            owner.keyboard_baseline_pending = true;
            owner.keyboard_baseline_retry_at = now;
        }
    }
    return true;
}

void gameinput_runtime::implementation::service_keyboard_baselines(const maintenance_time now) {
    if (keyboard_sink == nullptr || keyboard_sink->grant() == 0U) {
        return;
    }

    for (std::size_t index = 0U; index < owners.size(); ++index) {
        service_keyboard_baseline(index, now);
    }
}

void gameinput_runtime::implementation::service_keyboard_baseline(const std::size_t index,
    const maintenance_time now) {
    const auto generation = keyboard_sink == nullptr ? 0U : keyboard_sink->grant();
    if (generation == 0U) {
        return;
    }
    gameinput_detail::native_device_handle device{};
    gameinput_detail::publication_source* source{};
    gameinput_detail::native_input_profile profile{};
    gameinput_detail::keyboard_seed_ticket keyboard_seed{};
    std::uint64_t owner_generation{};
    {
        std::scoped_lock lock{table_gate};
        auto& owner = owners[index];
        if (owner.state != owner_phase::active || owner.retire_requested ||
            owner.source == nullptr || !owner.source->has_keyboard_tracker() ||
            !owner.keyboard_baseline_pending ||
            (owner.keyboard_baseline_retry_at.has_value() &&
                *owner.keyboard_baseline_retry_at > now)) {
            return;
        }
        source = owner.source;
        if (source->keyboard_generation() != generation) {
            owner.keyboard_baseline_pending = false;
            owner.keyboard_baseline_retry_at.reset();
            return;
        }
        device = owner.device;
        profile = owner.reading_context.input_profile;
        keyboard_seed = source->before_keyboard_seed();
        owner_generation = owner.generation;
    }

    auto current = native->current(device, gameinput_detail::native_reading_lane::gamepad, profile);
    bool disconnected{};
    if (!current.has_value()) {
        disconnected = runtime_detail::is_device_disconnected(current.error());
    }
    const bool grant_current = keyboard_sink->grant() == generation;

    {
        std::scoped_lock lock{table_gate};
        auto& owner = owners[index];
        if (owner.generation != owner_generation || owner.state != owner_phase::active ||
            owner.retire_requested || owner.source != source) {
            return;
        }
        if (current.has_value() && grant_current) {
            source->seed_keyboard(keyboard_seed, *current);
        }
        if (source->keyboard_baseline_established()) {
            owner.keyboard_baseline_pending = false;
            owner.keyboard_baseline_retry_at.reset();
        } else {
            owner.keyboard_baseline_retry_at = now + runtime_detail::maintenance_period;
        }
    }
    if (disconnected) {
        mark_retiring(index, owner_generation);
    }
}

void gameinput_runtime::implementation::try_register_readings(std::size_t index,
    std::uint64_t generation,
    maintenance_time now) {
    gameinput_detail::native_device_handle device{};
    gameinput_detail::native_reading_callback_context* context{};
    gameinput_detail::publication_source* source{};
    gameinput_detail::seed_ticket seed{};
    {
        std::scoped_lock lock{table_gate};
        if (index >= owners.size()) {
            return;
        }
        auto& owner = owners[index];
        if (owner.state != owner_phase::active || owner.generation != generation ||
            owner.retire_requested || owner.reading_token.valid() ||
            owner.reading_registration_inflight || owner.source == nullptr ||
            (owner.reading_drain_retry_at.has_value() && *owner.reading_drain_retry_at > now) ||
            (owner.registration_retry_at.has_value() && *owner.registration_retry_at > now)) {
            return;
        }
        owner.reading_registration_inflight = true;
        owner.registration_retry_at.reset();
        device = owner.device;
        context = &owner.reading_context;
        source = owner.source;
        seed = source->before_seed();
    }

    auto registered = native->register_reading_callback(device, *context);
    gameinput_detail::native_callback_token token{};
    const bool success = registered.has_value() && registered->valid();
    if (success) {
        token = *registered;
    } else if (!registered.has_value()) {
        token = registered.error().partial_token;
    }

    bool activate_history{};
    {
        std::scoped_lock lock{table_gate};
        auto& owner = owners[index];
        if (owner.generation != generation) {
            if (token.valid()) {
                // The owner cannot be reused while registration is in flight.
                owner.reading_registration_inflight = false;
            }
            return;
        }
        owner.reading_registration_inflight = false;
        if (token.valid()) {
            owner.reading_token = token;
        }
        if (success && owner.state == owner_phase::active && !owner.retire_requested) {
            owner.registration_failed = false;
            owner.registration_retry_at.reset();
            owner.reading_drain_retry_at.reset();
            owner.poll_at = now;
            activate_history = true;
        } else if (!owner.retire_requested && owner.state == owner_phase::active) {
            owner.registration_failed = true;
            owner.registration_retry_at = now + runtime_detail::retry_period;
            owner.poll_at = now;
            if (token.valid()) {
                owner.reading_drain_retry_at = now + runtime_detail::retry_period;
            }
        }
    }

    if (source != nullptr) {
        source->set_callback_coverage(activate_history);
        if (source->status().closed) {
            mark_retiring(index, generation);
            service_retirements(now);
            return;
        }
    }
    if (activate_history) {
        seed_current(index, generation, seed, now);
    } else if (!registered.has_value() &&
               runtime_detail::is_device_disconnected(registered.error())) {
        mark_retiring(index, generation);
    }
}

void gameinput_runtime::implementation::seed_current(std::size_t index,
    std::uint64_t generation,
    gameinput_detail::seed_ticket seed,
    maintenance_time now) {
    gameinput_detail::native_device_handle device{};
    {
        std::scoped_lock lock{table_gate};
        if (index >= owners.size() || owners[index].generation != generation ||
            owners[index].state != owner_phase::active || owners[index].retire_requested) {
            return;
        }
        device = owners[index].device;
    }
    fetch_seed_lane(index,
        generation,
        device,
        gameinput_detail::native_reading_lane::gamepad,
        seed);
    fetch_seed_lane(index,
        generation,
        device,
        gameinput_detail::native_reading_lane::system_button,
        seed);
    {
        std::scoped_lock lock{table_gate};
        if (index < owners.size() && owners[index].generation == generation &&
            owners[index].state == owner_phase::active && !owners[index].retire_requested) {
            auto& owner = owners[index];
            if (polling_required_locked(owner)) {
                owner.poll_at = now + runtime_detail::maintenance_period;
            } else {
                owner.poll_at.reset();
            }
        }
    }
}

void gameinput_runtime::implementation::fetch_seed_lane(std::size_t index,
    std::uint64_t generation,
    gameinput_detail::native_device_handle device,
    gameinput_detail::native_reading_lane lane,
    gameinput_detail::seed_ticket seed) {
    gameinput_detail::native_input_profile profile{};
    gameinput_detail::keyboard_seed_ticket keyboard_seed{};
    {
        std::scoped_lock lock{table_gate};
        if (index >= owners.size() || owners[index].generation != generation ||
            owners[index].state != owner_phase::active || owners[index].retire_requested) {
            return;
        }
        profile = owners[index].reading_context.input_profile;
        if (owners[index].source != nullptr &&
            lane == gameinput_detail::native_reading_lane::gamepad) {
            keyboard_seed = owners[index].source->before_keyboard_seed();
        }
    }
    auto current = native->current(device, lane, profile);
    if (!current.has_value()) {
        if (runtime_detail::is_device_disconnected(current.error())) {
            mark_retiring(index, generation);
        }
        return;
    }
    std::scoped_lock lock{table_gate};
    if (index >= owners.size()) {
        return;
    }
    auto& owner = owners[index];
    if (owner.generation == generation && owner.state == owner_phase::active &&
        !owner.retire_requested && owner.source != nullptr &&
        owner.source->on_seed(seed, *current, keyboard_seed) ==
            gameinput_detail::publication_outcome::closed) {
        owner.retire_requested = true;
    }
}

void gameinput_runtime::implementation::poll_current(std::size_t index,
    std::uint64_t generation,
    maintenance_time now) {
    gameinput_detail::native_device_handle device{};
    gameinput_detail::publication_source const* source{};
    gameinput_detail::seed_ticket seed{};
    bool poll_guide{};
    {
        std::scoped_lock lock{table_gate};
        auto& owner = owners[index];
        if (owner.generation != generation || owner.state != owner_phase::active ||
            owner.retire_requested || owner.source == nullptr) {
            return;
        }
        device = owner.device;
        source = owner.source;
        seed = source->before_seed();
        poll_guide = owner.registration_failed || !owner.reading_token.valid();
        owner.poll_at = now + runtime_detail::maintenance_period;
    }

    fetch_seed_lane(index,
        generation,
        device,
        gameinput_detail::native_reading_lane::gamepad,
        seed);
    if (poll_guide) {
        fetch_seed_lane(index,
            generation,
            device,
            gameinput_detail::native_reading_lane::system_button,
            seed);
    }
    {
        std::scoped_lock lock{table_gate};
        if (index < owners.size() && owners[index].generation == generation) {
            auto& owner = owners[index];
            if (!polling_required_locked(owner)) {
                owner.poll_at.reset();
            }
        }
    }
}

} // namespace inputnext
