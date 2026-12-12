#pragma once

#include "runtime/system_input/transport.hpp"
#include "runtime/system_input/wire.hpp"

#include <Windows.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace inputnext::system_input::qualification {

inline constexpr std::uint16_t right_arrow_scan{0xe04dU};

[[nodiscard]] inline bool enabled(const wchar_t* name) noexcept {
    std::array<wchar_t, 2U> value{};
    return GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size())) == 1U &&
           value.front() == L'1';
}

class qualification_window final {
public:
    explicit qualification_window(const wchar_t* window_class = L"STATIC") noexcept
        : window_{CreateWindowExW(0U,
              window_class,
              L"InputNext system input qualification",
              WS_OVERLAPPED | WS_CAPTION | WS_VISIBLE,
              CW_USEDEFAULT,
              CW_USEDEFAULT,
              420,
              120,
              nullptr,
              nullptr,
              GetModuleHandleW(nullptr),
              nullptr)} {}

    qualification_window(const qualification_window&) = delete;
    qualification_window& operator=(const qualification_window&) = delete;
    qualification_window(qualification_window&&) = delete;
    qualification_window& operator=(qualification_window&&) = delete;

    ~qualification_window() noexcept {
        if (window_ != nullptr) {
            static_cast<void>(DestroyWindow(window_));
        }
    }

    [[nodiscard]] HWND get() const noexcept { return window_; }

private:
    HWND window_{};
};

inline void send_message(detail::transport& transport, const wire::message& message) {
    wire::frame_buffer bytes{};
    std::size_t size{};
    DWORD error{};
    REQUIRE(wire::encode(message, bytes, size));
    const bool sent = transport.write_frame(bytes, size, nullptr, 250U, error);
    INFO("Windows write error: " << error);
    REQUIRE(sent);
}

enum class expected_event : std::uint16_t {
    grant = 0U,
    ping = 1U,
    down = WM_KEYDOWN,
    up = WM_KEYUP,
    mouse_down = WM_LBUTTONDOWN,
    mouse_up = WM_LBUTTONUP,
    mouse_move = WM_MOUSEMOVE,
    wheel_up = WM_MOUSEWHEEL,
};

[[nodiscard]] inline bool matches_expected_input(const MSG& message,
    const HWND window,
    const expected_event expected,
    const HWND mouse_window) {
    if (message.hwnd == window && (message.message == WM_KEYDOWN || message.message == WM_KEYUP) &&
        message.wParam == VK_RIGHT) {
        const auto flags = static_cast<std::uint32_t>(message.lParam);
        REQUIRE(message.message == static_cast<UINT>(expected));
        REQUIRE(((flags >> 16U) & 0x1ffU) == 0x14dU);
        REQUIRE((flags >> 30U) == (expected == expected_event::up ? 3U : 0U));
        return true;
    }
    if (message.message == WM_LBUTTONDOWN || message.message == WM_LBUTTONDBLCLK ||
        message.message == WM_LBUTTONUP) {
        REQUIRE(message.hwnd == mouse_window);
        const auto event =
            message.message == WM_LBUTTONUP ? expected_event::mouse_up : expected_event::mouse_down;
        REQUIRE(event == expected);
        CHECK((message.wParam & MK_LBUTTON) ==
              (expected == expected_event::mouse_down ? MK_LBUTTON : 0U));
        return true;
    }
    if (message.message == WM_MOUSEWHEEL) {
        REQUIRE(message.hwnd == window);
        REQUIRE(expected == expected_event::wheel_up);
        CHECK(GET_WHEEL_DELTA_WPARAM(message.wParam) == WHEEL_DELTA);
        return true;
    }
    return expected == expected_event::mouse_move && message.message == WM_MOUSEMOVE &&
           message.hwnd == window;
}

// The window belongs to the authenticated parent, so the real companion can grant delivery.
// Pump its queue while maintaining the production pipe lease. All waits have one stage deadline.
[[nodiscard]] inline std::uint64_t wait_for(detail::transport& transport,
    const HWND window,
    const expected_event expected,
    const DWORD timeout_ms,
    const HWND mouse_window = nullptr) {
    const auto deadline = GetTickCount64() + timeout_ms;
    const std::array handles{transport.process_handle(), transport.read_event()};
    while (GetTickCount64() < deadline) {
        REQUIRE(GetForegroundWindow() == window);
        for (MSG message{}; GetTickCount64() < deadline &&
                            PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE) != FALSE;) {
            REQUIRE(message.message != WM_QUIT);
            if (matches_expected_input(message,
                    window,
                    expected,
                    mouse_window == nullptr ? window : mouse_window)) {
                return 0U;
            }
            static_cast<void>(DispatchMessageW(&message));
        }

        std::span<const std::uint8_t> frame;
        DWORD error{};
        if (transport.poll_frame(frame, error)) {
            wire::message message{};
            REQUIRE(wire::decode(frame.data(), frame.size(), message));
            INFO("Companion message: " << static_cast<unsigned>(message.type)
                                       << ", reason: " << message.reason
                                       << ", Windows error: " << message.native_error);
            if (message.type == wire::kind::grant) {
                REQUIRE(expected == expected_event::grant);
                return message.generation;
            }
            REQUIRE(message.type == wire::kind::ping);
            send_message(transport, {.type = wire::kind::pong, .sequence = message.sequence});
            if (expected == expected_event::ping) {
                return 0U;
            }
            continue;
        }
        INFO("Windows read error: " << error);
        REQUIRE(error == WAIT_TIMEOUT);

        const auto now = GetTickCount64();
        if (now < deadline) {
            const auto wake = MsgWaitForMultipleObjectsEx(static_cast<DWORD>(handles.size()),
                handles.data(),
                static_cast<DWORD>(deadline - now),
                QS_ALLINPUT,
                MWMO_INPUTAVAILABLE);
            REQUIRE(wake != WAIT_FAILED);
            REQUIRE(wake != WAIT_OBJECT_0);
        }
    }
    FAIL("Timed out waiting for the companion grant or the test window's input event");
}

inline void send_source(detail::transport& transport, const HWND window, wire::message message) {
    REQUIRE(GetForegroundWindow() == window);
    LARGE_INTEGER now{};
    REQUIRE(QueryPerformanceCounter(&now) != FALSE);
    REQUIRE(now.QuadPart > 0);
    message.connection = 1U;
    message.observation_qpc = static_cast<std::uint64_t>(now.QuadPart);
    send_message(transport, message);
}

} // namespace inputnext::system_input::qualification
