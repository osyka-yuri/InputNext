#pragma once

#include "input/keyboard_events.hpp"

#include <array>
#include <atomic>
#include <cstddef>

namespace inputnext::keyboard::detail {

class frame_queue final {
public:
    static constexpr std::size_t capacity{256U};

    frame_queue() noexcept;

    // Multiple producers publish before the caller signals the single consumer.
    // Enqueue may fail when the queue is full or the bounded retry budget is exhausted.
    [[nodiscard]] bool try_enqueue(const frame& event) noexcept;
    [[nodiscard]] bool try_dequeue(frame& output) noexcept;

private:
    struct slot final {
        std::atomic<std::size_t> sequence;
        frame value{};
    };

    static constexpr std::size_t enqueue_attempt_limit{16U};

    std::array<slot, capacity> slots_{};
    std::atomic<std::size_t> enqueue_position_;
    std::size_t dequeue_position_{};
};

} // namespace inputnext::keyboard::detail
