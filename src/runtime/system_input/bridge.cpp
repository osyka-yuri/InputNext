#include "bridge.hpp"

#include "bridge_configuration.hpp"
#include "frame_queue.hpp"
#include "input/system_input_events.hpp"
#include "transport.hpp"
#include "wire.hpp"

#include <Windows.h>
#include <bcrypt.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>

namespace inputnext::system_input {
namespace {

struct failure_diagnostic final {
    const char* category{};
    std::uint32_t reason{};
    DWORD native_error{};
};

enum class service_result : std::uint8_t { idle, progressed, failed };

constexpr std::size_t reset_publish_attempt_limit{8U};
constexpr DWORD frame_write_timeout_ms{50U};
constexpr DWORD close_write_timeout_ms{50U};
constexpr auto discrete_max_age = std::chrono::milliseconds{250};
constexpr auto motion_max_age = std::chrono::milliseconds{20};
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);
static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

[[nodiscard]] bool handle_valid(const HANDLE handle) noexcept {
    return handle != nullptr && handle != INVALID_HANDLE_VALUE;
}

[[nodiscard]] const char* reason_name(const std::uint32_t reason) noexcept {
    switch (reason) {
    case wire::reason_bootstrap:
        return "bootstrap";
    case wire::reason_busy:
        return "busy";
    case wire::reason_abandoned_mutex:
        return "abandoned-mutex";
    case wire::reason_protocol:
        return "protocol";
    case wire::reason_delivery:
        return "delivery";
    default:
        return "unknown";
    }
}

void report_failure(const failure_diagnostic diagnostic) noexcept {
    try {
        std::string message{"InputNext system input: "};
        message += diagnostic.category;
        message += " (";
        message += reason_name(diagnostic.reason);
        message += ", native=";
        message += std::to_string(diagnostic.native_error);
        message += ")\n";
        OutputDebugStringA(message.c_str());
    } catch (...) {
        OutputDebugStringA("InputNext system input: bridge failure\n");
    }
}

[[nodiscard]] bool generate_nonce(std::array<std::uint8_t, 16U>& nonce) noexcept {
    return BCryptGenRandom(nullptr,
               nonce.data(),
               static_cast<ULONG>(nonce.size()),
               BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
}

[[nodiscard]] bool is_fresh(const frame& event,
    const std::uint64_t frequency,
    const std::chrono::milliseconds maximum_age_duration) noexcept {
    LARGE_INTEGER current{};
    if (event.observation_qpc == 0U || frequency == 0U || maximum_age_duration.count() <= 0 ||
        QueryPerformanceCounter(&current) == FALSE || current.QuadPart <= 0) {
        return false;
    }
    const auto now = static_cast<std::uint64_t>(current.QuadPart);
    if (event.observation_qpc > now) {
        return false;
    }
    const auto maximum_age_ms = static_cast<std::uint64_t>(maximum_age_duration.count());
    const auto fraction = 1000U / maximum_age_ms;
    const auto maximum_age_ticks = (frequency / fraction) + (frequency % fraction == 0U ? 0U : 1U);
    return now - event.observation_qpc < maximum_age_ticks;
}

[[nodiscard]] bool observation_is_fresh(const frame& event,
    const std::uint64_t frequency) noexcept {
    switch (event.kind) {
    case frame_kind::move:
    case frame_kind::scroll:
        return is_fresh(event, frequency, motion_max_age);
    case frame_kind::baseline:
    case frame_kind::pointer_ready:
        return is_fresh(event, frequency, discrete_max_age);
    case frame_kind::observation:
        return (event.held == held_update::drop_touch && !has_gesture(event)) ||
               is_fresh(event, frequency, discrete_max_age);
    case frame_kind::drag:
        return event.drag != drag_phase::begin || is_fresh(event, frequency, discrete_max_age);
    case frame_kind::retire:
    case frame_kind::pointer_lost:
        return true;
    }
    return false;
}

[[nodiscard]] wire::kind source_kind(const frame& event) noexcept {
    switch (event.kind) {
    case frame_kind::baseline:
        return wire::kind::baseline;
    case frame_kind::observation:
        return wire::kind::observation;
    case frame_kind::pointer_ready:
        return wire::kind::pointer_ready;
    case frame_kind::retire:
        return wire::kind::retire;
    case frame_kind::pointer_lost:
        return wire::kind::pointer_lost;
    case frame_kind::move:
        return wire::kind::move;
    case frame_kind::scroll:
        return wire::kind::scroll;
    case frame_kind::drag:
        return wire::kind::drag;
    }
    return wire::kind::invalid;
}

[[nodiscard]] bool write_message(detail::transport& connection,
    const wire::message& message,
    HANDLE cancellation,
    const DWORD timeout_ms,
    DWORD& error) noexcept {
    wire::frame_buffer encoded;
    std::size_t encoded_size{};
    if (!wire::encode(message, encoded, encoded_size)) {
        error = ERROR_INVALID_DATA;
        return false;
    }
    return connection.write_frame(encoded, encoded_size, cancellation, timeout_ms, error);
}

} // namespace

struct bridge::shared_state final : std::enable_shared_from_this<shared_state> {
    shared_state(const shared_state&) = delete;
    shared_state& operator=(const shared_state&) = delete;
    shared_state(shared_state&&) = delete;
    shared_state& operator=(shared_state&&) = delete;

