#pragma once

#include "wire.hpp"

#include <Windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace inputnext::system_input::detail {

// Owns one Win32 handle. INVALID_HANDLE_VALUE is treated like a null handle.
class unique_handle final {
public:
    explicit unique_handle(const HANDLE value = nullptr) noexcept : value_(value) {}

    unique_handle(const unique_handle&) = delete;
    unique_handle& operator=(const unique_handle&) = delete;

    unique_handle(unique_handle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}

    unique_handle& operator=(unique_handle&& other) noexcept {
        if (this != &other) {
            reset(std::exchange(other.value_, nullptr));
        }
        return *this;
    }

    ~unique_handle() noexcept { reset(); }

    [[nodiscard]] HANDLE get() const noexcept { return value_; }

    void reset(const HANDLE value = nullptr) noexcept {
        if (value_ != nullptr && value_ != INVALID_HANDLE_VALUE) {
            static_cast<void>(CloseHandle(value_));
        }
        value_ = value;
    }

private:
    HANDLE value_{};
};

[[nodiscard]] inline bool handle_valid(const HANDLE handle) noexcept {
    return handle != nullptr && handle != INVALID_HANDLE_VALUE;
}

struct pipe_context final {
    HANDLE pipe{INVALID_HANDLE_VALUE};
    HANDLE process{};
    HANDLE cancellation{};
};

struct pipe_buffer final {
    std::uint8_t* read{};
    const std::uint8_t* write{};
};

struct io_result final {
    DWORD transferred{};
    DWORD error{};
    bool completed{};
};

class pipe_operation final {
public:
    pipe_operation() noexcept;
    pipe_operation(const pipe_operation&) = delete;
    pipe_operation& operator=(const pipe_operation&) = delete;
    pipe_operation(pipe_operation&&) = delete;
    pipe_operation& operator=(pipe_operation&&) = delete;
    ~pipe_operation() noexcept;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] HANDLE event_handle() const noexcept;
    [[nodiscard]] bool pending() const noexcept;
    // A successful start may return with the overlapped operation still pending.
    [[nodiscard]] bool
    start_read(HANDLE pipe, std::uint8_t* buffer, DWORD length, io_result& result) noexcept;
    [[nodiscard]] bool
    start_write(HANDLE pipe, const std::uint8_t* buffer, DWORD length, io_result& result) noexcept;
    // A successful finish with completed == false leaves the operation pending.
    [[nodiscard]] bool finish(io_result& result) noexcept;
    [[nodiscard]] bool cancel_and_wait(io_result& result) noexcept;

private:
    [[nodiscard]] bool
    start(HANDLE pipe, pipe_buffer buffer, DWORD length, io_result& result) noexcept;
    [[nodiscard]] bool complete(io_result& result, BOOL wait) noexcept;

    OVERLAPPED overlapped_{};
    HANDLE pipe_{INVALID_HANDLE_VALUE};
    bool pending_{};
};

class pipe_frame_reader final {
public:
    [[nodiscard]] HANDLE event_handle() const noexcept;
    // The frame view remains valid until the next poll or reset.
    [[nodiscard]] bool
    poll(HANDLE pipe, std::span<const std::uint8_t>& frame, DWORD& error) noexcept;
    void reset() noexcept;

private:
    [[nodiscard]] bool read_chunk(HANDLE pipe, DWORD& error) noexcept;

    wire::frame_buffer buffer_{};
    pipe_operation operation_;
    std::size_t received_{};
    std::size_t frame_size_{wire::header_size};
};

using pipe_clock = std::chrono::steady_clock;

[[nodiscard]] bool
connect_pipe(const pipe_context& context, pipe_clock::time_point deadline, DWORD& error) noexcept;
[[nodiscard]] bool write_wire_frame(pipe_operation& operation,
    const pipe_context& context,
    std::span<const std::uint8_t> bytes,
    pipe_clock::time_point deadline,
    DWORD& error) noexcept;
[[nodiscard]] bool wait_for_frame(pipe_frame_reader& reader,
    const pipe_context& context,
    pipe_clock::time_point deadline,
    std::span<const std::uint8_t>& frame,
    DWORD& error) noexcept;

} // namespace inputnext::system_input::detail
