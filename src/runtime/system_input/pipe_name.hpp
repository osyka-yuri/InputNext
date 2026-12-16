#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace inputnext::system_input::detail {

using pipe_id = std::array<std::uint8_t, 16U>;
inline constexpr std::wstring_view pipe_prefix{LR"(\\.\pipe\InputNext.Delivery.)"};
inline constexpr std::wstring_view hex_digits{L"0123456789abcdef"};

[[nodiscard]] inline std::wstring hex_lower(const std::span<const std::uint8_t> bytes) {
    std::wstring result;
    result.reserve(bytes.size() * 2U);
    for (const std::size_t byte : bytes) {
        result.push_back(hex_digits[byte >> 4U]);
        result.push_back(hex_digits[byte & 0x0fU]);
    }
    return result;
}

[[nodiscard]] inline std::wstring pipe_name(const pipe_id& id) {
    return std::wstring{pipe_prefix} + hex_lower(id);
}

[[nodiscard]] constexpr std::optional<pipe_id> parse_pipe_name(std::wstring_view name) noexcept {
    pipe_id id{};
    if (name.size() != pipe_prefix.size() + (id.size() * 2U) || !name.starts_with(pipe_prefix)) {
        return std::nullopt;
    }
    name.remove_prefix(pipe_prefix.size());
    for (std::size_t index{}; index < id.size(); ++index) {
        const auto high = hex_digits.find(name[index * 2U]);
        const auto low = hex_digits.find(name[(index * 2U) + 1U]);
        if (high == std::wstring_view::npos || low == std::wstring_view::npos) {
            return std::nullopt;
        }
        id[index] = static_cast<std::uint8_t>((high << 4U) | low);
    }
    return id;
}

} // namespace inputnext::system_input::detail
