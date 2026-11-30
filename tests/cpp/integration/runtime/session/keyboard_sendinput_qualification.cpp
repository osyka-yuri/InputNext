#include "keyboard_qualification_support.hpp"
#include "runtime/system_input/transport.hpp"
#include "runtime/system_input/wire.hpp"

#include <Windows.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>

namespace inputnext::keyboard {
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

} // namespace

TEST_CASE("runtime.keyboard.qualification.delivers_native_key_down_and_up",
    "[.keyboard-qualification]") {
    if (!qualification::enabled(L"INPUTNEXT_KEYBOARD_QUALIFICATION_ISOLATED")) {
        SKIP("Run only in a dedicated Windows VM or isolated test session. See "
             "docs/development.md.");
    }
    const qualification::qualification_window window;
    REQUIRE(window.get() != nullptr);
    static_cast<void>(SetForegroundWindow(window.get()));
    static_cast<void>(SetFocus(window.get()));
    INFO("Run the test directly from the foreground shell in the isolated session");
    REQUIRE(GetForegroundWindow() == window.get());
    REQUIRE(GetFocus() == window.get());

    wire::message hello{.type = wire::kind::hello};
    hello.nonce.fill(0x6bU);
    hello.routes.front() = qualification::right_arrow_scan;
    detail::transport transport;
    companion_cleanup cleanup{transport};
    detail::transport_failure failure{};
    const bool connected = detail::transport::launch_and_connect(
        std::filesystem::path{INPUTNEXT_KEYBOARD_TEST_EXECUTABLE},
        hello,
        nullptr,
        transport,
        failure);
    INFO("Launch reason: " << failure.reason << ", Windows error: " << failure.native_error);
    REQUIRE(connected);
    REQUIRE(cleanup.retain_process());

    const auto generation = qualification::wait_for(transport,
        window.get(),
        qualification::expected_event::grant,
        message_timeout_ms);
    REQUIRE(generation > 0U);
    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::baseline, .generation = generation, .sequence = 1U});
    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::activity,
            .generation = generation,
            .sequence = 2U,
            .active_mask = 1U});
    static_cast<void>(qualification::wait_for(transport,
        window.get(),
        qualification::expected_event::down,
        message_timeout_ms));
    qualification::send_source(transport,
        window.get(),
        {.type = wire::kind::activity, .generation = generation, .sequence = 3U});
    static_cast<void>(qualification::wait_for(transport,
        window.get(),
        qualification::expected_event::up,
        message_timeout_ms));

    qualification::send_message(transport, {.type = wire::kind::close});
    REQUIRE(WaitForSingleObject(transport.process_handle(), message_timeout_ms) == WAIT_OBJECT_0);
    DWORD exit_code{};
    REQUIRE(GetExitCodeProcess(transport.process_handle(), &exit_code) != FALSE);
    CHECK(exit_code == 0U);
}

} // namespace inputnext::keyboard
