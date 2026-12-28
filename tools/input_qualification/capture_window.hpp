#pragma once

#include <chrono>
#include <optional>

namespace inputnext::input_qualification::diagnostic {

// Bound discovery separately. Only the first accepted callback starts the requested duration.
class capture_window final {
public:
    using clock = std::chrono::steady_clock;
    using time_point = clock::time_point;
    static constexpr auto startup_timeout = std::chrono::seconds{5};

    capture_window(time_point start, std::chrono::seconds duration) noexcept
        : start_(start),
          duration_(duration) {}

    [[nodiscard]] bool accept(time_point arrival) noexcept {
        if (arrival >= deadline()) {
            return false;
        }
        if (!started()) {
            first_ = arrival;
        }
        last_ = arrival;
        return true;
    }

    [[nodiscard]] bool started() const noexcept { return first_.has_value(); }

    [[nodiscard]] time_point deadline() const noexcept {
        return first_ ? *first_ + duration_ : start_ + startup_timeout;
    }

    [[nodiscard]] std::chrono::microseconds startup_wait(time_point stopped) const noexcept {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            first_.value_or(stopped) - start_);
    }

    [[nodiscard]] std::chrono::microseconds callback_span() const noexcept {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            last_ - first_.value_or(last_));
    }

private:
    time_point start_;
    std::chrono::seconds duration_;
    std::optional<time_point> first_;
    time_point last_;
};

} // namespace inputnext::input_qualification::diagnostic
