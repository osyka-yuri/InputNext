#include "transport.hpp"
#include "pipe_io.hpp"
#include "wire.hpp"

#include <Windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace inputnext::system_input::detail {

transport::~transport() noexcept {
    close();
}

bool transport::adopt_connection(unique_handle&& pipe, unique_handle&& process) noexcept {
    if (!writer_.valid() || !handle_valid(reader_.event_handle())) {
        return false;
    }
    close();
    pipe_ = std::move(pipe);
    process_ = std::move(process);
    return true;
}

bool transport::write_frame(const wire::frame_buffer& frame,
    const std::size_t size,
    const HANDLE cancellation,
    const DWORD timeout_ms,
    DWORD& error) noexcept {
    if (!handle_valid(pipe_.get()) || size < wire::header_size || size > frame.size()) {
        error = ERROR_INVALID_PARAMETER;
        return false;
    }
    return write_wire_frame(writer_,
        {.pipe = pipe_.get(), .process = process_.get(), .cancellation = cancellation},
        std::span{frame}.first(size),
        pipe_clock::now() + std::chrono::milliseconds{timeout_ms},
        error);
}

bool transport::peer_alive() const noexcept {
    return handle_valid(process_.get()) && WaitForSingleObject(process_.get(), 0U) == WAIT_TIMEOUT;
}

HANDLE transport::process_handle() const noexcept {
    return process_.get();
}

HANDLE transport::read_event() const noexcept {
    return reader_.event_handle();
}

bool transport::poll_frame(std::span<const std::uint8_t>& frame, DWORD& error) noexcept {
    return reader_.poll(pipe_.get(), frame, error);
}

void transport::close() noexcept {
    if (handle_valid(pipe_.get())) {
        reader_.reset();
    }
    pipe_.reset();
    process_.reset();
}

} // namespace inputnext::system_input::detail
