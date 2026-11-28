#pragma once

#include <cstdint>

namespace inputnext::keyboard {

enum class frame_kind : std::uint8_t { baseline, activity, touch_lost, retire };

struct frame final {
    frame_kind kind{};
    std::uint64_t generation{};
    std::uint64_t connection{};
    std::uint64_t observation_qpc{};
    std::uint32_t active{};
};

// Implementations must keep submit and reset bounded and nonblocking. They run inline on
// GameInput callback paths as well as during runtime maintenance.
class input_sink {
public:
    input_sink() = default;
    virtual ~input_sink() = default;

    input_sink(const input_sink&) = delete;
    input_sink& operator=(const input_sink&) = delete;
    input_sink(input_sink&&) = delete;
    input_sink& operator=(input_sink&&) = delete;

    [[nodiscard]] virtual std::uint64_t grant() const noexcept = 0;
    virtual void submit(const frame& event) noexcept = 0;
    virtual void reset(std::uint64_t generation) noexcept = 0;
};

} // namespace inputnext::keyboard
