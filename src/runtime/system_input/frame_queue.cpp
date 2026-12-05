#include "frame_queue.hpp"

#include "input/system_input_events.hpp"

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace inputnext::system_input::detail {

static_assert(sizeof(std::size_t) == sizeof(std::intptr_t));
static_assert(std::atomic<std::size_t>::is_always_lock_free);

frame_queue::frame_queue() noexcept {
    for (std::size_t index{}; index < slots_.size(); ++index) {
        slots_[index].sequence.store(index, std::memory_order_relaxed);
    }
}

bool frame_queue::try_enqueue(const frame& event) noexcept {
    const auto is_motion_frame = is_motion(event);
    if (invalidates_contact_actions(event)) {
        // One selected source submits pointer events in order. Cancel its waiting
        // actions without rearranging controls or other producers' discrete events.
        static_cast<void>(pointer_epoch_.fetch_add(1U, std::memory_order_acq_rel));
    }
    if (is_motion_frame && !reserve_motion_slot()) {
        return false;
    }
    const auto pointer_epoch =
        is_contact_action(event) ? pointer_epoch_.load(std::memory_order_acquire) : 0U;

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
                slot.input = {.value = event, .pointer_epoch = pointer_epoch};
                slot.sequence.store(position + 1U, std::memory_order_release);
                return true;
            }
            continue;
        }
        if (difference < 0) {
            if (is_motion_frame) {
                release_motion_slot();
            }
            return false;
        }
        position = enqueue_position_.load(std::memory_order_relaxed);
    }
    if (is_motion_frame) {
        release_motion_slot();
    }
    return false;
}

bool frame_queue::try_dequeue(queued_input& output) noexcept {
    const auto position = dequeue_position_;
    auto& slot = slots_[position % capacity];
    const auto slot_sequence = slot.sequence.load(std::memory_order_acquire);
    const auto difference = std::bit_cast<std::intptr_t>(slot_sequence - (position + 1U));
    if (difference != 0) {
        return false;
    }
    output = slot.input;
    slot.sequence.store(position + capacity, std::memory_order_release);
    dequeue_position_ = position + 1U;
    if (is_motion(output.value)) {
        release_motion_slot();
    }
    return true;
}

bool frame_queue::is_current(const queued_input& input) const noexcept {
    return !is_contact_action(input.value) ||
           input.pointer_epoch == pointer_epoch_.load(std::memory_order_acquire);
}

bool frame_queue::reserve_motion_slot() noexcept {
    auto pending = pending_motion_.load(std::memory_order_relaxed);
    for (std::size_t attempt{}; attempt < motion_capacity && pending < motion_capacity; ++attempt) {
        if (pending_motion_.compare_exchange_weak(pending,
                pending + 1U,
                std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

void frame_queue::release_motion_slot() noexcept {
    static_cast<void>(pending_motion_.fetch_sub(1U, std::memory_order_acq_rel));
}

} // namespace inputnext::system_input::detail
