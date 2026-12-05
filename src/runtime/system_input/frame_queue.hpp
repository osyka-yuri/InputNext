#pragma once

#include "input/system_input_events.hpp"

#include <array>
#include <atomic>
#include <cstddef>

namespace inputnext::system_input::detail {

struct queued_input final {
    frame value{};
    std::size_t pointer_epoch{};
};

class frame_queue final {
public:
    static constexpr std::size_t capacity{256U};
    // Cap pending moves and scrolls together to leave room for other frames.
    static constexpr std::size_t motion_capacity{4U};

    frame_queue() noexcept;

    // Multiple producers publish before the caller signals the single consumer.
    // Enqueue may fail when the queue is full or the bounded retry budget is exhausted.
    [[nodiscard]] bool try_enqueue(const frame& event) noexcept;
    [[nodiscard]] bool try_dequeue(queued_input& output) noexcept;
    // Check again at the write decision, since a loss can arrive after dequeue.
    [[nodiscard]] bool is_current(const queued_input& input) const noexcept;

private:
    struct slot final {
        std::atomic<std::size_t> sequence;
        queued_input input{};
    };

    static constexpr std::size_t enqueue_attempt_limit{16U};

    std::array<slot, capacity> slots_{};
    std::atomic<std::size_t> enqueue_position_;
    std::atomic<std::size_t> pending_motion_;
    std::atomic<std::size_t> pointer_epoch_;
    std::size_t dequeue_position_{};

    [[nodiscard]] bool reserve_motion_slot() noexcept;
    void release_motion_slot() noexcept;
};

} // namespace inputnext::system_input::detail
