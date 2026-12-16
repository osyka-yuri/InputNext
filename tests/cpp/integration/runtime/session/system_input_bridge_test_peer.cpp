#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"
#include "runtime/system_input/pipe_name.hpp"
#include "runtime/system_input/wire.hpp"

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace {

using namespace inputnext::system_input;
using wire::kind;
using wire::message;

[[nodiscard]] bool receive(const HANDLE pipe, std::span<std::uint8_t> bytes) noexcept {
    while (!bytes.empty()) {
        DWORD count{};
        if (ReadFile(pipe, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ==
                FALSE ||
            count == 0U) {
            return false;
        }
        bytes = bytes.subspan(count);
    }
    return true;
}

template <typename Frame>
[[nodiscard]] bool read_frame(const HANDLE pipe, Frame& value) noexcept {
    wire::frame_buffer bytes{};
    std::size_t payload{};
    return receive(pipe, std::span{bytes}.first(wire::header_size)) &&
           wire::payload_size(bytes.data(), wire::header_size, payload) &&
           payload <= bytes.size() - wire::header_size &&
           receive(pipe, std::span{bytes}.subspan(wire::header_size, payload)) &&
           wire::decode(bytes.data(), wire::header_size + payload, value);
}

template <typename Frame>
[[nodiscard]] bool send_frame(const HANDLE pipe, const Frame& value) noexcept {
    wire::frame_buffer bytes{};
    std::size_t size{};
    DWORD count{};
    return wire::encode(value, bytes, size) &&
           WriteFile(pipe, bytes.data(), static_cast<DWORD>(size), &count, nullptr) != FALSE &&
           count == size;
}

// Check exactly what crossed the production pipe. Only acknowledge the release if the
// intermediate tap kept its own timestamp and the expired pulse never reached the pipe.
[[nodiscard]] bool check_observations(const HANDLE pipe) noexcept {
    LARGE_INTEGER frequency{};
    if (QueryPerformanceFrequency(&frequency) == FALSE || frequency.QuadPart <= 0) {
        return false;
    }
    const auto delay = (static_cast<std::uint64_t>(frequency.QuadPart) * 212U) / 1000U;
    message press{};
    message tap{};
    message release{};
    if (!read_frame(pipe, press) || !read_frame(pipe, tap) || !read_frame(pipe, release)) {
        return false;
    }
    return press == message{.type = kind::observation,
                        .generation = 7U,
                        .sequence = 1U,
                        .connection = 1U,
                        .observation_qpc = press.observation_qpc,
                        .held = held_update::replace,
                        .active = 1U} &&
           tap == message{.type = kind::observation,
                      .generation = 7U,
                      .sequence = 2U,
                      .connection = 1U,
                      .observation_qpc = press.observation_qpc - delay,
                      .gesture = inputnext::input::system_binding_kind::tap,
                      .tap_token = 12U} &&
           release == message{.type = kind::observation,
                          .generation = 7U,
                          .sequence = 3U,
                          .connection = 1U,
                          .observation_qpc = press.observation_qpc,
                          .held = held_update::replace};
}

[[nodiscard]] bool exercise_bridge(const HANDLE pipe) noexcept {
    wire::handshake hello{};
    if (!read_frame(pipe, hello) || hello.type != kind::hello ||
        hello.configuration.binding_count != 2U ||
        hello.configuration.bindings[1U].kind != inputnext::input::system_binding_kind::tap) {
        return false;
    }
    hello.type = kind::ready;
    if (!send_frame(pipe, hello) ||
        !send_frame(pipe, message{.type = kind::grant, .generation = 7U}) ||
        !check_observations(pipe) ||
        !send_frame(pipe, message{.type = kind::grant, .generation = 8U})) {
        return false;
    }
    // The bridge owns the child lifetime. Stay connected until it closes or cancels.
    message closing{};
    return read_frame(pipe, closing);
}

} // namespace

int wmain(const int count, wchar_t** const arguments) try {
    if (count != 5) {
        return 1;
    }
    const auto id = inputnext::system_input::detail::parse_pipe_name(arguments[1]);
    if (!id) {
        return 1;
    }
    const auto name = inputnext::system_input::detail::pipe_name(*id);
    const HANDLE pipe = CreateFileW(name.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0U,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        return 2;
    }
    const bool success = exercise_bridge(pipe);
    static_cast<void>(CloseHandle(pipe));
    return success ? 0 : 3;
} catch (...) {
    return 4;
}
