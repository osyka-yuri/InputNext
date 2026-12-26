#pragma once

#include "gestures/motion.hpp"
#include "gestures/rotation_gap.hpp"
#include "gestures/routes.hpp"
#include "gestures/types.hpp"
#include "pointer_intent.hpp"
#include "touch_resolver.hpp"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace inputnext::input {

// Independent contact data for cursor motion and gestures.
struct pointer_contacts_observation final {
    observation_status status{observation_status::unavailable};
    bool complete{};
    double surface_width{};
    double surface_height{};
    std::array<touch_contact, 2U> contacts{};
    std::size_t contact_count{};
    std::uint64_t source_timestamp{};
    // Opaque endpoint stamp carried back to the publication layer without interpretation.
    std::uint64_t observation_stamp{};
    // The observed physical click state for this same source frame, when available.
    std::optional<bool> click_pressed = std::nullopt;
    std::uint32_t buttons{};
};

struct pointer_surface_size final {
    std::uint32_t width{};
    std::uint32_t height{};
};

struct pointer_tracking_options final {
    bool cursor_enabled{true};
    std::bitset<static_cast<std::size_t>(swipe_direction::count)> swipe_directions;
    bool tap_enabled{};
    bool two_finger_tap_enabled{};
    bool scroll_enabled{};
    bool drag_enabled{};
    gesture_motion_settings swipes{};
    // The publication source owns this immutable projection for the tracker's lifetime.
    std::span<const gesture_rule> gestures;
};

// Tracks one contact episode from neutral through movement and gesture completion.
class pointer_tracker final {
public:
    explicit pointer_tracker(pointer_surface_size surface_size,
        pointer_tracking_options options = {}) noexcept;

    void reset(std::uint64_t cut) noexcept;
    [[nodiscard]] pointer_intent invalidate() noexcept;
    // Cancel touch and reject observations through the latest timestamp owned by another source.
    [[nodiscard]] pointer_intent suppress_until(std::uint64_t timestamp) noexcept;
    [[nodiscard]] pointer_intent observe(const pointer_contacts_observation& observation) noexcept;
    [[nodiscard]] pointer_intent observe_click(std::uint64_t timestamp,
        std::optional<bool> pressed) noexcept;
    [[nodiscard]] bool awaiting_second_tap() const noexcept;
    [[nodiscard]] deferred_tap expire_tap(std::uint64_t timestamp) noexcept;

private:
    enum class phase : std::uint8_t { awaiting_neutral, ready, tracking };
    enum class drag_stage : std::uint8_t { none, offered, candidate, active };

    struct finger_state final {
        constexpr finger_state() noexcept = default;

        constexpr explicit finger_state(const touch_contact& contact) noexcept
            : id(contact.id),
              start_x(contact.x),
              start_y(contact.y),
              last_x(contact.x),
              last_y(contact.y) {}

        [[nodiscard]] gesture_point position() const noexcept { return {.x = last_x, .y = last_y}; }

        std::uint64_t id{};
        double start_x{};
        double start_y{};
        double scroll_start_x{};
        double scroll_start_y{};
        double last_x{};
        double last_y{};
        bool lifted{};
    };

    struct tap_drag final {
        drag_stage stage{drag_stage::none};
        // The tap's lift timestamp serves as a token within its connection and generation.
        std::uint64_t token{};
        double tap_x{};
        double tap_y{};
    };

    struct scroll_state final {
        bool eligible{};
        pointer_scroll_axis axis{pointer_scroll_axis::none};
        double remainder{};
    };

    struct tap_candidate final {
        const gesture_rule* double_tap{};
        std::uint64_t lift{};
        gesture_point position{};
        deferred_tap single{};
        // The clock has published the single. A backdated matching lift must not replay it.
        bool settled{};
    };

    [[nodiscard]] deferred_tap advance_tap_on_reading(std::uint64_t timestamp) noexcept;
    [[nodiscard]] bool valid(const pointer_contacts_observation& observation) const noexcept;
    [[nodiscard]] pointer_intent lose_pointer(bool accepted = false) noexcept;
    void clear_contact() noexcept;
    [[nodiscard]] bool gestures_enabled() const noexcept;
    void cancel_gesture_eligibility(pointer_intent& intent) noexcept;
    void cancel_drag(pointer_intent& intent) noexcept;
    [[nodiscard]] pointer_intent start_contacts(const pointer_contacts_observation& observation,
        bool click_released,
        pointer_intent intent) noexcept;
    [[nodiscard]] pointer_intent observe_single_contact(
        const pointer_contacts_observation& observation,
        pointer_intent intent) noexcept;
    [[nodiscard]] pointer_intent join_second_contact(
        const pointer_contacts_observation& observation,
        pointer_intent intent) noexcept;
    [[nodiscard]] pointer_intent observe_pair_contact(
        const pointer_contacts_observation& observation,
        pointer_intent intent) noexcept;
    [[nodiscard]] bool can_recover_rotation() const noexcept;
    [[nodiscard]] bool observe_remaining(const touch_contact& contact) noexcept;
    [[nodiscard]] bool restore_rotation(const pointer_contacts_observation& observation) noexcept;
    void update_finger(finger_state& finger, const touch_contact& contact) noexcept;
    [[nodiscard]] pointer_intent finish_contact_episode(
        const pointer_contacts_observation& observation,
        bool click_released,
        pointer_intent intent) noexcept;
    void begin_scroll_pair() noexcept;
    void reanchor_scroll_pair() noexcept;
    void update_scroll(std::uint64_t observation_stamp, pointer_intent& intent) noexcept;
    void consider_scroll_lock() noexcept;
    void select_gestures(const pointer_contacts_observation& observation) noexcept;
    void complete_tap(const pointer_contacts_observation& observation,
        pointer_intent& intent) noexcept;
    void complete_motion(std::uint64_t duration, pointer_intent& intent) const noexcept;
    void prepare_pair() noexcept;
    [[nodiscard]] bool accepts_pair() const noexcept;
    [[nodiscard]] bool single_tap_enabled() const noexcept;
    [[nodiscard]] bool pair_tap_enabled() const noexcept;

    const std::uint32_t surface_width_;
    const std::uint32_t surface_height_;
    const pointer_tracking_options options_;
    const bool observes_click_;
    std::uint64_t cut_{};
    std::uint64_t last_timestamp_{};
    std::uint64_t last_observation_stamp_{};
    double residual_x_{};
    double residual_y_{};
    phase phase_{phase::awaiting_neutral};

    std::array<finger_state, 2U> fingers_{};
    std::size_t finger_count_{};
    std::uint64_t contact_start_timestamp_{};
    bool gesture_neutral_ready_{};
    bool gesture_click_valid_{};
    bool tap_eligible_{};
    scroll_state scroll_{};
    tap_drag drag_{};
    gesture_routes routes_{};
    gesture_path path_{};
    gesture_pair_motion pair_motion_{};
    rotation_gap rotation_gap_{};
    std::uint64_t last_pair_timestamp_{};
    const gesture_rule* tap_rule_{};
    const gesture_rule* pair_tap_rule_{};
    const gesture_rule* double_rule_{};
    const gesture_rule* hold_rule_{};
    bool hold_eligible_{};
    bool suppress_cursor_{};
    tap_candidate pending_tap_{};
};

} // namespace inputnext::input
