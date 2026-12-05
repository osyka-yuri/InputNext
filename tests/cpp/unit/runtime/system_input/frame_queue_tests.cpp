#include "runtime/system_input/frame_queue.hpp"

#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <thread>
#include <vector>

namespace inputnext::system_input::detail {
namespace {

[[nodiscard]] frame queued_frame(const std::uint64_t generation,
    const std::uint64_t connection) noexcept {
    return {.kind = frame_kind::observation,
        .generation = generation,
        .connection = connection,
        .observation_qpc = connection + 100U,
        .active = generation,
        .held = held_update::replace};
}

[[nodiscard]] frame queued_move(const std::uint64_t connection) noexcept {
    return {.kind = frame_kind::move,
        .generation = 1U,
        .connection = connection,
        .observation_qpc = connection + 100U,
        .dx = static_cast<std::int32_t>(connection),
        .dy = -static_cast<std::int32_t>(connection)};
}

[[nodiscard]] frame queued_gesture(const std::uint64_t connection,
    const input::system_binding_kind kind = input::system_binding_kind::swipe_left) noexcept {
    return {.kind = frame_kind::observation,
        .generation = 1U,
        .connection = connection,
        .observation_qpc = connection + 100U,
        .tap_token = kind == input::system_binding_kind::tap ? 17U : 0U,
        .gesture = kind};
}

[[nodiscard]] frame queued_wheel(const std::uint64_t connection) noexcept {
    return {.kind = frame_kind::observation,
        .generation = 1U,
        .connection = connection,
        .observation_qpc = connection + 100U,
        .wheel_edges = 1U};
}

[[nodiscard]] frame queued_scroll(const std::uint64_t connection) noexcept {
    return {.kind = frame_kind::scroll,
        .generation = 1U,
        .connection = connection,
        .observation_qpc = connection + 100U,
        .scroll_steps = 1,
        .axis = wheel_axis::vertical};
}

void check_frame(const frame& actual, const frame& expected) {
    CHECK(actual.kind == expected.kind);
    CHECK(actual.generation == expected.generation);
    CHECK(actual.connection == expected.connection);
    CHECK(actual.observation_qpc == expected.observation_qpc);
    CHECK(actual.held == expected.held);
    CHECK(actual.active == expected.active);
    CHECK(actual.wheel_edges == expected.wheel_edges);
    CHECK(actual.dx == expected.dx);
    CHECK(actual.dy == expected.dy);
    CHECK(actual.gesture == expected.gesture);
    CHECK(actual.tap_token == expected.tap_token);
    CHECK(actual.scroll_steps == expected.scroll_steps);
    CHECK(actual.axis == expected.axis);
    CHECK(actual.drag == expected.drag);
}

} // namespace

TEST_CASE("system input frame queue preserves its capacity and reuses slots in FIFO order",
    "[unit][runtime][system-input]") {
    const auto queue_storage = std::make_unique<frame_queue>();
    auto& queue = *queue_storage;
    for (std::size_t index{}; index < frame_queue::capacity; ++index) {
        REQUIRE(queue.try_enqueue(queued_frame(1U, index + 1U)));
    }
    CHECK_FALSE(queue.try_enqueue(queued_frame(2U, 1U)));
    CHECK_FALSE(queue.try_enqueue(queued_move(1U)));

    constexpr auto released_slots = frame_queue::capacity / 2U;
    for (std::size_t index{}; index < released_slots; ++index) {
        queued_input actual{};
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual.value, queued_frame(1U, index + 1U));
    }
    for (std::size_t index{}; index < released_slots; ++index) {
        REQUIRE(queue.try_enqueue(queued_frame(2U, index + 1U)));
    }
    CHECK_FALSE(queue.try_enqueue(queued_frame(3U, 1U)));

    for (std::size_t index = released_slots; index < frame_queue::capacity; ++index) {
        queued_input actual{};
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual.value, queued_frame(1U, index + 1U));
    }
    for (std::size_t index{}; index < released_slots; ++index) {
        queued_input actual{};
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual.value, queued_frame(2U, index + 1U));
    }

    queued_input empty{};
    CHECK_FALSE(queue.try_dequeue(empty));
    for (std::size_t index{}; index < frame_queue::motion_capacity; ++index) {
        CHECK(queue.try_enqueue(queued_move(index + 1U)));
    }
}

