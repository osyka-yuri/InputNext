#pragma once

#include "gameinput/core/discrete_input_tracker.hpp"
#include "gameinput/history/capture.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/gyro_tracker.hpp"
#include "input/pointer_intent.hpp"
#include "input/pointer_tracker.hpp"
#include "input/sources.hpp"
#include "input/system_input_events.hpp"
#include <inputnext/error.hpp>
#include <inputnext/gamepad_state.hpp>
#include <inputnext/input_binding.hpp>
#include <inputnext/source_lifetime.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace inputnext::gameinput_detail {

struct seed_ticket final {
    std::uint64_t pad_epoch{};
    std::uint64_t guide_epoch{};
    std::uint64_t touch_epoch{};
    std::uint64_t touch_generation{};
};

struct pointer_clock_sample final {
    std::uint64_t generation{};
    std::uint64_t timestamp_us{};
};

// Narrow constructor seam for exercising terminal epoch exhaustion.
struct publication_epoch_seed final {
    std::uint64_t pad_epoch{};
    std::uint64_t guide_epoch{};
    std::uint64_t touch_epoch{};
};

enum class publication_outcome : std::uint8_t {
    published,
    // A lane consumed the reading without publishing a gamepad snapshot.
    partial_only,
    stale_seed,
    invalid,
    closed,
    revision_exhausted,
    epoch_exhausted,
};

enum class publication_fault : std::uint8_t {
    none,
    pad_epoch_exhausted,
    guide_epoch_exhausted,
};

enum class bind_outcome : std::uint8_t {
    bound,
    already_bound,
    closed,
};

struct source_status final {
    bool closed{};
    bool pad_known{};
    bool guide_known{};
    publication_fault fault{publication_fault::none};
    std::uint64_t pad_epoch{};
    std::uint64_t guide_epoch{};
    input::touch_snapshot touch{};
};

// Portable latest-state publication for the GameInput source. The registry owns this object
// after admission; its producer binding borrows that registry's stable record storage.
class publication_source final : public source_lifetime {
public:
    explicit publication_source(publication_epoch_seed seed = {},
        const input::program& mappings = input::program::identity(),
        native_input_profile profile = {},
        system_input::input_sink* system_input = nullptr) noexcept;

    [[nodiscard]] bind_outcome bind(producer_binding binding);
    [[nodiscard]] seed_ticket before_seed() const;
    void set_system_input_connection(std::uint64_t connection) noexcept;
    [[nodiscard]] bool has_discrete_input_tracker() const noexcept;
    [[nodiscard]] bool has_pointer_tracker() const noexcept;
    [[nodiscard]] bool needs_pointer_clock(std::uint64_t generation) const noexcept;
    [[nodiscard]] bool service_pointer_clock(pointer_clock_sample sample) noexcept;
    [[nodiscard]] bool gyro_aim_active(std::uint64_t generation) const noexcept;
    [[nodiscard]] std::uint64_t system_input_generation() const noexcept;
    [[nodiscard]] bool begin_system_input_generation(system_input_generation_seed seed) noexcept;
    [[nodiscard]] bool system_input_baseline_established() const noexcept;
    void revoke_system_input_generation() noexcept;
    [[nodiscard]] system_input_seed_ticket before_system_input_seed() const noexcept;
    void seed_system_input(system_input_seed_ticket ticket, const reading_parts& parts) noexcept;
    [[nodiscard]] publication_outcome on_callback(const reading_parts& parts,
        bool accept_pointer = true);
    [[nodiscard]] publication_outcome on_seed(seed_ticket ticket,
        const reading_parts& parts,
        system_input_seed_ticket system_input_ticket = {});
    [[nodiscard]] history_capture& history() noexcept;
    void set_callback_coverage(bool active);
    void close();
    [[nodiscard]] source_status status() const;

private:
    struct accepted_capture final {
        bool pending{};
        bool pad{};
        bool guide{};
        bool touch{};
        bool seed{};
        std::optional<gamepad_state> projected_pad;
    };

    static constexpr std::array swipe_sources{
        input::source::swipe_left,
        input::source::swipe_right,
        input::source::swipe_up,
        input::source::swipe_down,
    };
    static_assert(swipe_sources.size() == static_cast<std::size_t>(input::swipe_direction::count));

    [[nodiscard]] publication_outcome apply_locked(const reading_parts& parts,
        seed_ticket ticket,
        bool is_seed,
        system_input_seed_ticket system_input_ticket,
        accepted_capture& capture);
    [[nodiscard]] bool observe_pointer_locked(const reading_parts& parts,
        bool accept_pad,
        input::pointer_intent& intent) noexcept;
    [[nodiscard]] bool observe_touch_pointer_locked(input::pointer_tracker& tracker,
        const reading_parts& parts,
        input::pointer_intent& intent) const noexcept;
    void publish_deferred_tap(const input::deferred_tap& tap) const noexcept;
    [[nodiscard]] std::optional<input::pointer_intent>
    observe_gyro_locked(const reading_parts& parts, bool accept_pad) noexcept;
    void invalidate_pointer_locked() noexcept;
    void publish_pointer_intent(const input::pointer_intent& intent,
        std::uint64_t observation_qpc) noexcept;
    [[nodiscard]] bool
    advance_callback_epochs(bool accept_pad, bool accept_guide, bool accept_touch) noexcept;
    void commit_lanes(const reading_parts& parts, bool accept_pad, bool accept_guide) noexcept;
    [[nodiscard]] publication_outcome publish_selected(const reading_parts& parts,
        bool accept_pad,
        bool accept_guide,
        bool accept_touch,
        bool is_seed,
        system_input_seed_ticket system_input_ticket,
        accepted_capture& capture);
    void commit_system_input(const reading_parts& parts,
        bool accept_pad,
        bool accept_touch,
        bool lost_chord_click,
        bool is_seed,
        system_input_seed_ticket ticket) noexcept;
    [[nodiscard]] publication_outcome map_publication_failure(error failure) noexcept;
    [[nodiscard]] bool invalidate_touch_locked(input_fallback_reason reason, bool revoke_profile);
    void close_locked();
    void capture_accepted(const reading_parts& parts,
        bool accept_pad,
        bool accept_guide,
        bool accept_touch,
        bool is_seed,
        std::optional<gamepad_state> projected_pad = std::nullopt);

    mutable std::mutex mutex_;
    std::optional<producer_binding> producer_;
    history_capture history_;
    gamepad_state pad_state_{};
    bool closed_{};
    bool pad_known_{};
    bool guide_known_{};
    bool guide_pressed_{};
    publication_fault fault_{publication_fault::none};
    std::uint64_t pad_epoch_{};
    std::uint64_t guide_epoch_{};
    std::uint64_t touch_epoch_{};
    std::uint64_t pad_source_timestamp_us_{};
    std::uint64_t pad_observation_qpc_{};
    std::optional<input::touch_observation> pad_touch_observation_ = std::nullopt;
    bool pad_touch_observation_accepted_{};
    input::touch_resolver touch_;
    input::chord_state chords_;
    std::unique_ptr<discrete_input_tracker> discrete_input_tracker_;
    system_input::input_sink* system_input_sink_{};
    std::optional<input::pointer_tracker> pointer_tracker_;
    std::optional<input::gyro_tracker> gyro_tracker_;
    std::uint64_t system_connection_{};
    std::uint64_t pointer_generation_{};
    bool touch_enabled_{};
    bool callbacks_suspended_{};
    std::uint64_t last_source_timestamp_us_{};
    std::uint64_t last_observation_qpc_{};
};

} // namespace inputnext::gameinput_detail
