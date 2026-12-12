#include "input/system_input_events.hpp"
#include "runtime/system_input/transport.hpp"
#include "runtime/system_input/wire.hpp"
#include "system_input_job_test_support.hpp"
#include "system_input_qualification_support.hpp"

#include <Windows.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace inputnext::system_input {
namespace {

using test_support::nested_job_child;
using test_support::owned_handle;

constexpr DWORD child_signal_timeout_ms{10'000U};
// Wine requires PROCESS_QUERY_INFORMATION for IsProcessInJob.
constexpr DWORD companion_access{SYNCHRONIZE | PROCESS_QUERY_INFORMATION};

[[nodiscard]] wire::handshake test_hello() {
    wire::handshake hello{.type = wire::kind::hello};
    hello.nonce.fill(0x73U);
    hello.configuration.bindings[0] = {.kind = wire::system_binding_kind::physical, .count = 1U};
    hello.configuration.actions[0] = {.kind = wire::system_action_kind::key,
        .value = qualification::right_arrow_scan};
    hello.configuration.binding_count = 1U;
    hello.configuration.action_count = 1U;
    return hello;
}

[[nodiscard]] owned_handle create_job(const DWORD limits) {
    DWORD error{};
    auto job = test_support::create_job(limits, error);
    INFO("Create or configure test Job failed with Windows error " << error);
    REQUIRE(job != nullptr);
    return job;
}

[[nodiscard]] nested_job_child start_nested_child(const std::string_view child_test_name,
    const HANDLE outer_job,
    const HANDLE middle_job,
    const HANDLE inner_job) {
    nested_job_child child;
    DWORD error{};
    const std::wstring wide_test_name(child_test_name.begin(), child_test_name.end());
    if (!test_support::start_nested_job_child(wide_test_name,
            outer_job,
            middle_job,
            inner_job,
            child,
            error)) {
        INFO("Could not establish the controlled nested Job fixture, Windows error " << error);
        if (error == ERROR_ACCESS_DENIED) {
            SKIP("The host process Job does not permit this test-owned nested Job fixture");
        }
        FAIL("Could not establish the controlled nested Job fixture");
    }
    return child;
}

[[nodiscard]] DWORD read_companion_pid(const std::string_view line) {
    constexpr std::string_view prefix{"COMPANION_PID="};
    REQUIRE(line.starts_with(prefix));
    const auto digits = line.substr(prefix.size());
    DWORD pid{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), pid);
    REQUIRE(error == std::errc{});
    REQUIRE(end == digits.data() + digits.size());
    REQUIRE(pid != 0U);
    return pid;
}

[[nodiscard]] bool is_in_job(const HANDLE process, const HANDLE job) {
    BOOL in_job{};
    REQUIRE(IsProcessInJob(process, job, &in_job) != FALSE);
    return in_job != FALSE;
}

[[nodiscard]] HWND read_window(const std::string_view line) {
    REQUIRE(line.starts_with("GAME_HWND="));
    const auto digits = line.substr(std::string_view{"GAME_HWND="}.size());
    std::uintptr_t value{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    REQUIRE(error == std::errc{});
    REQUIRE(end == digits.data() + digits.size());
    REQUIRE(value != 0U);
    return std::bit_cast<HWND>(value);
}

std::atomic<bool> observed_key_down{};
std::atomic<bool> observed_key_up{};

LRESULT CALLBACK observe_injected_key(const int code, const WPARAM message, const LPARAM data) {
    if (code == HC_ACTION && data != 0) {
        const auto* const key = std::bit_cast<const KBDLLHOOKSTRUCT*>(data);
        const auto& event = *key;
        const bool matches = (event.flags & LLKHF_INJECTED) != 0U &&
                             (event.flags & LLKHF_EXTENDED) != 0U && event.scanCode == 0x4dU;
        if (matches && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)) {
            observed_key_down.store(true, std::memory_order_release);
        } else if (matches && (message == WM_KEYUP || message == WM_SYSKEYUP)) {
            observed_key_up.store(true, std::memory_order_release);
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

class keyboard_observer final {
public:
    keyboard_observer() noexcept : hook_{install()} {}

    keyboard_observer(const keyboard_observer&) = delete;
    keyboard_observer& operator=(const keyboard_observer&) = delete;
    keyboard_observer(keyboard_observer&&) = delete;
    keyboard_observer& operator=(keyboard_observer&&) = delete;

    ~keyboard_observer() noexcept {
        if (hook_ != nullptr) {
            static_cast<void>(UnhookWindowsHookEx(hook_));
        }
    }

    [[nodiscard]] bool valid() const noexcept { return hook_ != nullptr; }

    [[nodiscard]] static bool wait_for(const std::atomic<bool>& event, const DWORD timeout_ms) {
        const auto deadline = GetTickCount64() + timeout_ms;
        for (auto now = GetTickCount64(); !event.load(std::memory_order_acquire) && now < deadline;
            now = GetTickCount64()) {
            const auto remaining = static_cast<DWORD>(deadline - now);
            static_cast<void>(MsgWaitForMultipleObjectsEx(0U,
                nullptr,
                remaining,
                QS_ALLINPUT,
                MWMO_INPUTAVAILABLE));
            test_support::pump_window_messages();
        }
        return event.load(std::memory_order_acquire);
    }

private:
    [[nodiscard]] static HHOOK install() noexcept {
        MSG message{};
        static_cast<void>(PeekMessageW(&message, nullptr, 0U, 0U, PM_NOREMOVE));
        observed_key_down.store(false, std::memory_order_relaxed);
        observed_key_up.store(false, std::memory_order_relaxed);
        return SetWindowsHookExW(WH_KEYBOARD_LL,
            observe_injected_key,
            GetModuleHandleW(nullptr),
            0U);
    }

    HHOOK hook_{};
};

} // namespace

TEST_CASE("runtime.system_input.job_membership_child", "[.owned-child]") {
    detail::transport transport;
    detail::transport_failure failure{};
    const std::filesystem::path executable{INPUTNEXT_SYSTEM_INPUT_TEST_EXECUTABLE};
    REQUIRE(detail::transport::launch_and_connect(executable,
        test_hello(),
        nullptr,
        transport,
        failure));
    const auto status =
        "COMPANION_PID=" + std::to_string(GetProcessId(transport.process_handle())) + "\n";
    REQUIRE(test_support::write_child_line(status));
    CHECK(WaitForSingleObject(transport.process_handle(), 20'000U) == WAIT_TIMEOUT);
}

TEST_CASE("runtime.system_input.job_qualification_child", "[.owned-child]") {
    const qualification::qualification_window window;
    REQUIRE(window.get() != nullptr);
    static_cast<void>(ShowWindow(window.get(), SW_SHOW));
    static_cast<void>(SetForegroundWindow(window.get()));
    static_cast<void>(SetFocus(window.get()));
    REQUIRE(GetForegroundWindow() == window.get());
    REQUIRE(GetFocus() == window.get());

    detail::transport transport;
    detail::transport_failure failure{};
    const std::filesystem::path executable{INPUTNEXT_SYSTEM_INPUT_TEST_EXECUTABLE};
    const bool connected = detail::transport::launch_and_connect(executable,
        test_hello(),
        nullptr,
        transport,
        failure);
    INFO("Launch reason: " << failure.reason << ", Windows error: " << failure.native_error);
    REQUIRE(connected);
    const auto companion =
        "COMPANION_PID=" + std::to_string(GetProcessId(transport.process_handle())) + "\n";
    REQUIRE(test_support::write_child_line(companion));
    const auto game_window =
        "GAME_HWND=" + std::to_string(reinterpret_cast<std::uintptr_t>(window.get())) + "\n";
    REQUIRE(test_support::write_child_line(game_window));

    const auto generation = qualification::wait_for(transport,
        window.get(),
        qualification::expected_event::grant,
        child_signal_timeout_ms);
    REQUIRE(generation != 0U);

    // Keep the input lease alive while the parent verifies that a second
    // companion reports Busy.
    const auto deadline = GetTickCount64() + child_signal_timeout_ms;
    const HANDLE control = GetStdHandle(STD_INPUT_HANDLE);
    DWORD available{};
    while (available == 0U) {
        const auto now = GetTickCount64();
        REQUIRE(now < deadline);
        static_cast<void>(qualification::wait_for(transport,
            window.get(),
            qualification::expected_event::ping,
            static_cast<DWORD>(deadline - now)));
        REQUIRE(PeekNamedPipe(control, nullptr, 0U, nullptr, &available, nullptr) != FALSE);
    }
    REQUIRE(test_support::wait_for_arm());

    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::baseline, .generation = generation, .sequence = 1U});
    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::observation,
            .generation = generation,
            .sequence = 2U,
            .held = held_update::replace,
            .active = 1U});
    static_cast<void>(qualification::wait_for(transport,
        window.get(),
        qualification::expected_event::down,
        child_signal_timeout_ms));
    REQUIRE(test_support::write_child_line("DOWN_READY\n"));

    // Keep the lease alive until the parent terminates the Job. An early Up fails the parent check.
    static_cast<void>(qualification::wait_for(transport,
        window.get(),
        qualification::expected_event::up,
        child_signal_timeout_ms));
}

TEST_CASE("runtime.system_input.activation_succeeds_with_residual_job_membership",
    "[integration][runtime][system-input][process][system-input-process]") {
    auto outer = create_job(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
    auto middle = create_job(0U);
    auto inner = create_job(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK);
    auto child = start_nested_child("runtime.system_input.job_membership_child",
        outer.get(),
        middle.get(),
        inner.get());

    std::string line;
    REQUIRE(
        test_support::wait_for_child_line(child, "COMPANION_PID=", line, child_signal_timeout_ms));
    const DWORD companion_pid = read_companion_pid(line);
    owned_handle companion{OpenProcess(companion_access, FALSE, companion_pid)};
    REQUIRE(companion != nullptr);

    CHECK(is_in_job(companion.get(), outer.get()));
    CHECK(is_in_job(companion.get(), middle.get()));
    CHECK_FALSE(is_in_job(companion.get(), inner.get()));

    detail::transport competing_transport;
    detail::transport_failure competing_failure{};
    const std::filesystem::path executable{INPUTNEXT_SYSTEM_INPUT_TEST_EXECUTABLE};
    CHECK_FALSE(detail::transport::launch_and_connect(executable,
        test_hello(),
        nullptr,
        competing_transport,
        competing_failure));
    CHECK(competing_failure.reason == wire::reason_busy);

    inner.reset();
    CHECK(WaitForSingleObject(child.process.get(), 5'000U) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(companion.get(), 5'000U) == WAIT_OBJECT_0);
    outer.reset();
    middle.reset();
}

TEST_CASE("runtime.system_input.non_breakaway_fallback_activates_inside_nested_jobs",
    "[integration][runtime][system-input][process][system-input-process]") {
    auto outer = create_job(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
    auto middle = create_job(0U);
    auto inner = create_job(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
    auto child = start_nested_child("runtime.system_input.job_membership_child",
        outer.get(),
        middle.get(),
        inner.get());

    std::string line;
    REQUIRE(
        test_support::wait_for_child_line(child, "COMPANION_PID=", line, child_signal_timeout_ms));
    const DWORD companion_pid = read_companion_pid(line);
    owned_handle companion{OpenProcess(companion_access, FALSE, companion_pid)};
    REQUIRE(companion != nullptr);

    CHECK(is_in_job(companion.get(), outer.get()));
    CHECK(is_in_job(companion.get(), middle.get()));
    CHECK(is_in_job(companion.get(), inner.get()));

    inner.reset();
    CHECK(WaitForSingleObject(child.process.get(), 5'000U) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(companion.get(), 5'000U) == WAIT_OBJECT_0);
    outer.reset();
    middle.reset();
}

TEST_CASE("runtime.system_input.outer_job_can_kill_game_and_companion_without_key_activity",
    "[integration][runtime][system-input][process][system-input-process]") {
    auto outer = create_job(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
    auto middle = create_job(0U);
    auto inner = create_job(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK);
    auto child = start_nested_child("runtime.system_input.job_membership_child",
        outer.get(),
        middle.get(),
        inner.get());

    std::string line;
    REQUIRE(
        test_support::wait_for_child_line(child, "COMPANION_PID=", line, child_signal_timeout_ms));
    const DWORD companion_pid = read_companion_pid(line);
    owned_handle companion{OpenProcess(companion_access, FALSE, companion_pid)};
    REQUIRE(companion != nullptr);

    REQUIRE(is_in_job(companion.get(), outer.get()));
    REQUIRE(is_in_job(companion.get(), middle.get()));
    REQUIRE_FALSE(is_in_job(companion.get(), inner.get()));
    CHECK(WaitForSingleObject(child.process.get(), 0U) == WAIT_TIMEOUT);
    CHECK(WaitForSingleObject(companion.get(), 0U) == WAIT_TIMEOUT);

    outer.reset();
    CHECK(WaitForSingleObject(child.process.get(), 5'000U) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(companion.get(), 5'000U) == WAIT_OBJECT_0);
    middle.reset();
    inner.reset();
}

namespace {

enum class termination_scope : std::uint8_t { process, job };

class armed_game_cleanup final {
public:
    armed_game_cleanup(owned_handle& game_job, const HANDLE companion) noexcept
        : game_job_{game_job},
          companion_{companion} {}

    armed_game_cleanup(const armed_game_cleanup&) = delete;
    armed_game_cleanup& operator=(const armed_game_cleanup&) = delete;
    armed_game_cleanup(armed_game_cleanup&&) = delete;
    armed_game_cleanup& operator=(armed_game_cleanup&&) = delete;

    ~armed_game_cleanup() noexcept {
        // End the game before an outer Job can terminate the companion during unwinding.
        game_job_.reset();
        const auto deadline = GetTickCount64() + child_signal_timeout_ms;
        for (auto now = GetTickCount64(); now < deadline; now = GetTickCount64()) {
            const auto wake = MsgWaitForMultipleObjectsEx(1U,
                &companion_,
                static_cast<DWORD>(deadline - now),
                QS_ALLINPUT,
                MWMO_INPUTAVAILABLE);
            if (wake != WAIT_OBJECT_0 + 1U) {
                break;
            }
            test_support::pump_window_messages();
        }
    }

private:
    owned_handle& game_job_;
    HANDLE companion_{};
};

void verify_release_after_game_termination(const termination_scope scope) {
    if (!qualification::enabled(L"INPUTNEXT_SYSTEM_INPUT_QUALIFICATION_ISOLATED")) {
        SKIP("Run only in a dedicated Windows VM or isolated test session");
    }

    auto outer = create_job(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
    auto middle = create_job(0U);
    auto inner = create_job(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK);
    const keyboard_observer observer;
    REQUIRE(observer.valid());
    auto child = start_nested_child("runtime.system_input.job_qualification_child",
        outer.get(),
        middle.get(),
        inner.get());

    std::string line;
    REQUIRE(test_support::wait_for_child_line(child, "COMPANION_", line, child_signal_timeout_ms));
    const DWORD companion_pid = read_companion_pid(line);
    owned_handle companion{OpenProcess(companion_access, FALSE, companion_pid)};
    REQUIRE(companion != nullptr);

    REQUIRE(is_in_job(companion.get(), outer.get()));
    REQUIRE(is_in_job(companion.get(), middle.get()));
    REQUIRE_FALSE(is_in_job(companion.get(), inner.get()));

    REQUIRE(test_support::wait_for_child_line(child, "GAME_HWND=", line, child_signal_timeout_ms));
    const HWND game_window = read_window(line);
    REQUIRE(IsWindow(game_window) != FALSE);
    const std::filesystem::path executable{INPUTNEXT_SYSTEM_INPUT_TEST_EXECUTABLE};
    detail::transport competitor;
    detail::transport_failure competing_failure{};
    REQUIRE_FALSE(detail::transport::launch_and_connect(executable,
        test_hello(),
        nullptr,
        competitor,
        competing_failure));
    REQUIRE(competing_failure.reason == wire::reason_busy);
    const armed_game_cleanup cleanup{inner, companion.get()};
    REQUIRE(test_support::arm_child(child));
    REQUIRE(test_support::wait_for_child_line(child, "DOWN_READY", line, child_signal_timeout_ms));
    REQUIRE(keyboard_observer::wait_for(observed_key_down, 2'000U));
    test_support::pump_window_messages();
    REQUIRE_FALSE(observed_key_up.load(std::memory_order_acquire));
    REQUIRE(WaitForSingleObject(child.process.get(), 0U) == WAIT_TIMEOUT);
    REQUIRE(WaitForSingleObject(companion.get(), 0U) == WAIT_TIMEOUT);

    constexpr DWORD forced_game_exit{0x494eU};
    const BOOL termination_requested =
        scope == termination_scope::job ? TerminateJobObject(inner.get(), forced_game_exit)
                                        : TerminateProcess(child.process.get(), forced_game_exit);
    REQUIRE(termination_requested != FALSE);
    // Focus or pipe loss can initiate release as the game is being torn down.
    REQUIRE(keyboard_observer::wait_for(observed_key_up, 10'000U));
    REQUIRE(WaitForSingleObject(child.process.get(), 5'000U) == WAIT_OBJECT_0);
    DWORD game_exit{};
    REQUIRE(GetExitCodeProcess(child.process.get(), &game_exit) != FALSE);
    CHECK(game_exit == forced_game_exit);
    CHECK(IsWindow(game_window) == FALSE);
    REQUIRE(WaitForSingleObject(companion.get(), 5'000U) == WAIT_OBJECT_0);

    detail::transport after_cleanup;
    detail::transport_failure cleanup_failure{};
    REQUIRE(detail::transport::launch_and_connect(executable,
        test_hello(),
        nullptr,
        after_cleanup,
        cleanup_failure));
    wire::frame_buffer close_bytes{};
    std::size_t close_size{};
    DWORD write_error{};
    REQUIRE(wire::encode(wire::message{.type = wire::kind::close}, close_bytes, close_size));
    REQUIRE(after_cleanup.write_frame(close_bytes, close_size, nullptr, 250U, write_error));
    REQUIRE(WaitForSingleObject(after_cleanup.process_handle(), 5'000U) == WAIT_OBJECT_0);
    outer.reset();
    middle.reset();
}

} // namespace

TEST_CASE("runtime.system_input.qualification.releases_after_game_process_termination",
    "[.system-input-qualification]") {
    verify_release_after_game_termination(termination_scope::process);
}

TEST_CASE("runtime.system_input.qualification.releases_after_inner_game_job_termination",
    "[.system-input-qualification]") {
    verify_release_after_game_termination(termination_scope::job);
}

} // namespace inputnext::system_input
