#pragma once

#include "types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace inputnext::input {

struct gesture_point final {
    double x{};
    double y{};
};

struct gesture_motion_result final {
    gesture_type gesture{gesture_type::none};
    gesture_type then{gesture_type::none};
    double distance{};
};

enum class swipe_sectors : std::uint8_t { legacy, equal };

[[nodiscard]] gesture_type swipe_diagonal(gesture_point delta) noexcept;
[[nodiscard]] gesture_motion_result classify_swipe(gesture_point delta,
    double minimum_distance,
    swipe_sectors sectors = swipe_sectors::legacy) noexcept;

// Arc length is measured on the input stream, before any simplification.
struct gesture_vertex final {
    gesture_point point{};
    double distance{};
};

// Retains a bounded, decimated path for circle and two-leg gesture recognition.
class gesture_path final {
public:
    void begin(gesture_point start) noexcept;
    void update(gesture_point current) noexcept;
    [[nodiscard]] gesture_motion_result finish(double minimum_distance) const noexcept;

private:
    static constexpr std::size_t sample_capacity{128U};

    void decimate() noexcept;

    std::array<gesture_vertex, sample_capacity> samples_{};
    gesture_point minimum_{};
    gesture_point maximum_{};
    std::size_t sample_count_{};
    bool begun_{};
    bool valid_{true};
};

struct pair_gesture_options final {
    bool pinch_in{};
    bool pinch_out{};
    bool rotate_cw{};
    bool rotate_ccw{};
    bool swipe{};
};

// Contact order stays fixed. Only a verified edge return may replace a contact
// in its original slot, after which only rotation can be recognized.
class gesture_pair_motion final {
public:
    enum class sample : std::uint8_t { continuous, rejoined };

    void begin(gesture_point first, gesture_point second) noexcept;
    void
    update(gesture_point first, gesture_point second, sample kind = sample::continuous) noexcept;

    [[nodiscard]] bool rejoined() const noexcept { return rejoined_; }

    [[nodiscard]] gesture_motion_result finish(double minimum_distance,
        pair_gesture_options options,
        swipe_sectors sectors = swipe_sectors::legacy) const noexcept;
    [[nodiscard]] gesture_point midpoint_delta() const noexcept;

private:
    void update_rotation(gesture_point current, double separation, sample kind) noexcept;
    [[nodiscard]] bool recovered_rotation_allowed() const noexcept;
    [[nodiscard]] gesture_motion_result pinch(double minimum_distance,
        pair_gesture_options options) const noexcept;
    [[nodiscard]] gesture_motion_result rotation(double minimum_distance,
        pair_gesture_options options) const noexcept;
    [[nodiscard]] gesture_motion_result parallel_swipe(double minimum_distance,
        swipe_sectors sectors) const noexcept;
    [[nodiscard]] bool rotation_spacing_allowed(double tolerance) const noexcept;

    gesture_point start_a_{};
    gesture_point start_b_{};
    gesture_point last_a_{};
    gesture_point last_b_{};
    gesture_point start_midpoint_{};
    gesture_point previous_pair_{};
    double initial_separation_{};
    double signed_turn_{};
    double filtered_turn_{};
    double angular_travel_{};
    double maximum_translation_{};
    double maximum_separation_change_{};
    double filtered_separation_{};
    double separation_travel_{};
    double unmatched_span_{};
    double maximum_unmatched_span_{};
    double largest_step_{};
    double gap_turn_{};
    double shared_excursion_squared_{};
    double maximum_relative_excursion_squared_{};
    bool valid_{};
    bool rotation_valid_{};
    bool pinch_ambiguous_{};
    bool reversed_order_{};
    bool rejoined_{};
    bool observed_step_{};
};

} // namespace inputnext::input
