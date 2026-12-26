#pragma once

#include "gestures/types.hpp"
#include "gyro_settings.hpp"
#include "sources.hpp" // IWYU pragma: export
#include "system_bindings.hpp"

#include <inputnext/gamepad_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace inputnext::input {

// Touch inputs are synthetic physical sources. They never enter the public button mask.
enum class touch_source : std::uint8_t { none, left, right, fallback };

struct physical_frame final {
    gamepad_state pad{};
    touch_source touch{touch_source::none};
    // Chord evaluation requires a confirmed click classification or release.
    bool touch_known{};
};

enum class mouse_button : std::uint8_t {
    none = 0,
    left = 1,
    right = 2,
    middle = 3,
    x1 = 4,
    x2 = 5,
};

enum class wheel_direction : std::uint8_t { none, up, down, left, right };

enum class target_kind : std::uint8_t { disabled, button, trigger, keyboard, mouse, wheel };

[[nodiscard]] constexpr bool is_system_target(const target_kind target) noexcept {
    return target == target_kind::keyboard || target == target_kind::mouse ||
           target == target_kind::wheel;
}

struct route final {
    target_kind kind{target_kind::disabled};
    std::optional<gamepad_button> button = std::nullopt;
    bool right_trigger{};
    double threshold{0.5};
    std::uint16_t key{};
    mouse_button mouse{mouse_button::none};
    wheel_direction wheel{wheel_direction::none};

    friend constexpr bool operator==(const route&, const route&) noexcept = default;
};

struct rule_effect final {
    double threshold{0.5};
    button_mask virtual_buttons{};
    std::uint8_t virtual_triggers{};
    std::uint8_t first_action{};
    std::uint8_t action_count{};
    std::optional<std::uint8_t> system_binding_id;

    friend constexpr bool operator==(const rule_effect&, const rule_effect&) noexcept = default;
};

struct chord_rule final {
    rule_effect effect{};
    std::uint32_t members{};

    friend constexpr bool operator==(const chord_rule&, const chord_rule&) noexcept = default;
};

inline constexpr std::size_t gesture_rule_capacity{64U};

struct gesture_rule final {
    gesture_selector selector{};
    rule_effect effect{};

    friend constexpr bool operator==(const gesture_rule&, const gesture_rule&) noexcept = default;
};

inline constexpr std::size_t chord_word_bits = std::numeric_limits<std::uint64_t>::digits;
using chord_rule_bits =
    std::array<std::uint64_t, (compiled_chord_capacity + chord_word_bits - 1U) / chord_word_bits>;

class chord_state final {
public:
    std::uint32_t suppressed{};
    std::uint64_t system_active{};
    std::uint64_t system_released{};

private:
    friend void resolve_chords(const physical_frame& frame,
        const class program& mappings,
        chord_state& state) noexcept;
    friend gamepad_state project(const physical_frame& frame,
        const class program& mappings,
        const chord_state& chord_status) noexcept;

    chord_rule_bits awaiting_break_{};
    chord_rule_bits selected_{};
};

class program_builder;

// A compiled program owns the rule effects and ordered system action catalogue.
class program final {
public:
    program() noexcept;

    [[nodiscard]] static program identity() noexcept;
    [[nodiscard]] static program defaults() noexcept;
    [[nodiscard]] bool has_touch_routes() const noexcept;
    [[nodiscard]] bool has_touch_chords() const noexcept;
    [[nodiscard]] bool has_system_routes() const noexcept;
    [[nodiscard]] bool has_discrete_system_routes() const noexcept;
    [[nodiscard]] bool needs_system_input() const noexcept;
    [[nodiscard]] bool touchpad_cursor_enabled() const noexcept;
    [[nodiscard]] bool touchpad_scroll_enabled() const noexcept;
    [[nodiscard]] bool tap_drag_enabled() const noexcept;
    [[nodiscard]] bool uses_touchpad_contacts() const noexcept;
    [[nodiscard]] bool uses_pointer_input() const noexcept;
    [[nodiscard]] const gesture_motion_settings& swipes() const noexcept;
    [[nodiscard]] const gyro_settings& gyro() const noexcept;
    [[nodiscard]] bool needs_gesture_click_observation() const noexcept;
    [[nodiscard]] bool is_identity() const noexcept;

    [[nodiscard]] bool is_ordinary_identity() const noexcept { return ordinary_identity_; }

    [[nodiscard]] const rule_effect& rule_for(source input) const noexcept {
        const auto index = static_cast<std::size_t>(input);
        return rules_[index < rules_.size() ? index : 0U];
    }

