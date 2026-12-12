#include "input/system_input_events.hpp"
#include "runtime/system_input/transport.hpp"
#include "runtime/system_input/wire.hpp"
#include "system_input_qualification_support.hpp"

#include <Windows.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace inputnext::system_input {
namespace {

constexpr DWORD message_timeout_ms{2'000U};

class companion_cleanup final {
public:
    explicit companion_cleanup(detail::transport& transport) noexcept : transport_{transport} {}

    companion_cleanup(const companion_cleanup&) = delete;
    companion_cleanup& operator=(const companion_cleanup&) = delete;
    companion_cleanup(companion_cleanup&&) = delete;
    companion_cleanup& operator=(companion_cleanup&&) = delete;

    ~companion_cleanup() noexcept {
        transport_.close();
        if (process_ != nullptr) {
            static_cast<void>(WaitForSingleObject(process_, message_timeout_ms));
            static_cast<void>(CloseHandle(process_));
        }
    }

    [[nodiscard]] bool retain_process() noexcept {
        return DuplicateHandle(GetCurrentProcess(),
                   transport_.process_handle(),
                   GetCurrentProcess(),
                   &process_,
                   SYNCHRONIZE,
                   FALSE,
                   0U) != FALSE;
    }

private:
    detail::transport& transport_;
    HANDLE process_{};
};

class cursor_restore final {
public:
    cursor_restore() { REQUIRE(GetCursorPos(&position_) != FALSE); }

    cursor_restore(const cursor_restore&) = delete;
    cursor_restore& operator=(const cursor_restore&) = delete;
    cursor_restore(cursor_restore&&) = delete;
    cursor_restore& operator=(cursor_restore&&) = delete;

    ~cursor_restore() noexcept { static_cast<void>(SetCursorPos(position_.x, position_.y)); }

private:
    POINT position_{};
};

void require_isolated_session() {
    if (!qualification::enabled(L"INPUTNEXT_SYSTEM_INPUT_QUALIFICATION_ISOLATED")) {
        SKIP("Run only in a dedicated Windows VM or isolated test session. See "
             "docs/development.md.");
    }
}

void focus_window(const HWND window) {
    REQUIRE(window != nullptr);
    static_cast<void>(SetForegroundWindow(window));
    static_cast<void>(SetFocus(window));
    INFO("Run the test directly from the foreground shell in the isolated session");
    REQUIRE(GetForegroundWindow() == window);
    REQUIRE(GetFocus() == window);
}

void position_cursor_in_client(const HWND window) {
    RECT client{};
    REQUIRE(GetClientRect(window, &client) != FALSE);
    POINT point{.x = client.right / 2L, .y = client.bottom / 2L};
    REQUIRE(ClientToScreen(window, &point) != FALSE);
    REQUIRE(WindowFromPoint(point) == window);
    REQUIRE(SetCursorPos(point.x, point.y) != FALSE);
}

[[nodiscard]] std::uint64_t begin_delivery(detail::transport& transport,
    companion_cleanup& cleanup,
    const HWND window,
    wire::handshake hello) {
    hello.nonce.fill(0x6bU);
    detail::transport_failure failure{};
    const bool connected = detail::transport::launch_and_connect(
        std::filesystem::path{INPUTNEXT_SYSTEM_INPUT_TEST_EXECUTABLE},
        hello,
        nullptr,
        transport,
        failure);
    INFO("Launch reason: " << failure.reason << ", Windows error: " << failure.native_error);
    REQUIRE(connected);
    REQUIRE(cleanup.retain_process());

    const auto generation = qualification::wait_for(transport,
        window,
        qualification::expected_event::grant,
        message_timeout_ms);
    REQUIRE(generation > 0U);
    qualification::send_source(transport,
        window,
        {.type = wire::kind::baseline, .generation = generation, .sequence = 1U});
    return generation;
}

void close_delivery(detail::transport& transport) {
    qualification::send_message(transport, {.type = wire::kind::close});
    REQUIRE(WaitForSingleObject(transport.process_handle(), message_timeout_ms) == WAIT_OBJECT_0);
    DWORD exit_code{};
    REQUIRE(GetExitCodeProcess(transport.process_handle(), &exit_code) != FALSE);
    CHECK(exit_code == 0U);
}

void qualify_binding(const wire::system_action action,
    const qualification::expected_event down_event,
    const qualification::expected_event up_event,
    const wire::system_binding_kind source = wire::system_binding_kind::physical) {
    require_isolated_session();
    const bool mouse = action.kind == wire::system_action_kind::mouse;
    const bool swipe = source != wire::system_binding_kind::physical;
    const qualification::qualification_window window{mouse ? L"BUTTON" : L"STATIC"};
    focus_window(window.get());

    std::optional<cursor_restore> restore_cursor;
    if (mouse) {
        restore_cursor.emplace();
        position_cursor_in_client(window.get());
    }

    wire::handshake hello{.type = wire::kind::hello};
    hello.configuration.bindings[0] = {.kind = source, .count = 1U};
    hello.configuration.actions[0] = action;
    hello.configuration.binding_count = 1U;
    hello.configuration.action_count = 1U;
    detail::transport transport;
    companion_cleanup cleanup{transport};
    const auto generation = begin_delivery(transport, cleanup, window.get(), hello);
    if (swipe) {
        qualification::send_source(transport,
            window.get(),
            {.type = wire::kind::pointer_ready, .generation = generation, .sequence = 2U});
        qualification::send_source(transport,
            window.get(),
            {.type = wire::kind::observation,
                .generation = generation,
                .sequence = 3U,
                .gesture = source});
    } else {
        qualification::send_source(transport,
            window.get(),
            {.type = wire::kind::observation,
                .generation = generation,
                .sequence = 2U,
                .held = held_update::replace,
                .active = 1U});
    }
    static_cast<void>(
        qualification::wait_for(transport, window.get(), down_event, message_timeout_ms));
    if (!swipe) {
        qualification::send_source(transport,
            window.get(),
            {.type = wire::kind::observation,
                .generation = generation,
                .sequence = 3U,
                .held = held_update::replace});
    }
    static_cast<void>(
        qualification::wait_for(transport, window.get(), up_event, message_timeout_ms));

    close_delivery(transport);
}

} // namespace

TEST_CASE("runtime.system_input.qualification.delivers_native_key_down_and_up",
    "[.system-input-qualification]") {
    qualify_binding(
        {.kind = wire::system_action_kind::key, .value = qualification::right_arrow_scan},
        qualification::expected_event::down,
        qualification::expected_event::up);
}

TEST_CASE("runtime.system_input.qualification.delivers_native_mouse_button_down_and_up",
    "[.system-input-qualification]") {
    qualify_binding({.kind = wire::system_action_kind::mouse, .value = 1U},
        qualification::expected_event::mouse_down,
        qualification::expected_event::mouse_up);
}

TEST_CASE("runtime.system_input.qualification.delivers_one_press_and_release_per_swipe",
    "[.system-input-qualification]") {
    SECTION("keyboard") {
        qualify_binding(
            {.kind = wire::system_action_kind::key, .value = qualification::right_arrow_scan},
            qualification::expected_event::down,
            qualification::expected_event::up,
            wire::system_binding_kind::swipe_left);
    }
    SECTION("mouse") {
        qualify_binding({.kind = wire::system_action_kind::mouse, .value = 1U},
            qualification::expected_event::mouse_down,
            qualification::expected_event::mouse_up,
            wire::system_binding_kind::swipe_down);
    }
}

TEST_CASE("runtime.system_input.qualification.rejects_outside_press_and_releases_on_capture_loss",
    "[.system-input-qualification]") {
    require_isolated_session();
    const cursor_restore restore_cursor;
    const qualification::qualification_window game{L"BUTTON"};
    const qualification::qualification_window other{L"BUTTON"};
    REQUIRE(game.get() != nullptr);
    REQUIRE(other.get() != nullptr);
    REQUIRE(SetWindowPos(game.get(), nullptr, 30, 40, 0, 0, SWP_NOSIZE | SWP_NOZORDER) != FALSE);
    REQUIRE(SetWindowPos(other.get(), nullptr, 30, 210, 0, 0, SWP_NOSIZE | SWP_NOZORDER) != FALSE);
    focus_window(game.get());

    wire::handshake hello{.type = wire::kind::hello};
    hello.configuration.bindings[0] = {.kind = wire::system_binding_kind::physical, .count = 1U};
    hello.configuration.bindings[1] = {.kind = wire::system_binding_kind::physical,
        .first = 1U,
        .count = 1U};
    hello.configuration.actions[0] = {.kind = wire::system_action_kind::mouse, .value = 1U};
    hello.configuration.actions[1] = {.kind = wire::system_action_kind::key,
        .value = qualification::right_arrow_scan};
    hello.configuration.binding_count = 2U;
    hello.configuration.action_count = 2U;
    detail::transport transport;
    companion_cleanup cleanup{transport};
    const auto generation = begin_delivery(transport, cleanup, game.get(), hello);
    std::uint64_t sequence{1U};
    const auto activity = [&](const std::uint64_t active) {
        qualification::send_source(transport,
            game.get(),
            {.type = wire::kind::observation,
                .generation = generation,
                .sequence = ++sequence,
                .held = held_update::replace,
                .active = active});
    };
    const auto wait = [&](const qualification::expected_event event,
                          const HWND mouse_window = nullptr) {
        static_cast<void>(qualification::wait_for(transport,
            game.get(),
            event,
            message_timeout_ms,
            mouse_window));
    };

    constexpr std::uint32_t mouse_source{1U};
    constexpr std::uint32_t key_source{2U};
    static_cast<void>(SetCapture(game.get()));
    REQUIRE(GetCapture() == game.get());
    position_cursor_in_client(other.get());
    activity(mouse_source | key_source);
    wait(qualification::expected_event::down);
    activity(mouse_source);
    wait(qualification::expected_event::up);
    REQUIRE(GetAsyncKeyState(VK_LBUTTON) >= 0);

    position_cursor_in_client(game.get());
    activity(mouse_source | key_source);
    wait(qualification::expected_event::down);
    activity(key_source);
    activity(0U);
    wait(qualification::expected_event::up);

    activity(mouse_source);
    wait(qualification::expected_event::mouse_down);
    REQUIRE(GetCapture() == game.get());
    position_cursor_in_client(other.get());
    REQUIRE(ReleaseCapture() != FALSE);
    wait(qualification::expected_event::mouse_up, other.get());
    REQUIRE(GetAsyncKeyState(VK_LBUTTON) >= 0);

    close_delivery(transport);
}

TEST_CASE("runtime.system_input.qualification.delivers_native_pointer_motion_with_no_button_routes",
    "[.system-input-qualification]") {
    require_isolated_session();
    const cursor_restore restore_cursor;
    const qualification::qualification_window window{L"BUTTON"};
    focus_window(window.get());
    position_cursor_in_client(window.get());

    detail::transport transport;
    companion_cleanup cleanup{transport};
    const auto generation = begin_delivery(transport,
        cleanup,
        window.get(),
        {.type = wire::kind::hello, .configuration = {.pointer_enabled = true}});
    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::pointer_ready, .generation = generation, .sequence = 2U});

    constexpr std::size_t sample_count{24U};
    std::array<std::chrono::microseconds, sample_count> delivery_times{};
    for (std::size_t index{}; index < delivery_times.size(); ++index) {
        POINT start{};
        REQUIRE(GetCursorPos(&start) != FALSE);
        const std::int32_t dx = index % 2U == 0U ? 12 : -12;
        const auto observed = std::chrono::steady_clock::now();
        qualification::send_source(transport,
            window.get(),
            {.type = wire::kind::move, .generation = generation, .sequence = 3U + index, .dx = dx});
        static_cast<void>(qualification::wait_for(transport,
            window.get(),
            qualification::expected_event::mouse_move,
            message_timeout_ms));
        delivery_times[index] = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - observed);
        POINT end{};
        REQUIRE(GetCursorPos(&end) != FALSE);
        CHECK((dx > 0 ? end.x > start.x : end.x < start.x));
        CHECK(end.y == start.y);
    }
    std::ranges::sort(delivery_times);
    WARN("Pipe-to-window motion latency in microseconds: p50 "
         << delivery_times[sample_count / 2U].count() << ", p95 "
         << delivery_times[(sample_count * 95U) / 100U].count() << ", max "
         << delivery_times.back().count());
    close_delivery(transport);
}

