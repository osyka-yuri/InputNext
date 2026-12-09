#pragma once

#include "probe_types.hpp"

#include <Windows.h>

namespace inputnext::xinput_diff_probe {

[[nodiscard]] bool is_controlled_runtime_ready() noexcept;
void exercise_controlled_disconnect(HMODULE module, dll_flavor flavor);
void shutdown_controlled_runtime() noexcept;

} // namespace inputnext::xinput_diff_probe
