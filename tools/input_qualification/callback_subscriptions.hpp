#pragma once

#include <cstdint>
#include <optional>
#include <utility>

namespace inputnext::input_qualification::diagnostic {

// The callback context must outlive both tokens, including partial registrations on failure.
template <typename Unregister>
class callback_subscriptions final {
public:
    explicit callback_subscriptions(Unregister unregister_callback) noexcept
        : unregister_(std::move(unregister_callback)) {}

    ~callback_subscriptions() noexcept { drain(); }

    callback_subscriptions(const callback_subscriptions&) = delete;
    callback_subscriptions& operator=(const callback_subscriptions&) = delete;
    callback_subscriptions(callback_subscriptions&&) = delete;
    callback_subscriptions& operator=(callback_subscriptions&&) = delete;

    void record_device(bool succeeded, std::uint64_t token) noexcept {
        if (succeeded || token != 0U) {
            device_ = token;
        }
    }

    void record_reading(bool succeeded, std::uint64_t token) noexcept {
        if (succeeded || token != 0U) {
            reading_ = token;
        }
    }

    void drain() noexcept {
        stop(reading_);
        stop(device_);
    }

    [[nodiscard]] std::uint64_t unregistration_errors() const noexcept {
        return unregistration_errors_;
    }

private:
    void stop(std::optional<std::uint64_t>& token) noexcept {
        // On the main thread GameInput v4 drains synchronously. False means the
        // token was not registered, so retrying it cannot drain anything else.
        if (token && !unregister_(*token)) {
            ++unregistration_errors_;
        }
        token.reset();
    }

    Unregister unregister_;
    std::optional<std::uint64_t> reading_;
    std::optional<std::uint64_t> device_;
    std::uint64_t unregistration_errors_{};
};

} // namespace inputnext::input_qualification::diagnostic
