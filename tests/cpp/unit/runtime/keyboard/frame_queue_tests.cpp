#include "runtime/system_input/frame_queue.hpp"

#include "input/keyboard_events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <thread>
#include <vector>

namespace inputnext::keyboard::detail {
namespace {

[[nodiscard]] frame queued_frame(const std::uint64_t generation,
    const std::uint64_t connection) noexcept {
    return {.kind = frame_kind::activity,
        .generation = generation,
        .connection = connection,
        .observation_qpc = connection + 100U,
        .active = static_cast<std::uint32_t>(generation)};
}

void check_frame(const frame& actual, const frame& expected) {
    CHECK(actual.kind == expected.kind);
    CHECK(actual.generation == expected.generation);
    CHECK(actual.connection == expected.connection);
    CHECK(actual.observation_qpc == expected.observation_qpc);
    CHECK(actual.active == expected.active);
}

} // namespace

TEST_CASE("keyboard frame queue preserves its capacity and reuses slots in FIFO order",
    "[unit][runtime][keyboard]") {
    frame_queue queue;
    for (std::size_t index{}; index < frame_queue::capacity; ++index) {
        REQUIRE(queue.try_enqueue(queued_frame(1U, index + 1U)));
    }
    CHECK_FALSE(queue.try_enqueue(queued_frame(2U, 1U)));

    constexpr auto released_slots = frame_queue::capacity / 2U;
    for (std::size_t index{}; index < released_slots; ++index) {
        frame actual{};
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual, queued_frame(1U, index + 1U));
    }
    for (std::size_t index{}; index < released_slots; ++index) {
        REQUIRE(queue.try_enqueue(queued_frame(2U, index + 1U)));
    }
    CHECK_FALSE(queue.try_enqueue(queued_frame(3U, 1U)));

    for (std::size_t index = released_slots; index < frame_queue::capacity; ++index) {
        frame actual{};
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual, queued_frame(1U, index + 1U));
    }
    for (std::size_t index{}; index < released_slots; ++index) {
        frame actual{};
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual, queued_frame(2U, index + 1U));
    }

    frame empty{};
    CHECK_FALSE(queue.try_dequeue(empty));
}

TEST_CASE("keyboard frame queue delivers concurrent producer frames once and in order",
    "[unit][runtime][keyboard]") {
    constexpr std::size_t producer_count = 4U;
    constexpr std::size_t frames_per_producer = 2'048U;
    constexpr std::size_t expected_frames = producer_count * frames_per_producer;
    constexpr auto test_timeout = std::chrono::seconds{8};

    frame_queue queue;
    std::atomic<std::size_t> completed_producers{};
    std::vector<std::jthread> producers;
    producers.reserve(producer_count);
    for (std::size_t producer{}; producer < producer_count; ++producer) {
        producers.emplace_back([&, producer](const std::stop_token& stop) {
            for (std::size_t sequence{}; sequence < frames_per_producer; ++sequence) {
                const auto event = queued_frame(producer + 1U, sequence + 1U);
                while (!queue.try_enqueue(event)) {
                    if (stop.stop_requested()) {
                        return;
                    }
                    std::this_thread::yield();
                }
            }
            completed_producers.fetch_add(1U, std::memory_order_release);
        });
    }

    std::vector<frame> received;
    received.reserve(expected_frames);
    const auto deadline = std::chrono::steady_clock::now() + test_timeout;
    while (received.size() < expected_frames && std::chrono::steady_clock::now() < deadline) {
        frame event{};
        if (queue.try_dequeue(event)) {
            received.push_back(event);
        } else {
            std::this_thread::yield();
        }
    }

    for (auto& producer : producers) {
        producer.request_stop();
    }
    producers.clear();

    CHECK(completed_producers.load(std::memory_order_acquire) == producer_count);
    REQUIRE(received.size() == expected_frames);

    std::array<std::size_t, producer_count> last_sequence{};
    for (const auto& event : received) {
        REQUIRE(event.generation >= 1U);
        REQUIRE(event.generation <= producer_count);
        REQUIRE(event.connection >= 1U);
        REQUIRE(event.connection <= frames_per_producer);

        const auto producer = static_cast<std::size_t>(event.generation - 1U);
        const auto sequence = static_cast<std::size_t>(event.connection);
        CHECK(sequence > last_sequence[producer]);
        last_sequence[producer] = sequence;
        CHECK(event.active == event.generation);
        CHECK(event.observation_qpc == event.connection + 100U);
    }
    for (std::size_t producer{}; producer < producer_count; ++producer) {
        CHECK(last_sequence[producer] == frames_per_producer);
    }
}

} // namespace inputnext::keyboard::detail
