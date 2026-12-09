#pragma once

#include <filesystem>

namespace inputnext::xinput_diff_probe {

[[nodiscard]] int run_runtime_abi_probe(const std::filesystem::path& runtime_path);

} // namespace inputnext::xinput_diff_probe
