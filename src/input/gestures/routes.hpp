#pragma once

#include "motion.hpp"
#include "types.hpp"

#include <cstdint>
#include <span>

namespace inputnext::input {

struct gesture_rule;

// A view into the immutable program, selected once at the first contact.
class gesture_routes final {
public:
    void select(std::span<const gesture_rule> rules,
        gesture_point origin,
        std::uint32_t buttons) noexcept;
    [[nodiscard]] const gesture_rule* find(gesture_type type,
        std::uint8_t fingers = 1U,
        bool long_swipe = false,
        gesture_type then = gesture_type::none) const noexcept;

    [[nodiscard]] swipe_sectors
    sectors_for(gesture_point delta, std::uint8_t fingers, double long_distance) const noexcept;

    [[nodiscard]] bool single_motion() const noexcept { return single_motion_; }

    [[nodiscard]] bool pair_motion() const noexcept {
        return pair_.pinch_in || pair_.pinch_out || pair_.rotate_cw || pair_.rotate_ccw ||
               pair_.swipe;
    }

    [[nodiscard]] pair_gesture_options pair_options() const noexcept { return pair_; }

    [[nodiscard]] bool tracks_path() const noexcept { return path_; }

private:
    [[nodiscard]] bool eligible(const gesture_selector& selector) const noexcept;

    std::span<const gesture_rule> rules_;
    gesture_point origin_{};
    std::uint32_t buttons_{};
    bool single_motion_{};
    pair_gesture_options pair_{};
    bool path_{};
};

} // namespace inputnext::input
