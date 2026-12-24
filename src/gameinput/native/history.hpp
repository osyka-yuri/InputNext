#pragma once

#include "input/program.hpp"
#include "input/touch_resolver.hpp"
#include "port.hpp"

#include <inputnext/input_sample.hpp>

#include <cstdint>

namespace inputnext::gameinput_detail {

struct native_history_seed final {
    input_update baseline{};
    std::uint64_t qpc_frequency{};
    input::touch_source touch{input::touch_source::none};
    input::touch_snapshot resolved_touch{};
    input::chord_state chords{};
    std::uint64_t bootstrap_anchor_timestamp_us{};
    std::uint32_t bootstrap_transitions{};
    input_fallback_reason fallback_reason{input_fallback_reason::none};
};

enum class native_history_step_kind : std::uint8_t {
    reading,
    caught_up,
    history_lost,
    provider_failure,
    clock_discontinuity,
    disconnected,
    exhausted,
    incomplete_replay,
    bootstrap_budget,
};

struct native_history_step final {
    native_history_step_kind kind{native_history_step_kind::provider_failure};
    input_update reading{};
    std::uint64_t checkpoint_qpc{};
    std::uint32_t native_code{};
    input::touch_source touch{input::touch_source::none};
    input::touch_snapshot resolved_touch{};
    input::chord_state chords{};
    std::uint32_t bootstrap_transitions{};
    input_fallback_reason fallback_reason{input_fallback_reason::none};
};

class native_history_cursor {
public:
    virtual ~native_history_cursor() = default;

    native_history_cursor(const native_history_cursor&) = delete;
    native_history_cursor& operator=(const native_history_cursor&) = delete;
    native_history_cursor(native_history_cursor&&) = delete;
    native_history_cursor& operator=(native_history_cursor&&) = delete;

    [[nodiscard]] virtual native_result<native_history_seed> start() noexcept = 0;

    [[nodiscard]] virtual native_result<native_history_seed> start(
        const input::program& mappings) noexcept {
        if (!mappings.chords().empty()) {
            return std::unexpected(native_failure{
                .cause = native_failure_cause::api_unavailable,
                .input_reason = input_fallback_reason::incomplete_replay,
            });
        }
        return start();
    }

    [[nodiscard]] virtual native_history_step next() noexcept = 0;

    [[nodiscard]] virtual std::uint32_t bootstrap_transitions() const noexcept { return 0U; }

protected:
    native_history_cursor() = default;
};

} // namespace inputnext::gameinput_detail
