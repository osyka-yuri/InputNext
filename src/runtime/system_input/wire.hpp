#pragma once

#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace inputnext::system_input::wire {

inline constexpr std::size_t header_size{64U};
inline constexpr std::size_t max_frame_size{4096U};
inline constexpr std::int32_t maximum_move_delta{1920};
inline constexpr std::int16_t maximum_scroll_steps{273};

inline constexpr std::uint32_t reason_bootstrap{1U};
inline constexpr std::uint32_t reason_busy{2U};
inline constexpr std::uint32_t reason_abandoned_mutex{3U};
inline constexpr std::uint32_t reason_protocol{4U};
inline constexpr std::uint32_t reason_delivery{5U};

enum class kind : std::uint8_t {
    invalid = 0U,
    hello = 1U,
    ready = 2U,
    error = 3U,
    ping = 4U,
    pong = 5U,
    grant = 6U,
    revoke = 7U,
    baseline = 8U,
    observation = 9U,
    retire = 10U,
    reset = 11U,
    close = 12U,
    pointer_ready = 13U,
    pointer_lost = 14U,
    move = 15U,
    scroll = 16U,
    drag = 17U,
};

using input::system_action;
using input::system_action_kind;
using input::system_binding;
using input::system_binding_kind;

struct catalogue final {
    std::array<system_binding, input::system_binding_capacity> bindings{};
    std::array<system_action, input::system_action_capacity> actions{};
    std::uint8_t binding_count{};
    std::uint8_t action_count{};
    bool pointer_enabled{};
    bool scroll_enabled{};
    bool drag_enabled{};
};

struct catalogue_masks final {
    std::uint64_t held{};
    std::uint64_t wheel_only{};
    bool contacts{};
};

// Checks the complete installed catalogue before any range or bit index is used.
[[nodiscard]] std::optional<catalogue_masks> inspect(const catalogue& value) noexcept;

struct handshake final {
    kind type{kind::invalid};
    std::array<std::uint8_t, 16U> nonce{};
    catalogue configuration{};
};

struct message final {
    kind type{kind::invalid};
    std::uint64_t generation{};
    std::uint64_t sequence{};
    std::uint64_t connection{};
    std::uint64_t observation_qpc{};
    std::uint32_t reason{};
    std::uint32_t native_error{};
    held_update held{};
    std::uint64_t active{};
    std::uint64_t wheel_edges{};
    system_binding_kind gesture{};
    std::int32_t dx{};
    std::int32_t dy{};
    std::uint64_t tap_token{};
    std::int16_t scroll_steps{};
    wheel_axis axis{};
    drag_phase drag{};

    friend constexpr bool operator==(const message&, const message&) noexcept = default;
};

using frame_buffer = std::array<std::uint8_t, max_frame_size>;

// Both encoders leave output beyond the returned size untouched.
[[nodiscard]] bool encode(const message& value, frame_buffer& output, std::size_t& size) noexcept;
[[nodiscard]] bool encode(const handshake& value, frame_buffer& output, std::size_t& size) noexcept;

// Validates a complete fixed header and returns the bounded declared payload size.
[[nodiscard]] bool
payload_size(const std::uint8_t* header, std::size_t header_length, std::size_t& size) noexcept;

[[nodiscard]] bool decode(const std::uint8_t* bytes, std::size_t length, message& output) noexcept;
[[nodiscard]] bool
decode(const std::uint8_t* bytes, std::size_t length, handshake& output) noexcept;

[[nodiscard]] bool ready_matches_hello(const handshake& hello, const handshake& ready) noexcept;

} // namespace inputnext::system_input::wire