    explicit shared_state(std::filesystem::path executable_path,
        const detail::bridge_configuration& config,
        const std::uint64_t qpc_frequency) noexcept
        : executable(std::move(executable_path)),
          configuration(config),
          frequency(qpc_frequency),
          boot_cancel(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          queue_ready(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}

    ~shared_state() noexcept {
        if (handle_valid(boot_cancel)) {
            static_cast<void>(CloseHandle(boot_cancel));
        }
        if (handle_valid(queue_ready)) {
            static_cast<void>(CloseHandle(queue_ready));
        }
    }

    [[nodiscard]] bool valid() const noexcept {
        return handle_valid(boot_cancel) && handle_valid(queue_ready);
    }

    void request_reset(const std::uint64_t generation) noexcept {
        if (generation == 0U) {
            return;
        }
        auto expected = generation;
        if (current_generation.compare_exchange_strong(expected,
                0U,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            auto pending = pending_reset.load(std::memory_order_acquire);
            for (std::size_t attempt{}; attempt < reset_publish_attempt_limit; ++attempt) {
                if (pending >= generation) {
                    return;
                }
                if (pending_reset.compare_exchange_weak(pending,
                        generation,
                        std::memory_order_release,
                        std::memory_order_acquire)) {
                    static_cast<void>(SetEvent(queue_ready));
                    return;
                }
            }
            terminate_link.store(true, std::memory_order_release);
            static_cast<void>(SetEvent(queue_ready));
        }
    }

    [[nodiscard]] bool started() noexcept {
        bool expected{};
        return worker_started.compare_exchange_strong(expected,
            true,
            std::memory_order_acq_rel,
            std::memory_order_acquire);
    }

    void launch() noexcept {
        if (!valid() || closing.load(std::memory_order_acquire) || !started()) {
            return;
        }
        try {
            auto self = shared_from_this();
            std::thread worker{[self = std::move(self)] noexcept { self->run(); }};
            // The production query front pins the runtime DLL before creating the session owner.
            worker.detach();
        } catch (...) {
            current_generation.store(0U, std::memory_order_release);
            report_failure({.category = "worker-start",
                .reason = wire::reason_bootstrap,
                .native_error = ERROR_NOT_ENOUGH_MEMORY});
        }
    }

    void close() noexcept {
        closing.store(true, std::memory_order_release);
        current_generation.store(0U, std::memory_order_release);
        if (handle_valid(boot_cancel)) {
            static_cast<void>(SetEvent(boot_cancel));
        }
    }

    [[nodiscard]] bool write(const wire::message& message,
        detail::transport& connection,
        const DWORD timeout,
        DWORD& error) noexcept {
        const auto is_closing = closing.load(std::memory_order_acquire);
        if (is_closing && message.type != wire::kind::reset && message.type != wire::kind::close) {
            error = ERROR_CANCELLED;
            return false;
        }
        return write_message(connection,
            message,
            is_closing ? nullptr : boot_cancel,
            timeout,
            error);
    }

    [[nodiscard]] bool write_encoded(const wire::frame_buffer& encoded,
        const std::size_t encoded_size,
        detail::transport& connection,
        const DWORD timeout,
        DWORD& error) noexcept {
        const auto is_closing = closing.load(std::memory_order_acquire);
        if (is_closing) {
            error = ERROR_CANCELLED;
            return false;
        }
        return connection.write_frame(encoded, encoded_size, boot_cancel, timeout, error);
    }

    [[nodiscard]] bool process_incoming(const wire::message& message,
        detail::transport& connection,
        std::uint64_t& highest_generation) noexcept {
        DWORD error{};
        switch (message.type) {
        case wire::kind::invalid:
            report_failure({.category = "peer-protocol",
                .reason = wire::reason_protocol,
                .native_error = ERROR_INVALID_DATA});
            return false;
        case wire::kind::ping: {
            wire::message pong{};
            pong.type = wire::kind::pong;
            pong.sequence = message.sequence;
            if (!write(pong, connection, frame_write_timeout_ms, error)) {
                report_failure({.category = "ping-response",
                    .reason = wire::reason_protocol,
                    .native_error = error});
                return false;
            }
            return true;
        }
        case wire::kind::grant:
            if (message.generation <= highest_generation) {
                report_failure({.category = "grant-order",
                    .reason = wire::reason_protocol,
                    .native_error = ERROR_INVALID_DATA});
                return false;
            }
            highest_generation = message.generation;
            sequence = 0U;
            current_generation.store(message.generation, std::memory_order_release);
            recovery_error_reported = false;
            return true;
        case wire::kind::revoke: {
            const auto current = current_generation.load(std::memory_order_acquire);
            if (message.generation == current) {
                current_generation.store(0U, std::memory_order_release);
                return true;
            }
            if (message.generation <= highest_generation) {
                return true;
            }
            report_failure({.category = "revoke-generation",
                .reason = wire::reason_protocol,
                .native_error = ERROR_INVALID_DATA});
            return false;
        }
        case wire::kind::error:
            current_generation.store(0U, std::memory_order_release);
            if (message.reason == wire::reason_delivery) {
                if (!recovery_error_reported) {
                    report_failure({.category = "delivery-revoked",
                        .reason = message.reason,
                        .native_error = message.native_error});
                    recovery_error_reported = true;
                }
                return true;
            }
            report_failure({.category = "peer-rejected",
                .reason = message.reason,
                .native_error = message.native_error});
            return false;
        case wire::kind::hello:
        case wire::kind::ready:
        case wire::kind::pong:
        case wire::kind::baseline:
        case wire::kind::observation:
        case wire::kind::retire:
        case wire::kind::pointer_ready:
        case wire::kind::pointer_lost:
        case wire::kind::move:
        case wire::kind::scroll:
        case wire::kind::drag:
        case wire::kind::reset:
        case wire::kind::close:
            report_failure({.category = "peer-protocol",
                .reason = wire::reason_protocol,
                .native_error = ERROR_INVALID_DATA});
            return false;
        }
        report_failure({.category = "peer-protocol",
            .reason = wire::reason_protocol,
            .native_error = ERROR_INVALID_DATA});
        return false;
    }

    [[nodiscard]] bool send_pending_reset(detail::transport& connection,
        const std::uint64_t generation,
        const bool closing_now) noexcept {
        wire::message reset_message{};
        reset_message.type = wire::kind::reset;
        reset_message.generation = generation;
        DWORD error{};
        if (!write(reset_message,
                connection,
                closing_now ? close_write_timeout_ms : frame_write_timeout_ms,
                error)) {
            if (!closing_now) {
                report_failure({.category = "reset-write",
                    .reason = wire::reason_delivery,
                    .native_error = error});
            }
            return false;
        }
        return true;
    }

    [[nodiscard]] bool prepare_frame(detail::queued_input& queued) noexcept {
        auto& event = queued.value;
        if (event.generation == 0U ||
            event.generation != current_generation.load(std::memory_order_acquire)) {
            return false;
        }
        if (!queue.is_current(queued)) {
            if (event.kind != frame_kind::observation) {
                return false;
            }
            event = without_gesture(event);
            if (!has_observation_effects(event)) {
                return false;
            }
        }
        if (observation_is_fresh(event, frequency)) {
            return true;
        }
        if (event.kind == frame_kind::observation && event.held == held_update::drop_touch) {
            event = without_gesture(event);
            return true;
        }
        if (!is_expendable(event)) {
            request_reset(event.generation);
        }
        return false;
    }

    [[nodiscard]] bool send_frame(detail::transport& connection,
        detail::queued_input& queued) noexcept {
        const auto& event = queued.value;
        const auto type = source_kind(event);
        while (prepare_frame(queued)) {
            if (sequence == std::numeric_limits<std::uint64_t>::max()) {
                request_reset(event.generation);
                return true;
            }
            const wire::message message{
                .type = type,
                .generation = event.generation,
                .sequence = sequence + 1U,
                .connection = event.connection,
                .observation_qpc = event.observation_qpc,
                .held = event.held,
                .active = event.active,
                .wheel_edges = event.wheel_edges,
                .gesture = event.gesture,
                .dx = event.dx,
                .dy = event.dy,
                .tap_token = event.tap_token,
                .scroll_steps = event.scroll_steps,
                .axis = event.axis,
                .drag = event.drag,
            };
            wire::frame_buffer encoded;
            std::size_t encoded_size{};
            if (!wire::encode(message, encoded, encoded_size)) {
                if (!is_expendable(event)) {
                    request_reset(event.generation);
                }
                return true;
            }
            if (event.generation != current_generation.load(std::memory_order_acquire)) {
                return true;
            }
            if (!queue.is_current(queued)) {
                // Re-encode only if a loss arrived while encoding a contact effect.
                continue;
            }
            DWORD error{};
            if (!write_encoded(encoded, encoded_size, connection, frame_write_timeout_ms, error)) {
                report_failure({.category = "observation-write",
                    .reason = wire::reason_delivery,
                    .native_error = error});
                return false;
            }
            sequence = message.sequence;
            return true;
        }
        return true;
    }

    void send_close(detail::transport& connection) noexcept {
        const auto current = current_generation.exchange(0U, std::memory_order_acq_rel);
        const auto pending = pending_reset.exchange(0U, std::memory_order_acq_rel);
        if (pending != 0U && !send_pending_reset(connection, pending, true)) {
            return;
        }
        if (current != 0U && current != pending && !send_pending_reset(connection, current, true)) {
            return;
        }
        wire::message close_message{};
        close_message.type = wire::kind::close;
        DWORD ignored{};
        static_cast<void>(write(close_message, connection, close_write_timeout_ms, ignored));
    }

    [[nodiscard]] bool service_reset(detail::transport& connection) noexcept {
        const auto generation = pending_reset.exchange(0U, std::memory_order_acq_rel);
        return generation == 0U || send_pending_reset(connection, generation, false);
    }

    [[nodiscard]] service_result service_peer(detail::transport& connection,
        std::uint64_t& highest_generation) noexcept {
        std::span<const std::uint8_t> input;
        DWORD error{};
        if (connection.poll_frame(input, error)) {
            wire::message incoming{};
            if (!wire::decode(input.data(), input.size(), incoming)) {
                report_failure({.category = "peer-protocol",
                    .reason = wire::reason_protocol,
                    .native_error = ERROR_INVALID_DATA});
                return service_result::failed;
            }
            return process_incoming(incoming, connection, highest_generation)
                       ? service_result::progressed
                       : service_result::failed;
        }
        if (error == WAIT_TIMEOUT) {
            return service_result::idle;
        }
        if (!closing.load(std::memory_order_acquire)) {
            report_failure({.category = "transport-read",
                .reason = wire::reason_delivery,
                .native_error = error});
        }
        return service_result::failed;
    }

    [[nodiscard]] service_result service_activity(detail::transport& connection) noexcept {
        detail::queued_input queued{};
        if (!queue.try_dequeue(queued)) {
            return service_result::idle;
        }
        return send_frame(connection, queued) ? service_result::progressed : service_result::failed;
    }

    [[nodiscard]] bool wait_for_work(const detail::transport& connection) const noexcept {
        const std::array handles{boot_cancel,
            connection.process_handle(),
            connection.read_event(),
            queue_ready};
        const auto result = WaitForMultipleObjects(static_cast<DWORD>(handles.size()),
            handles.data(),
            FALSE,
            INFINITE);
        if (result < WAIT_OBJECT_0 + handles.size()) {
            return true;
        }
        report_failure({.category = "bridge-wait",
            .reason = wire::reason_delivery,
            .native_error = GetLastError()});
        return false;
    }

    void run_connected(detail::transport& connection) noexcept {
        std::uint64_t highest_generation{};
        for (;;) {
            if (terminate_link.load(std::memory_order_acquire)) {
                report_failure({.category = "reset-control-contention",
                    .reason = wire::reason_delivery,
                    .native_error = ERROR_BUSY});
                break;
            }
            if (closing.load(std::memory_order_acquire)) {
                send_close(connection);
                break;
            }
            if (!connection.peer_alive()) {
                report_failure({.category = "peer-exit",
                    .reason = wire::reason_delivery,
                    .native_error = ERROR_PROCESS_ABORTED});
                break;
            }
            if (!service_reset(connection)) {
                break;
            }
            const auto peer = service_peer(connection, highest_generation);
            if (peer == service_result::failed) {
                break;
            }
            if (closing.load(std::memory_order_acquire)) {
                continue;
            }
            const auto activity = service_activity(connection);
            if (activity == service_result::failed ||
                (peer == service_result::idle && activity == service_result::idle &&
                    !wait_for_work(connection))) {
                break;
            }
        }
        current_generation.store(0U, std::memory_order_release);
        connection.close();
    }

    void run() noexcept {
        const auto hello = configuration.hello(nonce);
        detail::transport connection;
        detail::transport_failure failure{};
        if (!detail::transport::launch_and_connect(executable,
                hello,
                boot_cancel,
                connection,
                failure)) {
            if (!closing.load(std::memory_order_acquire)) {
                report_failure({.category = "startup",
                    .reason = failure.reason,
                    .native_error = failure.native_error});
            }
            current_generation.store(0U, std::memory_order_release);
            return;
        }
        run_connected(connection);
    }

    std::filesystem::path executable;
    const detail::bridge_configuration configuration;
    detail::frame_queue queue;
    const std::uint64_t frequency{};
    std::array<std::uint8_t, 16U> nonce{};
    HANDLE boot_cancel;
    HANDLE queue_ready;
    std::atomic<std::uint64_t> current_generation;
    std::atomic<std::uint64_t> pending_reset;
    std::atomic<bool> closing;
    std::atomic<bool> worker_started;
    std::atomic<bool> terminate_link;
    std::uint64_t sequence{};
    bool recovery_error_reported{};
};

std::shared_ptr<bridge> bridge::create(std::filesystem::path executable,
    const input::program& mappings) noexcept {
    try {
        if (!executable.is_absolute() || executable.filename() != L"inputnext-delivery.exe") {
            return nullptr;
        }
        const auto configuration = detail::bridge_configuration::from_program(mappings);
        if (!configuration.has_value()) {
            return nullptr;
        }
        LARGE_INTEGER qpc_frequency{};
        if (QueryPerformanceFrequency(&qpc_frequency) == FALSE || qpc_frequency.QuadPart <= 0) {
            return nullptr;
        }
        std::array<std::uint8_t, 16U> nonce{};
        if (!generate_nonce(nonce)) {
            return nullptr;
        }
        auto state = std::make_shared<shared_state>(std::move(executable),
            *configuration,
            static_cast<std::uint64_t>(qpc_frequency.QuadPart));
        state->nonce = nonce;
        if (!state->valid()) {
            return nullptr;
        }
        return std::shared_ptr<bridge>{new bridge{std::move(state)}};
    } catch (...) {
        return nullptr;
    }
}

bridge::bridge(std::shared_ptr<shared_state> state) noexcept : state_(std::move(state)) {
}

bridge::~bridge() noexcept {
    close();
}

void bridge::start() noexcept {
    state_->launch();
}

void bridge::close() noexcept {
    if (state_ != nullptr) {
        state_->close();
    }
}

std::uint64_t bridge::grant() const noexcept {
    return state_->current_generation.load(std::memory_order_acquire);
}

void bridge::submit(const frame& event) noexcept {
    const auto generation = state_->current_generation.load(std::memory_order_acquire);
    if (generation == 0U || event.generation != generation ||
        state_->closing.load(std::memory_order_acquire)) {
        return;
    }
    if (!state_->configuration.allows(event)) {
        if (!is_expendable(event)) {
            state_->request_reset(generation);
        }
        return;
    }
    if (state_->queue.try_enqueue(event)) {
        static_cast<void>(SetEvent(state_->queue_ready));
    } else if (!is_expendable(event)) {
        state_->request_reset(generation);
    }
}

void bridge::reset(const std::uint64_t generation) noexcept {
    state_->request_reset(generation);
}

} // namespace inputnext::system_input
