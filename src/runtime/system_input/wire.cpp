#include "wire.hpp"

#include "input/keyboard_key.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace inputnext::keyboard::wire {
namespace {

constexpr std::uint16_t protocol_version{1U};
constexpr std::size_t empty_payload_size{};
constexpr std::size_t error_payload_size{8U};
constexpr std::size_t connection_payload_size{8U};
constexpr std::size_t source_payload_size{20U};
constexpr std::uint32_t source_mask{(1U << route_count) - 1U};

[[nodiscard]] constexpr std::uint16_t get_u16(const std::uint8_t* bytes,
    const std::size_t offset) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[offset]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 1U]) << 8U));
}

[[nodiscard]] constexpr std::uint32_t get_u32(const std::uint8_t* bytes,
    const std::size_t offset) noexcept {
    std::uint32_t value{};
    for (std::size_t index{}; index < sizeof(value); ++index) {
        value |= static_cast<std::uint32_t>(bytes[offset + index]) << (index * 8U);
    }
    return value;
}

[[nodiscard]] constexpr std::uint64_t get_u64(const std::uint8_t* bytes,
    const std::size_t offset) noexcept {
    std::uint64_t value{};
    for (std::size_t index{}; index < sizeof(value); ++index) {
        value |= static_cast<std::uint64_t>(bytes[offset + index]) << (index * 8U);
    }
    return value;
}

constexpr void
put_u16(std::uint8_t* bytes, const std::size_t offset, const std::uint16_t value) noexcept {
    for (std::size_t index{}; index < sizeof(value); ++index) {
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8U));
    }
}

constexpr void
put_u32(std::uint8_t* bytes, const std::size_t offset, const std::uint32_t value) noexcept {
    for (std::size_t index{}; index < sizeof(value); ++index) {
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8U));
    }
}

constexpr void
put_u64(std::uint8_t* bytes, const std::size_t offset, const std::uint64_t value) noexcept {
    for (std::size_t index{}; index < sizeof(value); ++index) {
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8U));
    }
}

