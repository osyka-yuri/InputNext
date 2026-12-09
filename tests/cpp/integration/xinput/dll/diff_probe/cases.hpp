#pragma once

#include "probe_types.hpp"

#include <Windows.h>

namespace inputnext::xinput_diff_probe {

void run_contract_cases(HMODULE module, const probe_options& options);
void run_live_cases(HMODULE module, const probe_options& options);

} // namespace inputnext::xinput_diff_probe
