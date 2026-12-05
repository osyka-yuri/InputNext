#include "pipe_io.hpp"
#include "wire.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>

namespace inputnext::system_input::detail {
using clock = pipe_clock;
using std::chrono::milliseconds;

namespace {

[[nodiscard]] DWORD remaining_ms(const clock::time_point deadline) noexcept {
    const auto now = clock::now();
    if (deadline <= now) {
        return 0U;
    }
    const auto remaining = std::chrono::ceil<milliseconds>(deadline - now);
    return static_cast<DWORD>(std::min(remaining.count(), milliseconds{INFINITE - 1U}.count()));
}

[[nodiscard]] bool wait_for_event(const HANDLE event,
    const pipe_context& context,
    const DWORD timeout_ms,
    DWORD& error) noexcept {
    const bool has_cancellation = handle_valid(context.cancellation);
    const bool has_process = handle_valid(context.process);
    const std::array handles{event,
        has_cancellation ? context.cancellation : context.process,
        context.process};
    const DWORD count = 1U + static_cast<DWORD>(has_cancellation) + static_cast<DWORD>(has_process);
    const auto result = WaitForMultipleObjects(count, handles.data(), FALSE, timeout_ms);
    if (result == WAIT_OBJECT_0) {
        return true;
    }
    if (result == WAIT_TIMEOUT) {
        error = WAIT_TIMEOUT;
    } else if (has_cancellation && result == WAIT_OBJECT_0 + 1U) {
        error = ERROR_CANCELLED;
    } else if (has_process && result == WAIT_OBJECT_0 + count - 1U) {
        error = ERROR_PROCESS_ABORTED;
    } else {
        error = GetLastError();
        if (error == ERROR_SUCCESS) {
            error = ERROR_INVALID_DATA;
        }
    }
    return false;
}

[[nodiscard]] bool finish_write(pipe_operation& operation,
    const pipe_context& context,
    const clock::time_point deadline,
    io_result& result,
    DWORD& error) noexcept {
    while (!result.completed) {
        if (!wait_for_event(operation.event_handle(), context, remaining_ms(deadline), error)) {
            const bool completed = operation.cancel_and_wait(result);
            if (error == WAIT_TIMEOUT && completed) {
                return true;
            }
            if (error == WAIT_TIMEOUT && result.error != ERROR_OPERATION_ABORTED) {
                error = result.error;
            }
            return false;
        }
        if (!operation.finish(result)) {
            error = result.error;
            return false;
        }
    }
    return true;
}

} // namespace

[[nodiscard]] bool write_wire_frame(pipe_operation& operation,
    const pipe_context& context,
    std::span<const std::uint8_t> bytes,
    const clock::time_point deadline,
    DWORD& error) noexcept {
    while (!bytes.empty()) {
        if (clock::now() >= deadline) {
            error = WAIT_TIMEOUT;
            return false;
        }
        io_result result{};
        if (!operation.start_write(context.pipe,
                bytes.data(),
                static_cast<DWORD>(bytes.size()),
                result)) {
            error = result.error;
            return false;
        }
        if (!finish_write(operation, context, deadline, result, error)) {
            return false;
        }
        if (result.transferred == 0U || result.transferred > bytes.size()) {
            error = ERROR_BROKEN_PIPE;
            return false;
        }
        bytes = bytes.subspan(result.transferred);
    }
    error = ERROR_SUCCESS;
    return true;
}

[[nodiscard]] bool
connect_pipe(const pipe_context& context, const clock::time_point deadline, DWORD& error) noexcept {
    const unique_handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!handle_valid(event.get())) {
        error = GetLastError();
        return false;
    }
    OVERLAPPED operation{};
    operation.hEvent = event.get();
    if (ConnectNamedPipe(context.pipe, &operation) != FALSE) {
        return true;
    }
    const auto start_error = GetLastError();
    if (start_error == ERROR_PIPE_CONNECTED) {
        return true;
    }
    if (start_error != ERROR_IO_PENDING) {
        error = start_error;
        return false;
    }
    if (wait_for_event(event.get(), context, remaining_ms(deadline), error)) {
        DWORD ignored{};
        if (GetOverlappedResult(context.pipe, &operation, &ignored, FALSE) != FALSE) {
            return true;
        }
        error = GetLastError();
    }
    static_cast<void>(CancelIoEx(context.pipe, &operation));
    DWORD ignored{};
    // Drain the canceled request before the stack OVERLAPPED goes out of scope.
    static_cast<void>(GetOverlappedResult(context.pipe, &operation, &ignored, TRUE));
    return false;
}

[[nodiscard]] bool wait_for_frame(pipe_frame_reader& reader,
    const pipe_context& context,
    const clock::time_point deadline,
    std::span<const std::uint8_t>& frame,
    DWORD& error) noexcept {
    while (!reader.poll(context.pipe, frame, error)) {
        if (error != WAIT_TIMEOUT ||
            !wait_for_event(reader.event_handle(), context, remaining_ms(deadline), error)) {
            return false;
        }
    }
    return true;
}