    [[nodiscard]] std::span<const chord_rule> chords() const noexcept {
        return {chords_.data(), chord_count_};
    }

    [[nodiscard]] std::span<const gesture_rule> gestures() const noexcept;

    [[nodiscard]] std::span<const system_binding> system_bindings() const noexcept;
    [[nodiscard]] std::span<const system_action> system_actions() const noexcept;
    [[nodiscard]] std::optional<std::uint8_t> system_binding_id(source input) const noexcept;
    [[nodiscard]] bool has_system_binding(source input) const noexcept;

    friend bool operator==(const program&, const program&) noexcept = default;

private:
    friend class program_builder;

    // Program copies share the immutable rules. Equality still compares their contents.
    struct compiled_gestures final {
        std::shared_ptr<const std::vector<gesture_rule>> rules;

        [[nodiscard]] bool operator==(const compiled_gestures& other) const noexcept;
    };

    std::array<rule_effect, static_cast<std::size_t>(source::count)> rules_{};
    std::array<chord_rule, compiled_chord_capacity> chords_{};
    compiled_gestures gestures_;
    std::array<system_binding, system_binding_capacity> system_bindings_{};
    std::array<system_action, system_action_capacity> system_actions_{};
    std::array<source, physical_source_count> singleton_order_{};
    std::size_t chord_count_{};
    std::size_t system_binding_count_{};
    std::size_t system_action_count_{};
    bool touch_routes_{};
    bool touch_chords_{};
    bool discrete_system_routes_{};
    bool gesture_routes_{};
    bool touchpad_cursor_enabled_{};
    bool touchpad_scroll_enabled_{};
    bool tap_drag_enabled_{};
    gesture_motion_settings swipes_{};
    gyro_settings gyro_{};
    bool identity_{true};
    bool ordinary_identity_{true};
};

class program_builder final {
public:
    explicit program_builder(program base = program::identity()) noexcept;

    // Returns false for an invalid source/destination combination or threshold.
    [[nodiscard]] bool set(source input, route output) noexcept;
    [[nodiscard]] bool set(source input, std::span<const route> outputs) noexcept;
    [[nodiscard]] bool add_chord(std::uint32_t members, route destination) noexcept;
    [[nodiscard]] bool add_chord(std::uint32_t members, std::span<const route> outputs) noexcept;
    [[nodiscard]] bool add_gesture(gesture_selector selector,
        std::span<const route> outputs) noexcept;
    void set_touchpad_cursor_enabled(bool enabled) noexcept;
    void set_touchpad_scroll_enabled(bool enabled) noexcept;
    void set_tap_drag_enabled(bool enabled) noexcept;
    void set_swipe_settings(gesture_motion_settings settings) noexcept;
    void set_gyro(gyro_settings settings) noexcept;
    [[nodiscard]] std::optional<program> build() const noexcept;

private:
    program value_;
    std::vector<gesture_rule> gestures_;
    bool valid_{true};
    [[nodiscard]] bool replace_actions(rule_effect& effect,
        std::span<const route> outputs,
        bool customizable_threshold,
        std::optional<std::size_t> singleton_index = std::nullopt) noexcept;
    void erase_actions(std::uint8_t first, std::uint8_t count) noexcept;
    [[nodiscard]] bool append_binding(program& result,
        rule_effect& effect,
        system_binding_kind kind,
        bool touch_dependent) const noexcept;
    [[nodiscard]] bool compile_chord_bindings(program& result) const noexcept;
    [[nodiscard]] bool compile_singleton_bindings(program& result) const noexcept;
    [[nodiscard]] bool compile_gesture_bindings(program& result) const noexcept;
    static void update_route_flags(program& result) noexcept;
    static void update_identity_flags(program& result) noexcept;
};

// Projects one frame using the state already resolved for this program.
[[nodiscard]] gamepad_state project(const physical_frame& frame,
    const program& mappings,
    const chord_state& chord_status) noexcept;

// Resolves chord edges and conflicts for one committed physical reading.
void resolve_chords(const physical_frame& frame,
    const program& mappings,
    chord_state& state) noexcept;

// Reports whether every configured chord member has a confirmed neutral reading.
[[nodiscard]] bool chords_neutral(const physical_frame& frame, const program& mappings) noexcept;

// Returns a binding-ID mask for system chords known incomplete in this physical reading.
[[nodiscard]] std::uint64_t chord_system_released(const physical_frame& frame,
    const program& mappings) noexcept;

// Evaluates the physical contribution consumed by any system-input route.
[[nodiscard]] bool
system_source_active(const physical_frame& frame, source input, const program& mappings) noexcept;

} // namespace inputnext::input
