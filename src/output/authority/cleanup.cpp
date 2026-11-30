#include "state.hpp"

#include "output/policy/arbitration.hpp"
#include <inputnext/device_identity.hpp>
#include <inputnext/focus.hpp>
#include <inputnext/output.hpp>
#include <inputnext/output_authority.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <optional>
#include <system_error>

namespace inputnext::output {

void authority::implementation::advance_cleanup_version() noexcept {
    assert(logical_version != std::numeric_limits<std::uint64_t>::max());
    if (logical_version == std::numeric_limits<std::uint64_t>::max()) {
        std::terminate();
    }
    ++logical_version;
}

void authority::implementation::install_close_receipt(record& entry,
    std::uint64_t close_version,
    close_reason reason) noexcept {
    entry.state = phase::closed_retained;
    entry.receipt = close_receipt{
        .identity = entry.identity,
        .close_request_id = entry.identity.id,
        .logical_revocation_version = close_version,
        .reason = reason,
    };
    for (auto& value : entry.channels) {
        value.active = false;
        value.expires_at.reset();
    }
    retire_playback_locked(entry);
    entry.body.reset();
}

std::size_t authority::implementation::retire(connection_target target) noexcept {
    std::size_t open_removed = 0U;
    std::size_t removed = 0U;
    for (const auto& entry : records) {
        if (entry.state == phase::free || entry.identity.target != target) {
            continue;
        }
        open_removed += static_cast<std::size_t>(entry.state == phase::open);
        ++removed;
    }
    const auto audio_removed = static_cast<std::size_t>(
        std::ranges::count_if(audio_routes, [target](const audio_route_record& entry) {
            return entry.facts.has_value() && entry.facts->instance.target == target;
        }));
    if (open_removed != 0U || audio_removed != 0U) {
        advance_cleanup_version();
    }
    for (auto& entry : records) {
        if (entry.state != phase::free && entry.identity.target == target) {
            retire_playback_locked(entry);
            entry.reset();
        }
    }
    for (auto& entry : audio_routes) {
        if (entry.facts.has_value() && entry.facts->instance.target == target) {
            entry.facts.reset();
        }
    }
    return removed;
}

std::size_t authority::implementation::expire_target(connection_target target,
    policy_detail::deadline evaluation_time) noexcept {
    std::size_t expired = 0U;
    bool body_expired = false;
    for (const auto& entry : records) {
        if (entry.state != phase::open || entry.identity.target != target) {
            continue;
        }
        expired += static_cast<std::size_t>(
            std::ranges::count_if(entry.channels, [evaluation_time](const channel_state& value) {
                return value.active && policy_detail::is_expired(value.expires_at, evaluation_time);
            }));
        if (entry.body.has_value()) {
            body_expired = body_expired || evaluation_time >= entry.body->expires_at;
        }
    }
    if (expired == 0U && !body_expired) {
        return 0U;
    }

    advance_cleanup_version();
    for (auto& entry : records) {
        if (entry.state != phase::open || entry.identity.target != target) {
            continue;
        }
        for (auto& value : entry.channels) {
            if (value.active && policy_detail::is_expired(value.expires_at, evaluation_time)) {
                value.active = false;
                value.expires_at.reset();
            }
        }
        const auto& body = entry.body;
        if (body.has_value()) {
            const auto expires_at = body->expires_at;
            if (evaluation_time >= expires_at) {
                retire_playback_locked(entry);
                entry.body.reset();
            }
        }
    }
    return expired;
}

bool authority::implementation::close_record(record& entry, close_reason reason) noexcept {
    if (entry.state != phase::open) {
        return false;
    }
    advance_cleanup_version();
    install_close_receipt(entry, logical_version, reason);
    return true;
}

std::size_t authority::implementation::close_bound_mismatches(connection_target target,
    std::optional<focus::foreground_epoch> observed,
    close_reason reason) noexcept {
    const auto needs_close = [target, observed](const record& entry) {
        return entry.state == phase::open && entry.identity.target == target &&
               entry.foreground == foreground_policy::foreground_bound &&
               (!observed.has_value() || entry.opening_epoch != observed);
    };
    const auto closed = static_cast<std::size_t>(std::ranges::count_if(records, needs_close));
    if (closed == 0U) {
        return 0U;
    }

    advance_cleanup_version();
    for (auto& entry : records) {
        if (needs_close(entry)) {
            install_close_receipt(entry, logical_version, reason);
        }
    }
    return closed;
}

std::size_t authority::implementation::close_window_mismatches(connection_target target,
    close_reason reason) noexcept {
    const bool has_window_grant = std::ranges::any_of(records, [target](const record& entry) {
        return entry.state == phase::open && entry.identity.target == target &&
               static_cast<bool>(entry.window_binding);
    });
    if (!has_window_grant) {
        return 0U;
    }

    std::array<bool, 64U> mismatched{};
    try {
        const auto guard = focus_observer.lock_presentation();
        for (std::size_t index = 0U; index < records.size(); ++index) {
            const auto& entry = records[index];
            if (entry.state != phase::open || entry.identity.target != target ||
                !entry.window_binding) {
                continue;
            }
            const auto& window = entry.window_binding;
            mismatched[index] = window->target() != target || !window->live() ||
                                !guard.matches_foreground_window_epoch(window->epoch());
        }
    } catch (const std::system_error&) {
        for (std::size_t index = 0U; index < records.size(); ++index) {
            const auto& entry = records[index];
            mismatched[index] = entry.state == phase::open && entry.identity.target == target &&
                                static_cast<bool>(entry.window_binding);
        }
    }

    const auto closed = static_cast<std::size_t>(std::ranges::count(mismatched, true));
    if (closed == 0U) {
        return 0U;
    }
    advance_cleanup_version();
    for (std::size_t index = 0U; index < records.size(); ++index) {
        if (mismatched[index] && records[index].state == phase::open) {
            install_close_receipt(records[index], logical_version, reason);
        }
    }
    return closed;
}

} // namespace inputnext::output
