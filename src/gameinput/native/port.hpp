#pragma once

#include "gameinput/input_profile.hpp"
#include "gameinput/reading_capture.hpp"
#include "gameinput/reading_parts.hpp"
#include "history/reader_observation.hpp"
#include "input/touch_resolver.hpp"
#include "raw_output_report.hpp"
#include "rumble_endpoint.hpp"
#include <inputnext/device_metadata.hpp>
#include <inputnext/output_execution.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

namespace inputnext::gameinput_detail {

class native_history_cursor;

struct native_device_handle final {
    void* value{};

    [[nodiscard]] constexpr bool valid() const noexcept { return value != nullptr; }

    friend constexpr bool operator==(const native_device_handle&,
        const native_device_handle&) noexcept = default;
};

struct native_callback_token final {
    std::uint64_t value{};

    [[nodiscard]] constexpr bool valid() const noexcept { return value != 0U; }

    friend constexpr bool operator==(const native_callback_token&,
        const native_callback_token&) noexcept = default;
};

enum class native_device_event : std::uint8_t {
    connected,
    disconnected,
    haptic_info_updated,
};

using device_delivery = void (*)(void* owner,
    native_device_handle device,
    native_device_event event) noexcept;
using reading_delivery = void (*)(void* owner, const reading_parts& parts) noexcept;

// Runtime-owned context addresses remain stable until unregister succeeds. Delivery functions run
// inline on the GameInput callback thread and must not allocate, log, query OS metadata, or perform
// lifecycle operations.
struct native_device_callback_context final {
    void* owner{};
    device_delivery deliver{};
};

struct native_reading_callback_context final {
    void* owner{};
    reading_delivery deliver{};
    // Frozen for the lifetime of the registered callback. The native adapter uses this only to
    // choose which cached reading views to extract; it never qualifies a device from this value.
    native_input_profile input_profile{};
    reading_capture capture{};
};

enum class native_reading_lane : std::uint8_t {
    gamepad,
    system_button,
};

enum class native_failure_cause : std::uint8_t {
    load_failed,
    api_unavailable,
    initialization_failed,
    registration_failed,
    no_current_reading,
    device_disconnected,
    resource_exhausted,
    clock_discontinuity,
    native_failure,
};

struct native_failure final {
    native_failure_cause cause{native_failure_cause::native_failure};
    std::uint32_t native_code{};
    // GameInput normally clears the token on failed registration. Preserve a nonzero partial
    // token so the coordinator can drain it before the context is reused.
    native_callback_token partial_token{};
    input_fallback_reason input_reason{input_fallback_reason::none};
};

template <typename T>
using native_result = std::expected<T, native_failure>;

class native_gameinput {
public:
    virtual ~native_gameinput() = default;

    native_gameinput(const native_gameinput&) = delete;
    native_gameinput& operator=(const native_gameinput&) = delete;
    native_gameinput(native_gameinput&&) = delete;
    native_gameinput& operator=(native_gameinput&&) = delete;

    [[nodiscard]] virtual native_result<void> initialize(
        const std::filesystem::path& runtime_library) = 0;
    [[nodiscard]] virtual native_result<native_callback_token> register_device_watch(
        native_device_callback_context& context) = 0;
    [[nodiscard]] virtual native_result<native_callback_token> register_device_rescan(
        native_device_callback_context& context) = 0;
    [[nodiscard]] virtual native_result<native_callback_token> register_reading_callback(
        native_device_handle device,
        native_reading_callback_context& context) = 0;
    [[nodiscard]] virtual bool unregister_callback(native_callback_token token) noexcept = 0;
    [[nodiscard]] virtual native_result<reading_parts> current(native_device_handle device,
        native_reading_lane lane) = 0;

    [[nodiscard]] virtual native_result<reading_parts> current(native_device_handle device,
        native_reading_lane lane,
        const native_input_profile& profile) {
        if (lane == native_reading_lane::gamepad &&
            profile.history == input_history_path::composite) {
            return std::unexpected(native_failure{
                .cause = native_failure_cause::api_unavailable,
            });
        }
        return current(device, lane);
    }

    [[nodiscard]] virtual native_result<std::unique_ptr<native_history_cursor>>
    create_history_cursor(native_device_handle device) = 0;

    [[nodiscard]] virtual native_result<std::unique_ptr<native_history_cursor>>
    create_history_cursor(native_device_handle device,
        const native_input_profile& profile,
        const input::touch_snapshot& touch_context);

    // Default remains the unqualified gamepad-only profile. Windows may inspect capabilities,
    // but a native grant requires an explicit, independently qualified profile.
    [[nodiscard]] virtual native_input_profile describe_input(native_device_handle device,
        bool capture_gyro,
        std::string_view cached_pnp_path) {
        static_cast<void>(device);
        static_cast<void>(capture_gyro);
        static_cast<void>(cached_pnp_path);
        return {};
    }

    [[nodiscard]] virtual std::optional<history_detail::source_clock_sample>
    sample_history_clock() noexcept {
        return std::nullopt;
    }

    [[nodiscard]] virtual native_result<std::uint64_t> performance_frequency() noexcept = 0;
    [[nodiscard]] virtual native_result<native_device_facts> facts(native_device_handle device) = 0;
    [[nodiscard]] virtual bool connected(native_device_handle device) noexcept = 0;
    [[nodiscard]] virtual native_result<std::unique_ptr<native_rumble_endpoint>>
    create_rumble_endpoint(native_device_handle device) = 0;

    [[nodiscard]] virtual raw_report_result create_raw_output_report(native_device_handle device,
        std::uint32_t report_id) {
        static_cast<void>(device);
        static_cast<void>(report_id);
        return std::unexpected(output::native_result{.status = output::native_status::unsupported});
    }

    virtual void retain(native_device_handle device) noexcept = 0;
    virtual void release(native_device_handle device) noexcept = 0;

protected:
    native_gameinput() = default;
};

[[nodiscard]] std::unique_ptr<native_gameinput> make_native_gameinput();

} // namespace inputnext::gameinput_detail
