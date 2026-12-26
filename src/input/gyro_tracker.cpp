#include "gyro_tracker.hpp"

#include "gyro_settings.hpp"
#include "gyro_velocity.hpp"
#include "pointer_intent.hpp"
#include "remappable_buttons.hpp"
#include "sources.hpp"
#include "system_input_events.hpp"

#include <inputnext/gamepad_state.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace inputnext::input {
namespace {

// Allow the first sensor report to arrive separately from the activation reading.
constexpr std::uint64_t first_sensor_timeout_us{150'000U};
constexpr std::uint64_t maximum_sensor_gap_us{50'000U};
constexpr std::uint64_t motion_maximum_age_us = static_cast<std::uint64_t>(
    std::chrono::duration_cast<std::chrono::microseconds>(system_input::motion_maximum_age)
        .count());

[[nodiscard]] bool activation_held(const gamepad_state& pad,
    const gyro_settings& settings) noexcept {
    if (is_trigger_source(settings.activation)) {
        const auto value =
            settings.activation == source::left_trigger ? pad.left_trigger : pad.right_trigger;
        return static_cast<double>(value) >= settings.threshold;
    }
    const auto index = static_cast<std::size_t>(settings.activation);
    if (index >= remappable_buttons.size()) {
        return false;
    }
    return (pad.buttons & static_cast<button_mask>(remappable_buttons[index].button)) != 0U;
}

[[nodiscard]] bool finite_velocity(const gyro_velocity& velocity) noexcept {
    return std::isfinite(velocity.x) && std::isfinite(velocity.y) && std::isfinite(velocity.z);
}

} // namespace

gyro_tracker::gyro_tracker(const gyro_settings settings) noexcept
    : settings_(valid_gyro_settings(settings) ? settings : gyro_settings{}) {
}

void gyro_tracker::reset(const std::uint64_t cut_us) noexcept {
    cut_us_ = cut_us;
    last_pad_timestamp_us_ = cut_us;
    last_sensor_timestamp_us_ = cut_us;
    phase_ = phase::awaiting_neutral;
    activation_timestamp_us_ = 0U;
    last_sensor_qpc_ = 0U;
    clear_motion();
}

bool gyro_tracker::engaged() const noexcept {
    return phase_ == phase::active || phase_ == phase::ready;
}

bool gyro_tracker::sensor_overdue(const std::uint64_t timestamp_us) const noexcept {
    if (!engaged()) {
        return false;
    }
    const bool waiting = phase_ == phase::active;
    const auto since = waiting ? activation_timestamp_us_ : last_sensor_timestamp_us_;
    const auto limit = waiting ? first_sensor_timeout_us : maximum_sensor_gap_us;
    return timestamp_us > since && timestamp_us - since > limit;
}

pointer_intent gyro_tracker::invalidate(const std::uint64_t cut_us) noexcept {
    const bool was_ready = phase_ == phase::ready;
    reset(std::max({cut_us, cut_us_, last_pad_timestamp_us_, last_sensor_timestamp_us_}));
    return {.kind = was_ready ? pointer_intent_kind::lost : pointer_intent_kind::none};
}

pointer_intent gyro_tracker::observe(const gyro_observation& observation) noexcept {
    const bool has_pad = observation.pad != nullptr;
    const bool has_velocity = observation.velocity != nullptr;
    if (!settings_.enabled || observation.timestamp_us <= cut_us_ ||
        (!has_pad && !has_velocity && !observation.sensor_failed)) {
        return {};
    }
    if (observation.timestamp_us < std::max(last_pad_timestamp_us_, last_sensor_timestamp_us_) ||
        observation.sensor_failed || observation.observation_qpc == 0U ||
        (has_pad && !is_valid_gamepad_state(*observation.pad))) {
        // An invalid reading cannot be followed by activation from older evidence.
        return invalidate(observation.timestamp_us);
    }
    const bool was_engaged = engaged();
    const auto pad_intent = has_pad ? observe_pad(observation) : pointer_intent{};
    // A real release still arms the next press. Held pad reports cannot extend sensor life.
    if (sensor_overdue(observation.timestamp_us)) {
        return invalidate(observation.timestamp_us);
    }
    if (!has_velocity) {
        return pad_intent;
    }
    const auto sensor_intent = observe_sensor(observation, !was_engaged && engaged());
    return pad_intent.kind == pointer_intent_kind::lost ? pad_intent : sensor_intent;
}

pointer_intent gyro_tracker::observe_pad(const gyro_observation& observation) noexcept {
    const bool held = activation_held(*observation.pad, settings_);
    const bool equal_time_release = engaged() && !held;
    if (observation.timestamp_us == last_pad_timestamp_us_ && !equal_time_release) {
        return {};
    }
    last_pad_timestamp_us_ = observation.timestamp_us;

    if (!held) {
        const bool was_ready = phase_ == phase::ready;
        phase_ = phase::armed;
        clear_motion();
        return {.kind = was_ready ? pointer_intent_kind::lost : pointer_intent_kind::none};
    }
    if (phase_ == phase::armed) {
        phase_ = phase::active;
        activation_timestamp_us_ = observation.timestamp_us;
    }
    return {};
}

pointer_intent gyro_tracker::observe_sensor(const gyro_observation& observation,
    const bool activated_in_this_reading) noexcept {
    const auto previous_timestamp_us = last_sensor_timestamp_us_;
    if (observation.timestamp_us == previous_timestamp_us) {
        return {};
    }
    last_sensor_timestamp_us_ = observation.timestamp_us;
    if (!engaged()) {
        return {};
    }
    if (!finite_velocity(*observation.velocity)) {
        return invalidate();
    }
    if (observation.timestamp_us == activation_timestamp_us_ && !activated_in_this_reading) {
        return {};
    }

    // Activation follows accepted pad transitions. Only gyro samples delimit motion intervals.
    if (phase_ == phase::active) {
        phase_ = phase::ready;
        last_sensor_qpc_ = observation.observation_qpc;
        return {.kind = pointer_intent_kind::ready, .observation_accepted = true};
    }
    const auto interval_us = observation.timestamp_us - previous_timestamp_us;
    const auto oldest_sensor_qpc = std::min(last_sensor_qpc_, observation.observation_qpc);
    last_sensor_qpc_ = observation.observation_qpc;
    if (interval_us >= motion_maximum_age_us) {
        clear_motion();
        return {.observation_accepted = true};
    }
    const std::chrono::duration<double> elapsed{static_cast<double>(interval_us) / 1'000'000.0};
    return integrate_sensor(*observation.velocity, elapsed, oldest_sensor_qpc);
}

pointer_intent gyro_tracker::integrate_sensor(const gyro_velocity& velocity,
    const std::chrono::duration<double> elapsed,
    const std::uint64_t oldest_sensor_qpc) noexcept {
    const auto velocity_x = static_cast<double>(velocity.x);
    const auto velocity_y = static_cast<double>(velocity.y);
    const double magnitude = std::hypot(velocity_x, velocity_y);
    const double deadzoned_scale =
        magnitude <= settings_.deadzone ? 0.0 : (magnitude - settings_.deadzone) / magnitude;
    double delta_x = -velocity_y * deadzoned_scale * settings_.sensitivity_x * elapsed.count();
    double delta_y = -velocity_x * deadzoned_scale * settings_.sensitivity_y * elapsed.count();
    if (settings_.invert_x) {
        delta_x = -delta_x;
    }
    if (settings_.invert_y) {
        delta_y = -delta_y;
    }
    const double scaled_x = delta_x + residual_x_;
    const double scaled_y = delta_y + residual_y_;
    if (!std::isfinite(scaled_x) || !std::isfinite(scaled_y)) {
        return invalidate();
    }

    const auto bounded_x = std::clamp(scaled_x,
        -static_cast<double>(system_input::maximum_move_delta),
        static_cast<double>(system_input::maximum_move_delta));
    const auto bounded_y = std::clamp(scaled_y,
        -static_cast<double>(system_input::maximum_move_delta),
        static_cast<double>(system_input::maximum_move_delta));
    const bool clipped_x = bounded_x != scaled_x;
    const bool clipped_y = bounded_y != scaled_y;
    const auto movement_x = static_cast<std::int32_t>(std::trunc(bounded_x));
    const auto movement_y = static_cast<std::int32_t>(std::trunc(bounded_y));
    residual_x_ = clipped_x ? 0.0 : bounded_x - static_cast<double>(movement_x);
    residual_y_ = clipped_y ? 0.0 : bounded_y - static_cast<double>(movement_y);
    if (movement_x == 0 && movement_y == 0) {
        return {.observation_accepted = true};
    }
    return {.kind = pointer_intent_kind::move,
        .observation_accepted = true,
        .dx = movement_x,
        .dy = movement_y,
        .previous_observation_stamp = oldest_sensor_qpc};
}

void gyro_tracker::clear_motion() noexcept {
    residual_x_ = 0.0;
    residual_y_ = 0.0;
}

} // namespace inputnext::input
