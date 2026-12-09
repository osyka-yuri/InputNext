#pragma once

#include "probe_types.hpp"

#include <Windows.h>
#include <Xinput.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace inputnext::xinput_diff_probe {

inline constexpr DWORD invalid_user_index = static_cast<DWORD>(XUSER_MAX_COUNT);
inline constexpr DWORD any_user_index = static_cast<DWORD>(XUSER_INDEX_ANY);

template <typename ValueType>
struct guarded_buffer final {
    static_assert(std::is_trivially_copyable_v<ValueType>);
    static constexpr unsigned char sentinel_byte = 0xA5U;
    static constexpr std::size_t guard_size = 16U;

    std::array<unsigned char, guard_size> head{};
    ValueType value{};
    std::array<unsigned char, guard_size> tail{};

    void fill_sentinel() noexcept {
        head.fill(sentinel_byte);
        std::memset(&value, sentinel_byte, sizeof(value));
        tail.fill(sentinel_byte);
    }

    [[nodiscard]] std::string_view classify_buffer() const noexcept {
        const std::span<const unsigned char> current{reinterpret_cast<const unsigned char*>(&value),
            sizeof(ValueType)};
        bool all_sentinel = true;
        bool all_zero = true;
        for (const unsigned char byte_value : current) {
            if (byte_value != sentinel_byte) {
                all_sentinel = false;
            }
            if (byte_value != 0U) {
                all_zero = false;
            }
        }
        if (all_sentinel) {
            return "untouched";
        }
        if (all_zero) {
            return "zeroed";
        }
        return "modified";
    }

    [[nodiscard]] std::string_view classify_guards() const noexcept {
        for (const unsigned char byte_value : head) {
            if (byte_value != sentinel_byte) {
                return "corrupted";
            }
        }
        for (const unsigned char byte_value : tail) {
            if (byte_value != sentinel_byte) {
                return "corrupted";
            }
        }
        return "intact";
    }
};

#ifdef _M_IX86
__declspec(noinline) inline std::int32_t measure_callee_cleanup_x86(FARPROC const target,
    const std::uint32_t* const arguments,
    const std::uint32_t argument_count,
    DWORD* const out_return) noexcept {
    std::uint32_t remaining_on_stack = 0U;
    // NOLINTNEXTLINE(misc-const-correctness): assigned inside MSVC inline __asm block.
    DWORD return_value = 0U;
    __asm {
        push esi
        push ebx
        push edi
        mov eax, argument_count
        mov ecx, arguments
        mov ebx, target
        mov esi, esp
    push_next_arg:
        test eax, eax
        jz invoke_target
        dec eax
        push dword ptr [ecx + eax * 4]
        jmp push_next_arg
    invoke_target:
        call ebx
        mov ecx, esi
        sub ecx, esp
        mov esp, esi
        pop edi
        pop ebx
        pop esi
        mov return_value, eax
        mov remaining_on_stack, ecx
    }
    if (out_return != nullptr) {
        *out_return = return_value;
    }
    const auto pushed_bytes = static_cast<std::int32_t>(argument_count * 4U);
    return pushed_bytes - static_cast<std::int32_t>(remaining_on_stack);
}
#endif

template <typename FnType, typename... ArgTypes>
[[nodiscard]] invocation_outcome call_xinput(const FARPROC raw_proc, ArgTypes... raw_args) {
    if (raw_proc == nullptr) {
        throw std::runtime_error("missing XInput procedure address");
    }
    invocation_outcome outcome{};
#ifdef _M_IX86
    constexpr std::size_t arg_count = sizeof...(ArgTypes);
    const auto to_slot = []<typename ArgType>(const ArgType value) noexcept -> std::uint32_t {
        if constexpr (std::is_pointer_v<ArgType>) {
            return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(value));
        } else {
            return static_cast<std::uint32_t>(value);
        }
    };
    const std::array<std::uint32_t, arg_count> packed{to_slot(raw_args)...};
    DWORD result_value = 0U;
    outcome.stack_cleanup_bytes = measure_callee_cleanup_x86(raw_proc,
        packed.data(),
        static_cast<std::uint32_t>(arg_count),
        &result_value);
    if constexpr (!std::is_void_v<std::invoke_result_t<FnType, ArgTypes...>>) {
        outcome.status = result_value;
    }