TEST_CASE("runtime.system_input.qualification.delivers_first_scroll_without_pointer_motion",
    "[.system-input-qualification]") {
    require_isolated_session();
    const cursor_restore restore_cursor;
    const qualification::qualification_window window{L"BUTTON"};
    focus_window(window.get());
    position_cursor_in_client(window.get());

    detail::transport transport;
    companion_cleanup cleanup{transport};
    const auto generation = begin_delivery(transport,
        cleanup,
        window.get(),
        {.type = wire::kind::hello, .configuration = {.scroll_enabled = true}});
    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::pointer_ready, .generation = generation, .sequence = 2U});
    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::scroll,
            .generation = generation,
            .sequence = 3U,
            .scroll_steps = 1,
            .axis = wheel_axis::vertical});
    static_cast<void>(qualification::wait_for(transport,
        window.get(),
        qualification::expected_event::wheel_up,
        message_timeout_ms));
    close_delivery(transport);
}

TEST_CASE("runtime.system_input.qualification.preserves_native_clicks_during_a_motion_burst",
    "[.system-input-qualification]") {
    require_isolated_session();
    const cursor_restore restore_cursor;
    const qualification::qualification_window window{L"BUTTON"};
    focus_window(window.get());
    position_cursor_in_client(window.get());

    detail::transport transport;
    companion_cleanup cleanup{transport};
    wire::handshake hello{.type = wire::kind::hello, .configuration = {.pointer_enabled = true}};
    hello.configuration.bindings[0] = {.kind = wire::system_binding_kind::physical, .count = 1U};
    hello.configuration.actions[0] = {.kind = wire::system_action_kind::mouse, .value = 1U};
    hello.configuration.binding_count = 1U;
    hello.configuration.action_count = 1U;
    const auto generation = begin_delivery(transport, cleanup, window.get(), hello);
    std::uint64_t sequence{2U};
    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::pointer_ready, .generation = generation, .sequence = sequence++});

    constexpr std::size_t trials{12U};
    const auto measure = [&](const std::size_t preceding_moves) {
        std::array<std::chrono::microseconds, trials> times{};
        for (auto& duration : times) {
            for (std::size_t index{}; index < preceding_moves; ++index) {
                qualification::send_source(transport,
                    window.get(),
                    {.type = wire::kind::move,
                        .generation = generation,
                        .sequence = sequence++,
                        .dx = index % 2U == 0U ? 2 : -2});
            }

            const auto observed = std::chrono::steady_clock::now();
            qualification::send_source(transport,
                window.get(),
                {.type = wire::kind::observation,
                    .generation = generation,
                    .sequence = sequence++,
                    .held = held_update::replace,
                    .active = 1U});
            qualification::send_source(transport,
                window.get(),
                {.type = wire::kind::observation,
                    .generation = generation,
                    .sequence = sequence++,
                    .held = held_update::replace});
            static_cast<void>(qualification::wait_for(transport,
                window.get(),
                qualification::expected_event::mouse_down,
                message_timeout_ms));
            duration = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - observed);
            static_cast<void>(qualification::wait_for(transport,
                window.get(),
                qualification::expected_event::mouse_up,
                message_timeout_ms));
        }
        std::ranges::sort(times);
        return times;
    };

    const auto quiet = measure(0U);
    const auto burst = measure(64U);
    WARN("Pipe-to-window click latency in microseconds, quiet p50 "
         << quiet[trials / 2U].count() << " max " << quiet.back().count() << ", motion burst p50 "
         << burst[trials / 2U].count() << " max " << burst.back().count());
    close_delivery(transport);
}

} // namespace inputnext::system_input