[[nodiscard]] constexpr bool
all_zero(const std::uint8_t* bytes, const std::size_t first, const std::size_t last) noexcept {
    for (auto index = first; index < last; ++index) {
        if (bytes[index] != 0U) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool zero_nonce(const message& value) noexcept {
    return value.nonce == std::array<std::uint8_t, 16U>{};
}

[[nodiscard]] constexpr std::size_t expected_payload(const kind type) noexcept {
    switch (type) {
    case kind::invalid:
        return max_frame_size;
    case kind::hello:
        return hello_payload_size;
    case kind::ready:
        return 16U;
    case kind::error:
        return error_payload_size;
    case kind::ping:
    case kind::pong:
    case kind::grant:
    case kind::revoke:
    case kind::reset:
    case kind::close:
        return empty_payload_size;
    case kind::baseline:
    case kind::activity:
        return source_payload_size;
    case kind::retire:
    case kind::touch_lost:
        return connection_payload_size;
    }
    return max_frame_size;
}

[[nodiscard]] constexpr bool valid_kind(const std::uint16_t value) noexcept {
    return value >= static_cast<std::uint16_t>(kind::hello) &&
           value <= static_cast<std::uint16_t>(kind::touch_lost);
}

[[nodiscard]] bool canonical(const message& value) noexcept {
    switch (value.type) {
    case kind::invalid:
        return false;
    case kind::hello:
        if (value.generation != 0U || value.sequence != 0U || value.connection != 0U ||
            value.observation_qpc != 0U || value.active_mask != 0U || value.reason != 0U ||
            value.native_error != 0U) {
            return false;
        }
        return std::ranges::all_of(value.routes,
            [](const std::uint16_t key) { return key == 0U || input::valid_keyboard_key(key); });
    case kind::ready:
        return value.generation == 0U && value.sequence == 0U && value.connection == 0U &&
               value.observation_qpc == 0U && value.active_mask == 0U && value.reason == 0U &&
               value.native_error == 0U && value.routes == std::array<std::uint16_t, route_count>{};
    case kind::error:
        // Wire v1 accepts the retired reason 4.
        return value.generation == 0U && value.sequence == 0U && value.connection == 0U &&
               value.observation_qpc == 0U && value.active_mask == 0U &&
               value.reason >= reason_bootstrap && value.reason <= reason_delivery &&
               value.routes == std::array<std::uint16_t, route_count>{} && zero_nonce(value);
    case kind::ping:
    case kind::pong:
        return value.generation == 0U && value.sequence > 0U && value.connection == 0U &&
               value.observation_qpc == 0U && value.active_mask == 0U && value.reason == 0U &&
               value.native_error == 0U &&
               value.routes == std::array<std::uint16_t, route_count>{} && zero_nonce(value);
    case kind::grant:
    case kind::revoke:
    case kind::reset:
        return value.generation > 0U && value.sequence == 0U && value.connection == 0U &&
               value.observation_qpc == 0U && value.active_mask == 0U && value.reason == 0U &&
               value.native_error == 0U &&
               value.routes == std::array<std::uint16_t, route_count>{} && zero_nonce(value);
    case kind::baseline:
        return value.generation > 0U && value.sequence > 0U && value.connection > 0U &&
               value.observation_qpc > 0U && value.active_mask == 0U && value.reason == 0U &&
               value.native_error == 0U &&
               value.routes == std::array<std::uint16_t, route_count>{} && zero_nonce(value);
    case kind::activity:
        return value.generation > 0U && value.sequence > 0U && value.connection > 0U &&
               value.observation_qpc > 0U && (value.active_mask & ~source_mask) == 0U &&
               value.reason == 0U && value.native_error == 0U &&
               value.routes == std::array<std::uint16_t, route_count>{} && zero_nonce(value);
    case kind::retire:
        return value.generation > 0U && value.sequence > 0U && value.connection > 0U &&
               value.observation_qpc == 0U && value.active_mask == 0U && value.reason == 0U &&
               value.native_error == 0U &&
               value.routes == std::array<std::uint16_t, route_count>{} && zero_nonce(value);
    case kind::touch_lost:
        return value.generation > 0U && value.sequence > 0U && value.connection > 0U &&
               value.observation_qpc == 0U && value.active_mask == 0U && value.reason == 0U &&
               value.native_error == 0U &&
               value.routes == std::array<std::uint16_t, route_count>{} && zero_nonce(value);
    case kind::close:
        return value.generation == 0U && value.sequence == 0U && value.connection == 0U &&
               value.observation_qpc == 0U && value.active_mask == 0U && value.reason == 0U &&
               value.native_error == 0U &&
               value.routes == std::array<std::uint16_t, route_count>{} && zero_nonce(value);
    }
    return false;
}

} // namespace

bool encode(const message& value, frame_buffer& output, std::size_t& size) noexcept {
    if (!canonical(value)) {
        return false;
    }
    const auto payload = expected_payload(value.type);
    if (payload > max_frame_size - header_size) {
        return false;
    }
    size = header_size + payload;
    std::fill_n(output.begin(), static_cast<std::ptrdiff_t>(size), std::uint8_t{});
    output[0] = static_cast<std::uint8_t>('I');
    output[1] = static_cast<std::uint8_t>('N');
    output[2] = static_cast<std::uint8_t>('K');
    output[3] = static_cast<std::uint8_t>('B');
    put_u16(output.data(), 4U, protocol_version);
    put_u16(output.data(), 6U, static_cast<std::uint16_t>(value.type));
    put_u32(output.data(), 8U, static_cast<std::uint32_t>(payload));
    put_u64(output.data(), 16U, value.generation);
    put_u64(output.data(), 24U, value.sequence);

    auto* body = output.data() + header_size;
    switch (value.type) {
    case kind::invalid:
        return false;
    case kind::hello:
        std::ranges::copy(value.nonce, body);
        for (std::size_t index{}; index < value.routes.size(); ++index) {
            put_u16(body, 16U + (index * sizeof(std::uint16_t)), value.routes[index]);
        }
        break;
    case kind::ready:
        std::ranges::copy(value.nonce, body);
        break;
    case kind::error:
        put_u32(body, 0U, value.reason);
        put_u32(body, 4U, value.native_error);
        break;
    case kind::baseline:
    case kind::activity:
        put_u64(body, 0U, value.connection);
        put_u64(body, 8U, value.observation_qpc);
        put_u32(body, 16U, value.active_mask);
        break;
    case kind::retire:
    case kind::touch_lost:
        put_u64(body, 0U, value.connection);
        break;
    case kind::ping:
    case kind::pong:
    case kind::grant:
    case kind::revoke:
    case kind::reset:
    case kind::close:
        break;
    }
    return true;
}

bool payload_size(const std::uint8_t* header,
    const std::size_t header_length,
    std::size_t& size) noexcept {
    if (header == nullptr || header_length != header_size) {
        return false;
    }
    constexpr std::array<std::uint8_t, 4U> magic{'I', 'N', 'K', 'B'};
    if (!std::equal(magic.begin(), magic.end(), header)) {
        return false;
    }
    if (get_u16(header, 4U) != protocol_version || !all_zero(header, 12U, 16U) ||
        !all_zero(header, 32U, header_size)) {
        return false;
    }
    const auto raw_kind = get_u16(header, 6U);
    if (!valid_kind(raw_kind)) {
        return false;
    }
    const auto expected = expected_payload(static_cast<kind>(raw_kind));
    const auto declared = static_cast<std::size_t>(get_u32(header, 8U));
    if (declared > max_frame_size - header_size || declared != expected) {
        return false;
    }
    size = declared;
    return true;
}

bool decode(const std::uint8_t* bytes, const std::size_t length, message& output) noexcept {
    if (bytes == nullptr || length < header_size || length > max_frame_size) {
        return false;
    }
    std::size_t payload{};
    if (!payload_size(bytes, header_size, payload) || length != header_size + payload) {
        return false;
    }

    message decoded{};
    decoded.type = static_cast<kind>(get_u16(bytes, 6U));
    decoded.generation = get_u64(bytes, 16U);
    decoded.sequence = get_u64(bytes, 24U);
    const auto* body = bytes + header_size;
    switch (decoded.type) {
    case kind::invalid:
        return false;
    case kind::hello:
        std::copy_n(body, decoded.nonce.size(), decoded.nonce.begin());
        for (std::size_t index{}; index < decoded.routes.size(); ++index) {
            decoded.routes[index] = get_u16(body, 16U + (index * sizeof(std::uint16_t)));
        }
        break;
    case kind::ready:
        std::copy_n(body, decoded.nonce.size(), decoded.nonce.begin());
        break;
    case kind::error:
        decoded.reason = get_u32(body, 0U);
        decoded.native_error = get_u32(body, 4U);
        break;
    case kind::baseline:
    case kind::activity:
        decoded.connection = get_u64(body, 0U);
        decoded.observation_qpc = get_u64(body, 8U);
        decoded.active_mask = get_u32(body, 16U);
        break;
    case kind::retire:
    case kind::touch_lost:
        decoded.connection = get_u64(body, 0U);
        break;
    case kind::ping:
    case kind::pong:
    case kind::grant:
    case kind::revoke:
    case kind::reset:
    case kind::close:
        break;
    }
    if (!canonical(decoded)) {
        return false;
    }
    output = decoded;
    return true;
}

} // namespace inputnext::keyboard::wire
