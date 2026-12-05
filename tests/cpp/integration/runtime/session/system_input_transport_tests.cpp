#include "input/system_input_events.hpp"
#include "runtime/system_input/pipe_io.hpp"
#include "runtime/system_input/wire.hpp"

#include <Windows.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>

namespace inputnext::system_input {
namespace {

constexpr DWORD test_wait_ms = 2'000U;

struct handle_closer final {
    void operator()(const HANDLE handle) const noexcept {
        if (handle != INVALID_HANDLE_VALUE) {
            static_cast<void>(CloseHandle(handle));
        }
    }
};

using owned_handle = std::unique_ptr<void, handle_closer>;

struct byte_pipe final {
    owned_handle reader;
    owned_handle writer;
};

[[nodiscard]] byte_pipe open_byte_pipe() {
    static std::atomic<unsigned int> next_pipe{};
    const std::wstring name = L"\\\\.\\pipe\\InputNext.SystemInputTransportTest." +
                              std::to_wstring(GetCurrentProcessId()) + L"." +
                              std::to_wstring(next_pipe.fetch_add(1U, std::memory_order_relaxed));
    owned_handle reader{CreateNamedPipeW(name.c_str(),
        PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1U,
        0U,
        static_cast<DWORD>(wire::max_frame_size),
        0U,
        nullptr)};
    REQUIRE(reader.get() != INVALID_HANDLE_VALUE);
    owned_handle writer{CreateFileW(name.c_str(),
        GENERIC_WRITE,
        0U,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr)};
    REQUIRE(writer.get() != INVALID_HANDLE_VALUE);
    // Opening the client connects it to the new server instance.
    return {.reader = std::move(reader), .writer = std::move(writer)};
}

void write_bytes(const byte_pipe& pipe, const std::span<const std::uint8_t> bytes) {
    REQUIRE(bytes.size() <= wire::max_frame_size);
    DWORD written{};
    REQUIRE(WriteFile(pipe.writer.get(),
                bytes.data(),
                static_cast<DWORD>(bytes.size()),
                &written,
                nullptr) != FALSE);
    REQUIRE(written == bytes.size());
}

void require_pending(detail::pipe_frame_reader& reader, const byte_pipe& pipe) {
    std::span<const std::uint8_t> output;
    DWORD error{};
    REQUIRE(!reader.poll(pipe.reader.get(), output, error));
    REQUIRE(error == WAIT_TIMEOUT);
}

void require_frame(detail::pipe_frame_reader& reader,
    const byte_pipe& pipe,
    const std::span<const std::uint8_t> expected) {
    using std::chrono::milliseconds;
    using std::chrono::steady_clock;
    const auto deadline = steady_clock::now() + milliseconds{test_wait_ms};
    std::span<const std::uint8_t> output;
    DWORD error{};
    while (!reader.poll(pipe.reader.get(), output, error)) {
        REQUIRE(error == WAIT_TIMEOUT);
        const auto remaining = std::chrono::ceil<milliseconds>(deadline - steady_clock::now());
        REQUIRE(remaining.count() > 0);
        REQUIRE(WaitForSingleObject(reader.event_handle(), static_cast<DWORD>(remaining.count())) ==
                WAIT_OBJECT_0);
    }
    REQUIRE(std::ranges::equal(output, expected));
}

} // namespace

TEST_CASE("runtime.system_input.cancellation_preserves_completed_pipe_bytes_and_reuses_operation",
    "[integration][runtime][system-input][ipc]") {
    const auto pipe = open_byte_pipe();
    constexpr std::array<std::uint8_t, 4U> transmitted{0x21U, 0x43U, 0x65U, 0x87U};
    std::array<std::uint8_t, transmitted.size()> received{};
    detail::pipe_operation operation;
    detail::io_result result{};
    const auto start_read = [&] {
        REQUIRE(operation.start_read(pipe.reader.get(),
            received.data(),
            static_cast<DWORD>(received.size()),
            result));
        REQUIRE(!result.completed);
    };

    start_read();
    write_bytes(pipe, transmitted);
    // Fix the ordering: the read completed in the kernel before cancellation was requested.
    REQUIRE(WaitForSingleObject(operation.event_handle(), test_wait_ms) == WAIT_OBJECT_0);
    REQUIRE(operation.cancel_and_wait(result));
    CHECK(result.transferred == transmitted.size());
    CHECK(received == transmitted);

    start_read();
    REQUIRE(!operation.cancel_and_wait(result));
    CHECK(result.error == ERROR_OPERATION_ABORTED);

    received.fill(0U);
    start_read();
    write_bytes(pipe, transmitted);
    REQUIRE(WaitForSingleObject(operation.event_handle(), test_wait_ms) == WAIT_OBJECT_0);
    REQUIRE(operation.cancel_and_wait(result));
    CHECK(result.transferred == transmitted.size());
    CHECK(received == transmitted);
}

TEST_CASE("runtime.system_input.pipe_reader_retains_fragmented_frames_across_idle_polls",
    "[integration][runtime][system-input][ipc]") {
    const auto pipe = open_byte_pipe();
    detail::pipe_frame_reader reader;
    wire::frame_buffer first{};
    wire::frame_buffer second{};
    std::size_t first_size{};
    std::size_t second_size{};
    REQUIRE(wire::encode(wire::message{.type = wire::kind::observation,
                             .generation = 4U,
                             .sequence = 9U,
                             .connection = 13U,
                             .held = held_update::drop_touch},
        first,
        first_size));
    REQUIRE(
        wire::encode(wire::message{.type = wire::kind::ping, .sequence = 7U}, second, second_size));
    const std::span<const std::uint8_t> first_frame{first.data(), first_size};
    const std::span<const std::uint8_t> second_frame{second.data(), second_size};
    constexpr std::size_t header_prefix = 11U;
    constexpr std::size_t frame_prefix = wire::header_size + 3U;

    require_pending(reader, pipe);
    require_pending(reader, pipe);
    write_bytes(pipe, first_frame.first(header_prefix));
    REQUIRE(WaitForSingleObject(reader.event_handle(), test_wait_ms) == WAIT_OBJECT_0);
    require_pending(reader, pipe);
    require_pending(reader, pipe);

    write_bytes(pipe, first_frame.subspan(header_prefix, wire::header_size - header_prefix));
    REQUIRE(WaitForSingleObject(reader.event_handle(), test_wait_ms) == WAIT_OBJECT_0);
    require_pending(reader, pipe);

    write_bytes(pipe, first_frame.subspan(wire::header_size, frame_prefix - wire::header_size));
    REQUIRE(WaitForSingleObject(reader.event_handle(), test_wait_ms) == WAIT_OBJECT_0);
    require_pending(reader, pipe);
    require_pending(reader, pipe);

    const auto remainder = first_frame.subspan(frame_prefix);
    std::array<std::uint8_t, wire::header_size * 2U> joined{};
    std::ranges::copy(remainder, joined.begin());
    std::ranges::copy(second_frame, joined.data() + remainder.size());
    write_bytes(pipe, std::span{joined}.first(remainder.size() + second_frame.size()));
    require_frame(reader, pipe, first_frame);
    require_frame(reader, pipe, second_frame);

    require_pending(reader, pipe);
    reader.reset();
}

} // namespace inputnext::system_input