pipe_operation::pipe_operation() noexcept {
    overlapped_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

pipe_operation::~pipe_operation() noexcept {
    io_result ignored{};
    static_cast<void>(cancel_and_wait(ignored));
    if (handle_valid(overlapped_.hEvent)) {
        static_cast<void>(CloseHandle(overlapped_.hEvent));
    }
}

bool pipe_operation::valid() const noexcept {
    return handle_valid(overlapped_.hEvent);
}

HANDLE pipe_operation::event_handle() const noexcept {
    return overlapped_.hEvent;
}

bool pipe_operation::pending() const noexcept {
    return pending_;
}

bool pipe_operation::start_read(const HANDLE pipe,
    std::uint8_t* buffer,
    const DWORD length,
    io_result& result) noexcept {
    return start(pipe, {.read = buffer}, length, result);
}

bool pipe_operation::start_write(const HANDLE pipe,
    const std::uint8_t* buffer,
    const DWORD length,
    io_result& result) noexcept {
    return start(pipe, {.write = buffer}, length, result);
}

bool pipe_operation::start(const HANDLE pipe,
    const pipe_buffer buffer,
    const DWORD length,
    io_result& result) noexcept {
    if (!valid() || !handle_valid(pipe) || pending_ || length == 0U ||
        ((buffer.read == nullptr) == (buffer.write == nullptr))) {
        result.error = ERROR_INVALID_PARAMETER;
        return false;
    }
    if (ResetEvent(overlapped_.hEvent) == FALSE) {
        result.error = GetLastError();
        return false;
    }
    auto* const event = overlapped_.hEvent;
    overlapped_ = {};
    overlapped_.hEvent = event;
    pipe_ = pipe;
    result = {};
    const auto success = buffer.read != nullptr
                             ? ReadFile(pipe, buffer.read, length, nullptr, &overlapped_)
                             : WriteFile(pipe, buffer.write, length, nullptr, &overlapped_);
    if (success != FALSE) {
        pending_ = true;
        return finish(result);
    }
    result.error = GetLastError();
    if (result.error == ERROR_IO_PENDING) {
        pending_ = true;
        return true;
    }
    pipe_ = INVALID_HANDLE_VALUE;
    return false;
}

bool pipe_operation::finish(io_result& result) noexcept {
    return complete(result, FALSE);
}

bool pipe_operation::complete(io_result& result, const BOOL wait) noexcept {
    result = {};
    if (!pending_ || !handle_valid(pipe_)) {
        result.error = ERROR_INVALID_PARAMETER;
        return false;
    }
    result.completed = GetOverlappedResult(pipe_, &overlapped_, &result.transferred, wait) != FALSE;
    if (!result.completed) {
        const auto error = GetLastError();
        if (error == ERROR_IO_INCOMPLETE && wait == FALSE) {
            return true;
        }
        result.error = error;
    }
    pending_ = false;
    pipe_ = INVALID_HANDLE_VALUE;
    return result.completed;
}

bool pipe_operation::cancel_and_wait(io_result& result) noexcept {
    if (pending_) {
        static_cast<void>(CancelIoEx(pipe_, &overlapped_));
    }
    return complete(result, TRUE);
}

HANDLE pipe_frame_reader::event_handle() const noexcept {
    return operation_.event_handle();
}

bool pipe_frame_reader::read_chunk(const HANDLE pipe, DWORD& error) noexcept {
    const auto remaining = frame_size_ - received_;
    io_result result{};
    const bool readable = operation_.pending() ? operation_.finish(result)
                                               : operation_.start_read(pipe,
                                                     buffer_.data() + received_,
                                                     static_cast<DWORD>(remaining),
                                                     result);
    if (!readable) {
        error = result.error;
        return false;
    }
    if (!result.completed) {
        error = WAIT_TIMEOUT;
        return false;
    }
    if (result.transferred == 0U || result.transferred > remaining) {
        error = ERROR_BROKEN_PIPE;
        return false;
    }
    received_ += result.transferred;
    return true;
}

bool pipe_frame_reader::poll(const HANDLE pipe,
    std::span<const std::uint8_t>& frame,
    DWORD& error) noexcept {
    frame = {};
    for (;;) {
        if (received_ < frame_size_ && !read_chunk(pipe, error)) {
            return false;
        }
        if (received_ < frame_size_) {
            continue;
        }
        if (frame_size_ == wire::header_size) {
            std::size_t payload{};
            if (!wire::payload_size(buffer_.data(), wire::header_size, payload)) {
                error = ERROR_INVALID_DATA;
                return false;
            }
            frame_size_ += payload;
            if (payload != 0U) {
                continue;
            }
        }
        frame = std::span{buffer_}.first(frame_size_);
        received_ = 0U;
        frame_size_ = wire::header_size;
        error = ERROR_SUCCESS;
        return true;
    }
}

void pipe_frame_reader::reset() noexcept {
    io_result ignored{};
    static_cast<void>(operation_.cancel_and_wait(ignored));
    received_ = 0U;
    frame_size_ = wire::header_size;
}

} // namespace inputnext::system_input::detail
