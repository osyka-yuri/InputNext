#pragma once

#include "input/system_input_events.hpp"

#include <filesystem>
#include <memory>

namespace inputnext::input {
class program;
}

namespace inputnext::system_input {

class bridge final : public input_sink {
public:
    [[nodiscard]] static std::shared_ptr<bridge> create(std::filesystem::path executable,
        const input::program& mappings) noexcept;

    bridge(const bridge&) = delete;
    bridge& operator=(const bridge&) = delete;
    bridge(bridge&&) = delete;
    bridge& operator=(bridge&&) = delete;
    ~bridge() noexcept override;

    void start() noexcept;
    void close() noexcept;

    [[nodiscard]] std::uint64_t grant() const noexcept override;
    void submit(const frame& event) noexcept override;
    void reset(std::uint64_t generation) noexcept override;

private:
    struct shared_state;
    explicit bridge(std::shared_ptr<shared_state> state) noexcept;

    std::shared_ptr<shared_state> state_;
};

} // namespace inputnext::system_input