#else
    const auto typed_fn = reinterpret_cast<FnType>(raw_proc);
    if constexpr (std::is_void_v<std::invoke_result_t<FnType, ArgTypes...>>) {
        typed_fn(raw_args...);
    } else {
        outcome.status = typed_fn(raw_args...);
    }
#endif
    return outcome;
}

template <typename BufferType, typename Callable>
void measure_guarded(const std::string_view case_name, BufferType& buffer, Callable&& invoke) {
    buffer.fill_sentinel();
    const invocation_outcome outcome = std::forward<Callable>(invoke)();
    emit_case(case_name, outcome, buffer.classify_buffer(), buffer.classify_guards());
}

using audio_id_buffer = std::array<wchar_t, 8U>;

struct audio_probe_buffers final {
    guarded_buffer<audio_id_buffer> render_buf{};
    guarded_buffer<audio_id_buffer> capture_buf{};
    guarded_buffer<UINT> render_count{};
    guarded_buffer<UINT> capture_count{};

    void reset_for_call(const UINT initial_count = 8U) noexcept {
        render_buf.fill_sentinel();
        capture_buf.fill_sentinel();
        render_count.fill_sentinel();
        capture_count.fill_sentinel();
        render_count.value = initial_count;
        capture_count.value = initial_count;
    }

    [[nodiscard]] std::string_view classify_state(const UINT expected_count) const noexcept {
        const std::string_view render_state = render_buf.classify_buffer();
        const std::string_view capture_state = capture_buf.classify_buffer();
        const bool counts_untouched =
            render_count.value == expected_count && capture_count.value == expected_count;
        if (render_state == "untouched" && capture_state == "untouched" && counts_untouched) {
            return "untouched";
        }
        if (render_state == "zeroed" && capture_state == "zeroed" && counts_untouched) {
            return "zeroed";
        }
        return "modified";
    }

    [[nodiscard]] std::string_view classify_guards() const noexcept {
        const bool intact = render_buf.classify_guards() == "intact" &&
                            capture_buf.classify_guards() == "intact" &&
                            render_count.classify_guards() == "intact" &&
                            capture_count.classify_guards() == "intact";
        return intact ? "intact" : "corrupted";
    }
};

template <typename Callable>
void measure_audio_case(const std::string_view case_name,
    audio_probe_buffers& buffers,
    const UINT initial_count,
    Callable&& invoke) {
    buffers.reset_for_call(initial_count);
    const invocation_outcome outcome = std::forward<Callable>(invoke)(buffers);
    emit_case(case_name, outcome, buffers.classify_state(initial_count), buffers.classify_guards());
}

inline void emit_guid_pair_case(const std::string_view case_name,
    const invocation_outcome& outcome,
    const guarded_buffer<GUID>& render,
    const guarded_buffer<GUID>& capture) {
    const std::string_view render_state = render.classify_buffer();
    const std::string_view capture_state = capture.classify_buffer();
    std::string_view combined_state = "modified";
    if (render_state == "untouched" && capture_state == "untouched") {
        combined_state = "untouched";
    } else if (render_state == "zeroed" && capture_state == "zeroed") {
        combined_state = "zeroed";
    }

    const std::string_view guards_state =
        render.classify_guards() == "intact" && capture.classify_guards() == "intact" ? "intact"
                                                                                      : "corrupted";
    emit_case(case_name, outcome, combined_state, guards_state);
}

} // namespace inputnext::xinput_diff_probe