TEST_CASE("system input frame queue caps waiting motion and reuses slots in mixed FIFO order",
    "[unit][runtime][system-input]") {
    const auto queue_storage = std::make_unique<frame_queue>();
    auto& queue = *queue_storage;
    for (std::size_t index{}; index < frame_queue::motion_capacity; ++index) {
        REQUIRE(queue.try_enqueue(queued_move(index + 1U)));
    }
    CHECK_FALSE(queue.try_enqueue(queued_move(frame_queue::motion_capacity + 1U)));

    const auto discrete_count = frame_queue::capacity - frame_queue::motion_capacity;
    for (std::size_t index{}; index < discrete_count; ++index) {
        REQUIRE(queue.try_enqueue(queued_frame(2U, index + 1U)));
    }
    CHECK_FALSE(queue.try_enqueue(queued_frame(3U, 1U)));

    queued_input actual{};
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_move(1U));
    REQUIRE(queue.try_enqueue(queued_move(frame_queue::motion_capacity + 1U)));
    CHECK_FALSE(queue.try_enqueue(queued_frame(3U, 2U)));

    for (std::size_t index = 1U; index < frame_queue::motion_capacity; ++index) {
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual.value, queued_move(index + 1U));
    }
    for (std::size_t index{}; index < discrete_count; ++index) {
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual.value, queued_frame(2U, index + 1U));
    }
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_move(frame_queue::motion_capacity + 1U));
    CHECK_FALSE(queue.try_dequeue(actual));

    REQUIRE(queue.try_enqueue(queued_move(frame_queue::motion_capacity + 2U)));
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_move(frame_queue::motion_capacity + 2U));
    CHECK_FALSE(queue.try_dequeue(actual));
}

TEST_CASE("system input frame queue shares the motion quota between moves and scrolls",
    "[unit][runtime][system-input]") {
    const auto queue_storage = std::make_unique<frame_queue>();
    auto& queue = *queue_storage;
    REQUIRE(queue.try_enqueue(queued_move(1U)));
    REQUIRE(queue.try_enqueue(queued_scroll(2U)));
    REQUIRE(queue.try_enqueue(queued_move(3U)));
    REQUIRE(queue.try_enqueue(queued_scroll(4U)));
    CHECK_FALSE(queue.try_enqueue(queued_move(5U)));

    queued_input actual{};
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_move(1U));
    REQUIRE(queue.try_enqueue(queued_scroll(5U)));
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_scroll(2U));
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_move(3U));
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_scroll(4U));
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_scroll(5U));
    CHECK_FALSE(queue.try_dequeue(actual));
}

TEST_CASE("system input frame queue does not charge gestures against the motion limit",
    "[unit][runtime][system-input]") {
    const auto queue_storage = std::make_unique<frame_queue>();
    auto& queue = *queue_storage;
    for (std::size_t index{}; index < frame_queue::motion_capacity; ++index) {
        REQUIRE(queue.try_enqueue(queued_move(index + 1U)));
    }
    for (std::size_t index{}; index < frame_queue::motion_capacity; ++index) {
        REQUIRE(queue.try_enqueue(queued_gesture(index + 20U)));
    }

    const auto remaining_capacity = frame_queue::capacity - (2U * frame_queue::motion_capacity);
    for (std::size_t index{}; index < remaining_capacity; ++index) {
        REQUIRE(queue.try_enqueue(queued_frame(2U, index + 1U)));
    }
    CHECK_FALSE(queue.try_enqueue(queued_move(100U)));
    CHECK_FALSE(queue.try_enqueue(queued_gesture(100U)));

    queued_input actual{};
    for (std::size_t index{}; index < frame_queue::motion_capacity; ++index) {
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual.value, queued_move(index + 1U));
    }
    for (std::size_t index{}; index < frame_queue::motion_capacity; ++index) {
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual.value, queued_gesture(index + 20U));
    }
    for (std::size_t index{}; index < remaining_capacity; ++index) {
        REQUIRE(queue.try_dequeue(actual));
        check_frame(actual.value, queued_frame(2U, index + 1U));
    }
    CHECK_FALSE(queue.try_dequeue(actual));
}

