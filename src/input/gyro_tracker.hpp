#pragma once

#include "gyro_settings.hpp"
#include "gyro_velocity.hpp"
#include "pointer_intent.hpp"

#include <inputnext/gamepad_state.hpp>

#include <chrono>
#include <cstdint>

namespace inputnext::input {

struct gyro_observation final {
    std::uint64_t timestamp_us{};
    std::uint64_t observation_qpc{};
    const gamepad_state* pad{};
    const gyro_velocity* velocity{};
    bool sensor_failed{};
};

// Converts angular velocity readings to relative pointer intents after a neutral/repress gate.
class gyro_tracker final {
public:
    explicit gyro_tracker(gyro_settings settings = {}) noexcept;

    void reset(std::uint64_t cut_us) noexcept;
    [[nodiscard]] bool engaged() const noexcept;

    [[nodiscard]] bool ready() const noexcept { return phase_ == phase::ready; }

    [[nodiscard]] bool sensor_overdue(std::uint64_t timestamp_us) const noexcept;
    [[nodiscard]] pointer_intent invalidate(std::uint64_t cut_us = 0U) noexcept;
    [[nodiscard]] pointer_intent observe(const gyro_observation& observation) noexcept;

private:
    enum class phase : std::uint8_t { awaiting_neutral, armed, active, ready };

    [[nodiscard]] pointer_intent observe_pad(const gyro_observation& observation) noexcept;
    [[nodiscard]] pointer_intent observe_sensor(const gyro_observation& observation,
        bool activated_in_this_reading) noexcept;
    [[nodiscard]] pointer_intent integrate_sensor(const gyro_velocity& velocity,
        std::chrono::duration<double> elapsed,
        std::uint64_t oldest_sensor_qpc) noexcept;
    void clear_motion() noexcept;

    gyro_settings settings_{};
    std::uint64_t cut_us_{};
    std::uint64_t last_pad_timestamp_us_{};
    std::uint64_t last_sensor_timestamp_us_{};
    std::uint64_t activation_timestamp_us_{};
    std::uint64_t last_sensor_qpc_{};
    double residual_x_{};
    double residual_y_{};
    phase phase_{phase::awaiting_neutral};
};

} // namespace inputnext::input
