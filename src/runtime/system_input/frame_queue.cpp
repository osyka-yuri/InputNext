#include "frame_queue.hpp"

#include "input/keyboard_events.hpp"

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace inputnext::keyboard::detail {

static_assert(sizeof(std::size_t) == sizeof(std::intptr_t));
static_assert(std::atomic<std::size_t>::is_always_lock_free);

frame_queue::frame_queue() noexcept {
    for (std::size_t index{}; index < slots_.size(); ++index) {
        slots_[index].sequence.store(index, std::memory_order_relaxed);
    }
}

bool frame_queue::try_enqueue(const frame& event) noexcept {
    auto position = enqueue_position_.load(std::memory_order_relaxed);
    for (std::size_t attempt{}; attempt < enqueue_attempt_limit; ++attempt) {
        auto& slot = slots_[position % capacity];
        const auto slot_sequence = slot.sequence.load(std::memory_order_acquire);
        const auto difference = std::bit_cast<std::intptr_t>(slot_sequence - position);
        if (difference == 0) {
            if (enqueue_position_.compare_exchange_weak(position,
                    position + 1U,
                    std::memory_order_relaxed,
                    std::memory_order_relaxed)) {
                slot.value = event;
                slot.sequence.store(position + 1U, std::memory_order_release);
                return true;
            }
            continue;
        }
        if (difference < 0) {
            return false;
        }
        position = enqueue_position_.load(std::memory_order_relaxed);
    }
    return false;
}

bool frame_queue::try_dequeue(frame& output) noexcept {
    const auto position = dequeue_position_;
    auto& slot = slots_[position % capacity];
    const auto slot_sequence = slot.sequence.load(std::memory_order_acquire);
    const auto difference = std::bit_cast<std::intptr_t>(slot_sequence - (position + 1U));
    if (difference != 0) {
        return false;
    }
    output = slot.value;
    slot.sequence.store(position + capacity, std::memory_order_release);
    dequeue_position_ = position + 1U;
    return true;
}

} // namespace inputnext::keyboard::detail
