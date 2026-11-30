#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace inputnext::keyboard::wire {

inline constexpr std::size_t header_size = 64U;
inline constexpr std::size_t max_frame_size = 4096U;
inline constexpr std::size_t route_count = 19U;
inline constexpr std::size_t hello_payload_size = 54U;

inline constexpr std::uint32_t reason_bootstrap = 1U;
inline constexpr std::uint32_t reason_busy = 2U;
inline constexpr std::uint32_t reason_abandoned_mutex = 3U;
inline constexpr std::uint32_t reason_protocol = 5U;
inline constexpr std::uint32_t reason_delivery = 6U;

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
    activity = 9U,
    retire = 10U,
    reset = 11U,
    close = 12U,
    touch_lost = 13U,
};

struct message final {
    kind type{kind::invalid};
    std::uint64_t generation{};
    std::uint64_t sequence{};
    std::uint64_t connection{};
    std::uint64_t observation_qpc{};
    std::uint32_t active_mask{};
    std::uint32_t reason{};
    std::uint32_t native_error{};
    std::array<std::uint8_t, 16U> nonce{};
    std::array<std::uint16_t, route_count> routes{};
};

using frame_buffer = std::array<std::uint8_t, max_frame_size>;

// Encodes a canonical message without allocation. Output beyond `size` is untouched.
[[nodiscard]] bool encode(const message& value, frame_buffer& output, std::size_t& size) noexcept;

// Validates a complete fixed header and returns its exact canonical payload size.
[[nodiscard]] bool
payload_size(const std::uint8_t* header, std::size_t header_length, std::size_t& size) noexcept;

// Decodes exactly one bounded frame and rejects every noncanonical field.
[[nodiscard]] bool decode(const std::uint8_t* bytes, std::size_t length, message& output) noexcept;

} // namespace inputnext::keyboard::wire
