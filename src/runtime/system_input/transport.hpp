#pragma once

#include "pipe_io.hpp"
#include "wire.hpp"

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace inputnext::system_input::detail {

struct transport_failure final {
    std::uint32_t reason{};
    DWORD native_error{};
};

class transport final {
public:
    transport() noexcept = default;
    transport(const transport&) = delete;
    transport& operator=(const transport&) = delete;
    transport(transport&&) = delete;
    transport& operator=(transport&&) = delete;
    ~transport() noexcept;

    [[nodiscard]] static bool launch_and_connect(const std::filesystem::path& executable,
        const wire::handshake& hello,
        HANDLE cancellation,
        transport& output,
        transport_failure& failure) noexcept;

    [[nodiscard]] bool write_frame(const wire::frame_buffer& frame,
        std::size_t size,
        HANDLE cancellation,
        DWORD timeout_ms,
        DWORD& error) noexcept;

    [[nodiscard]] bool peer_alive() const noexcept;
    [[nodiscard]] HANDLE process_handle() const noexcept;
    [[nodiscard]] HANDLE read_event() const noexcept;
    // A successful poll borrows the frame until the next poll or close.
    [[nodiscard]] bool poll_frame(std::span<const std::uint8_t>& frame, DWORD& error) noexcept;
    void close() noexcept;

private:
    // A failed adoption leaves both handles with the bootstrap owner.
    [[nodiscard]] bool adopt_connection(unique_handle&& pipe, unique_handle&& process) noexcept;

    unique_handle pipe_;
    unique_handle process_;
    pipe_frame_reader reader_;
    pipe_operation writer_;
};

} // namespace inputnext::system_input::detail
