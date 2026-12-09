#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace inputnext::xinput_test {

[[nodiscard]] std::string native_path_to_utf8(const std::filesystem::path& path);
[[nodiscard]] std::string wide_to_utf8(std::wstring_view wide);
[[nodiscard]] std::filesystem::path utf8_to_native_path(std::string_view utf8);
[[nodiscard]] bool paths_equal_nocase(const std::filesystem::path& lhs,
    const std::filesystem::path& rhs);
[[nodiscard]] std::string compute_file_sha256_hex(const std::filesystem::path& file_path);

} // namespace inputnext::xinput_test