TEST_CASE("system input frame queue cancels waiting pointer input and preserves discrete order on "
          "pointer loss",
    "[unit][runtime][system-input]") {
    const auto queue_storage = std::make_unique<frame_queue>();
    auto& queue = *queue_storage;
    const auto activity = queued_frame(1U, 12U);
    const frame lost{.kind = frame_kind::pointer_lost, .generation = 1U, .connection = 10U};
    const frame ready{.kind = frame_kind::pointer_ready,
        .generation = 1U,
        .connection = 10U,
        .observation_qpc = 104U};
    REQUIRE(queue.try_enqueue(queued_move(10U)));
    queued_input before_write{};
    REQUIRE(queue.try_dequeue(before_write));
    REQUIRE(queue.is_current(before_write));
    REQUIRE(queue.try_enqueue(queued_move(10U)));
    REQUIRE(queue.try_enqueue(queued_gesture(10U)));
    REQUIRE(queue.try_enqueue(activity));
    REQUIRE(queue.try_enqueue(queued_wheel(10U)));
    REQUIRE(queue.try_enqueue(lost));
    REQUIRE(queue.try_enqueue(ready));
    REQUIRE(queue.try_enqueue(queued_move(10U)));

    CHECK_FALSE(queue.is_current(before_write));
    queued_input actual{};
    REQUIRE(queue.try_dequeue(actual));
    CHECK_FALSE(queue.is_current(actual));
    REQUIRE(queue.try_dequeue(actual));
    CHECK_FALSE(queue.is_current(actual));
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, activity);
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_wheel(10U));
    CHECK(queue.is_current(actual));
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, lost);
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, ready);
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, queued_move(10U));
    CHECK(queue.is_current(actual));
    CHECK_FALSE(queue.try_dequeue(actual));
}

TEST_CASE("system input frame queue cancel invalidates contact actions but keeps drag cleanup",
    "[unit][runtime][system-input]") {
    const auto queue_storage = std::make_unique<frame_queue>();
    auto& queue = *queue_storage;
    const frame drag_begin{.kind = frame_kind::drag,
        .generation = 1U,
        .connection = 7U,
        .observation_qpc = 107U,
        .tap_token = 99U,
        .drag = drag_phase::begin};
    const frame drag_cancel{.kind = frame_kind::drag,
        .generation = 1U,
        .connection = 7U,
        .tap_token = 99U,
        .drag = drag_phase::cancel};
    REQUIRE(queue.try_enqueue(queued_move(7U)));
    REQUIRE(queue.try_enqueue(queued_scroll(7U)));
    REQUIRE(queue.try_enqueue(queued_gesture(7U, input::system_binding_kind::tap)));
    REQUIRE(queue.try_enqueue(drag_begin));
    REQUIRE(queue.try_enqueue(drag_cancel));

    queued_input actual{};
    for (std::size_t index{}; index < 4U; ++index) {
        REQUIRE(queue.try_dequeue(actual));
        CHECK_FALSE(queue.is_current(actual));
    }
    REQUIRE(queue.try_dequeue(actual));
    check_frame(actual.value, drag_cancel);
    CHECK(queue.is_current(actual));
    CHECK_FALSE(queue.try_dequeue(actual));

    // Dequeuing stale movement still returns each shared motion slot.
    REQUIRE(queue.try_enqueue(queued_move(8U)));
    REQUIRE(queue.try_enqueue(queued_scroll(9U)));
    REQUIRE(queue.try_enqueue(queued_move(10U)));
    REQUIRE(queue.try_enqueue(queued_scroll(11U)));
    CHECK_FALSE(queue.try_enqueue(queued_move(12U)));
}

TEST_CASE("system input frame queue marks only the gesture stale in a mandatory observation",
    "[unit][runtime][system-input]") {
    const auto queue_storage = std::make_unique<frame_queue>();
    auto& queue = *queue_storage;
    const frame composite{.kind = frame_kind::observation,
        .generation = 1U,
        .connection = 2U,
        .observation_qpc = 102U,
        .tap_token = 17U,
        .held = held_update::drop_touch,
        .gesture = input::system_binding_kind::tap};
    CHECK_FALSE(is_expendable(composite));
    REQUIRE(queue.try_enqueue(composite));
    REQUIRE(
        queue.try_enqueue({.kind = frame_kind::pointer_lost, .generation = 1U, .connection = 2U}));

    queued_input actual{};
    REQUIRE(queue.try_dequeue(actual));
    REQUIRE_FALSE(queue.is_current(actual));
    actual.value = without_gesture(actual.value);
    CHECK(queue.is_current(actual));
    CHECK(has_observation_effects(actual.value));
    CHECK_FALSE(is_expendable(actual.value));
    CHECK(actual.value.held == held_update::drop_touch);
    CHECK(actual.value.observation_qpc == 0U);
    CHECK(actual.value.tap_token == 0U);
}

TEST_CASE("system input frame queue delivers concurrent producer frames once and in order",
    "[unit][runtime][system-input]") {
    constexpr std::size_t producer_count = 4U;
    constexpr std::size_t frames_per_producer = 2'048U;
    constexpr std::size_t expected_frames = producer_count * frames_per_producer;
    constexpr auto test_timeout = std::chrono::seconds{8};

    const auto queue_storage = std::make_unique<frame_queue>();
    auto& queue = *queue_storage;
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
        queued_input event{};
        if (queue.try_dequeue(event)) {
            received.push_back(event.value);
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

} // namespace inputnext::system_input::detail
