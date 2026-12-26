#pragma once

#include "sources.hpp"

#include <cmath>
#include <cstddef>

namespace inputnext::input {

struct gyro_numeric_range final {
    double minimum{};
    double maximum{};
    bool minimum_inclusive{};

    [[nodiscard]] bool contains(const double value) const noexcept {
        const bool above_minimum = minimum_inclusive ? value >= minimum : value > minimum;
        return std::isfinite(value) && above_minimum && value <= maximum;
    }
};

inline constexpr gyro_numeric_range gyro_threshold_range{.minimum = 0.0,
    .maximum = 1.0,
    .minimum_inclusive = false};
inline constexpr gyro_numeric_range gyro_sensitivity_range{.minimum = 0.0,
    .maximum = 2'000.0,
    .minimum_inclusive = false};
inline constexpr gyro_numeric_range gyro_deadzone_range{.minimum = 0.0,
    .maximum = 1.0,
    .minimum_inclusive = true};

[[nodiscard]] constexpr bool is_gyro_activation_source(const source activation) noexcept {
    return static_cast<std::size_t>(activation) < static_cast<std::size_t>(source::touch_left);
}

struct gyro_settings final {
    bool enabled{};
    source activation{source::left_trigger};
    double threshold{0.5};
    double sensitivity_x{300.0};
    double sensitivity_y{300.0};
    bool invert_x{};
    bool invert_y{};
    double deadzone{0.02};

    friend constexpr bool operator==(const gyro_settings&, const gyro_settings&) noexcept = default;
};

[[nodiscard]] inline bool valid_gyro_settings(const gyro_settings& settings) noexcept {
    return is_gyro_activation_source(settings.activation) &&
           gyro_threshold_range.contains(settings.threshold) &&
           (is_trigger_source(settings.activation) ||
               settings.threshold == gyro_settings{}.threshold) &&
           gyro_sensitivity_range.contains(settings.sensitivity_x) &&
           gyro_sensitivity_range.contains(settings.sensitivity_y) &&
           gyro_deadzone_range.contains(settings.deadzone);
}

} // namespace inputnext::input
