#pragma once

#include "gameinput/core/keyboard_tracker.hpp"
#include "gameinput/history/history_capture.hpp"
#include "gameinput/reading_parts.hpp"
#include "input/keyboard_events.hpp"
#include <inputnext/error.hpp>
#include <inputnext/gamepad_state.hpp>
#include <inputnext/input_binding.hpp>
#include <inputnext/source_lifetime.hpp>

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

// Narrow constructor seam for exercising terminal epoch exhaustion.
struct publication_epoch_seed final {
    std::uint64_t pad_epoch{};
    std::uint64_t guide_epoch{};
    std::uint64_t touch_epoch{};
};

enum class publication_outcome : std::uint8_t {
    published,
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
        input::program mappings = input::program::identity(),
        native_input_profile profile = {},
        keyboard::input_sink* keyboard = nullptr) noexcept;

    [[nodiscard]] bind_outcome bind(producer_binding binding);
    [[nodiscard]] seed_ticket before_seed() const;
    void set_keyboard_connection(std::uint64_t connection) noexcept;
    [[nodiscard]] bool has_keyboard_tracker() const noexcept;
    [[nodiscard]] std::uint64_t keyboard_generation() const noexcept;
    [[nodiscard]] bool begin_keyboard_generation(keyboard_generation_seed seed) noexcept;
    [[nodiscard]] bool keyboard_baseline_established() const noexcept;
    void revoke_keyboard_generation() noexcept;
    [[nodiscard]] keyboard_seed_ticket before_keyboard_seed() const noexcept;
    void seed_keyboard(keyboard_seed_ticket ticket, const reading_parts& parts) noexcept;
    [[nodiscard]] publication_outcome on_callback(const reading_parts& parts);
    [[nodiscard]] publication_outcome on_seed(seed_ticket ticket,
        const reading_parts& parts,
        keyboard_seed_ticket keyboard_ticket = {});
    [[nodiscard]] history_capture& history() noexcept;
    void set_callback_coverage(bool active);
    void close();
    [[nodiscard]] source_status status() const;

private:
    [[nodiscard]] publication_outcome apply(const reading_parts& parts,
        seed_ticket ticket,
        bool is_seed,
        keyboard_seed_ticket keyboard_ticket = {});
    [[nodiscard]] bool
    advance_callback_epochs(bool accept_pad, bool accept_guide, bool accept_touch) noexcept;
    void commit_lanes(const reading_parts& parts, bool accept_pad, bool accept_guide) noexcept;
    [[nodiscard]] publication_outcome publish_selected(const reading_parts& parts,
        bool accept_pad,
        bool accept_guide,
        bool accept_touch,
        bool is_seed,
        keyboard_seed_ticket keyboard_ticket);
    [[nodiscard]] publication_outcome map_publication_failure(error failure) noexcept;
    [[nodiscard]] bool invalidate_touch_locked(input_fallback_reason reason, bool revoke_profile);
    void close_locked();
    void capture_accepted(const reading_parts& parts,
        bool accept_pad,
        bool accept_guide,
        bool accept_touch,
        bool is_seed);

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
    std::unique_ptr<keyboard_tracker> keyboard_tracker_;
    bool touch_enabled_{};
    bool touch_suspended_{};
    std::uint64_t last_source_timestamp_us_{};
    std::uint64_t last_observation_qpc_{};
};

} // namespace inputnext::gameinput_detail
