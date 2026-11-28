#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace inputnext::input {
namespace detail {

struct keyboard_key_entry final {
    std::string_view name;
    std::uint16_t code;
};

inline constexpr auto keyboard_key_catalogue = std::to_array<keyboard_key_entry>({
    {.name = "escape", .code = 0x01U},
    {.name = "1", .code = 0x02U},
    {.name = "2", .code = 0x03U},
    {.name = "3", .code = 0x04U},
    {.name = "4", .code = 0x05U},
    {.name = "5", .code = 0x06U},
    {.name = "6", .code = 0x07U},
    {.name = "7", .code = 0x08U},
    {.name = "8", .code = 0x09U},
    {.name = "9", .code = 0x0aU},
    {.name = "0", .code = 0x0bU},
    {.name = "minus", .code = 0x0cU},
    {.name = "equals", .code = 0x0dU},
    {.name = "backspace", .code = 0x0eU},
    {.name = "tab", .code = 0x0fU},
    {.name = "q", .code = 0x10U},
    {.name = "w", .code = 0x11U},
    {.name = "e", .code = 0x12U},
    {.name = "r", .code = 0x13U},
    {.name = "t", .code = 0x14U},
    {.name = "y", .code = 0x15U},
    {.name = "u", .code = 0x16U},
    {.name = "i", .code = 0x17U},
    {.name = "o", .code = 0x18U},
    {.name = "p", .code = 0x19U},
    {.name = "left_bracket", .code = 0x1aU},
    {.name = "right_bracket", .code = 0x1bU},
    {.name = "enter", .code = 0x1cU},
    {.name = "left_ctrl", .code = 0x1dU},
    {.name = "a", .code = 0x1eU},
    {.name = "s", .code = 0x1fU},
    {.name = "d", .code = 0x20U},
    {.name = "f", .code = 0x21U},
    {.name = "g", .code = 0x22U},
    {.name = "h", .code = 0x23U},
    {.name = "j", .code = 0x24U},
    {.name = "k", .code = 0x25U},
    {.name = "l", .code = 0x26U},
    {.name = "semicolon", .code = 0x27U},
    {.name = "apostrophe", .code = 0x28U},
    {.name = "grave", .code = 0x29U},
    {.name = "left_shift", .code = 0x2aU},
    {.name = "backslash", .code = 0x2bU},
    {.name = "z", .code = 0x2cU},
    {.name = "x", .code = 0x2dU},
    {.name = "c", .code = 0x2eU},
    {.name = "v", .code = 0x2fU},
    {.name = "b", .code = 0x30U},
    {.name = "n", .code = 0x31U},
    {.name = "m", .code = 0x32U},
    {.name = "comma", .code = 0x33U},
    {.name = "period", .code = 0x34U},
    {.name = "slash", .code = 0x35U},
    {.name = "right_shift", .code = 0x36U},
    {.name = "numpad_multiply", .code = 0x37U},
    {.name = "left_alt", .code = 0x38U},
    {.name = "space", .code = 0x39U},
    {.name = "caps_lock", .code = 0x3aU},
    {.name = "f1", .code = 0x3bU},
    {.name = "f2", .code = 0x3cU},
    {.name = "f3", .code = 0x3dU},
    {.name = "f4", .code = 0x3eU},
    {.name = "f5", .code = 0x3fU},
    {.name = "f6", .code = 0x40U},
    {.name = "f7", .code = 0x41U},
    {.name = "f8", .code = 0x42U},
    {.name = "f9", .code = 0x43U},
    {.name = "f10", .code = 0x44U},
    {.name = "num_lock", .code = 0x45U},
    {.name = "scroll_lock", .code = 0x46U},
    {.name = "numpad_7", .code = 0x47U},
    {.name = "numpad_8", .code = 0x48U},
    {.name = "numpad_9", .code = 0x49U},
    {.name = "numpad_subtract", .code = 0x4aU},
    {.name = "numpad_4", .code = 0x4bU},
    {.name = "numpad_5", .code = 0x4cU},
    {.name = "numpad_6", .code = 0x4dU},
    {.name = "numpad_add", .code = 0x4eU},
    {.name = "numpad_1", .code = 0x4fU},
    {.name = "numpad_2", .code = 0x50U},
    {.name = "numpad_3", .code = 0x51U},
    {.name = "numpad_0", .code = 0x52U},
    {.name = "numpad_decimal", .code = 0x53U},
    {.name = "f11", .code = 0x57U},
    {.name = "f12", .code = 0x58U},
    {.name = "numpad_enter", .code = 0xe01cU},
    {.name = "right_ctrl", .code = 0xe01dU},
    {.name = "numpad_divide", .code = 0xe035U},
    {.name = "right_alt", .code = 0xe038U},
    {.name = "home", .code = 0xe047U},
    {.name = "up", .code = 0xe048U},
    {.name = "page_up", .code = 0xe049U},
    {.name = "left", .code = 0xe04bU},
    {.name = "right", .code = 0xe04dU},
    {.name = "end", .code = 0xe04fU},
    {.name = "down", .code = 0xe050U},
    {.name = "page_down", .code = 0xe051U},
    {.name = "insert", .code = 0xe052U},
    {.name = "delete", .code = 0xe053U},
});

} // namespace detail

// IDs are Set-1 scan bytes, with 0xE000 marking an E0-prefixed key. Zero is reserved for absent.
[[nodiscard]] constexpr std::optional<std::uint16_t> parse_keyboard_key(
    const std::string_view name) noexcept {
    for (const auto& entry : detail::keyboard_key_catalogue) {
        if (entry.name == name) {
            return entry.code;
        }
    }
    return std::nullopt;
}

[[nodiscard]] constexpr bool valid_keyboard_key(const std::uint16_t code) noexcept {
    return std::ranges::any_of(detail::keyboard_key_catalogue,
        [code](const detail::keyboard_key_entry& entry) { return entry.code == code; });
}

} // namespace inputnext::input
