#include "publication_source.hpp"

#include "gameinput/core/keyboard_tracker.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/touch_resolver.hpp"

#include <inputnext/gamepad_state.hpp>

#include <cstdint>
#include <mutex>

namespace inputnext::gameinput_detail {

void publication_source::set_keyboard_connection(const std::uint64_t connection) noexcept {
    if (keyboard_tracker_ == nullptr) {
        return;
    }
    std::scoped_lock lock{mutex_};
    if (!closed_) {
        keyboard_tracker_->set_connection(connection);
    }
}

bool publication_source::has_keyboard_tracker() const noexcept {
    return keyboard_tracker_ != nullptr;
}

std::uint64_t publication_source::keyboard_generation() const noexcept {
    if (keyboard_tracker_ == nullptr) {
        return 0U;
    }
    std::scoped_lock lock{mutex_};
    return keyboard_tracker_->generation();
}

bool publication_source::begin_keyboard_generation(const keyboard_generation_seed seed) noexcept {
    if (keyboard_tracker_ == nullptr) {
        return false;
    }
    std::scoped_lock lock{mutex_};
    if (closed_ || !keyboard_tracker_->begin_generation(seed)) {
        return false;
    }
    if (pad_known_ && pad_source_timestamp_us_ > seed.cut && pad_observation_qpc_ != 0U) {
        const reading_parts accepted_pad{
            .pad = pad_state_,
            .source_timestamp_us = pad_source_timestamp_us_,
            .observation_qpc = pad_observation_qpc_,
            .touch = pad_touch_observation_,
        };
        const auto ticket = keyboard_tracker_->before_seed();
        const bool accept_touch =
            touch_enabled_ && !touch_suspended_ && pad_touch_observation_accepted_;
        keyboard_tracker_->seed(ticket, accepted_pad, true, accept_touch);
    }
    return true;
}

bool publication_source::keyboard_baseline_established() const noexcept {
    if (keyboard_tracker_ == nullptr) {
        return false;
    }
    std::scoped_lock lock{mutex_};
    return keyboard_tracker_->baseline_established();
}

void publication_source::revoke_keyboard_generation() noexcept {
    if (keyboard_tracker_ == nullptr) {
        return;
    }
    std::scoped_lock lock{mutex_};
    keyboard_tracker_->revoke_generation();
}

keyboard_seed_ticket publication_source::before_keyboard_seed() const noexcept {
    if (keyboard_tracker_ == nullptr) {
        return {};
    }
    std::scoped_lock lock{mutex_};
    return keyboard_tracker_->before_seed();
}

void publication_source::seed_keyboard(const keyboard_seed_ticket ticket,
    const reading_parts& parts) noexcept {
    if (keyboard_tracker_ == nullptr) {
        return;
    }
    std::scoped_lock lock{mutex_};
    if (closed_ || parts.observation_qpc == 0U || !parts.pad.has_value() ||
        !is_valid_gamepad_state(*parts.pad)) {
        return;
    }
    const bool touch_applicable =
        touch_enabled_ && !touch_suspended_ &&
        ((parts.touch.has_value() &&
             parts.touch->click_status != input::observation_status::not_applicable) ||
            parts.pad.has_value());
    keyboard_tracker_->seed(ticket, parts, true, touch_applicable);
}

} // namespace inputnext::gameinput_detail
