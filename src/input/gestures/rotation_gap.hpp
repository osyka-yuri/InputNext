#pragma once

#include "motion.hpp"

#include <cstdint>
#include <numbers>

namespace inputnext::input {

// Evidence from the finger still on the pad. The missing path is never synthesized.
class rotation_gap final {
public:
    static constexpr double maximum_step{std::numbers::pi / 18.0};
    static constexpr std::uint64_t maximum_duration_us{200'000U};

    void begin(gesture_point anchor, gesture_point departing) noexcept;
    void observe(gesture_point anchor) noexcept;
    [[nodiscard]] bool
    matches(gesture_point anchor, gesture_point returning, gesture_point surface) noexcept;

private:
    gesture_point center_{};
    gesture_point departing_{};
    gesture_point previous_{};
    double radius_{};
    double turn_{};
    double filtered_turn_{};
    double travel_{};
    bool valid_{};
};

} // namespace inputnext::input
