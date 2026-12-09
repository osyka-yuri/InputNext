#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace inputnext::xinput_dll_tests {

struct case_result final {
    std::uint32_t status{};
    std::int32_t stack{};
    std::string state;
    std::string tail;
};

struct case_entry final {
    std::string name;
    case_result outcome;
};

struct module_identity_info final {
    bool present{};
    std::string path;
    std::string real_path;
    std::string machine;
    std::string timestamp;
    std::string size_of_image;
    std::string sha256;
};

struct parsed_capture final {
    std::string arch;
    std::string flavor;
    std::string mode;
    module_identity_info module;
    module_identity_info companion14;
    module_identity_info runtime;
    bool ord108_present{};
    bool controlled_runtime_ready{};
    bool runtime_disconnect_cycled{};
    bool contract_runtime_loaded{};
    std::size_t connected_count{};
    std::string disconnected_slot;
    std::string disconnected_skipped_reason;
    std::vector<case_entry> cases;
};

struct runtime_abi_capture final {
    std::string_view xinput_v0;
    std::string_view xinput_v2;
    std::string_view xinput_vmax;
    std::string_view xinput_v1;
    std::string_view effects_v0;
    std::string_view effects_vbad;
    std::string_view effects_v1;
    std::string_view core_v0;
    std::string_view core_vbad;
    std::string_view core_v1;
};

[[nodiscard]] std::expected<case_result, std::string> try_parse_case_value(std::string_view value);
[[nodiscard]] std::expected<parsed_capture, std::string> try_parse_capture_output(
    std::string_view output);
[[nodiscard]] std::expected<runtime_abi_capture, std::string> try_parse_runtime_abi_output(
    std::string_view output);

} // namespace inputnext::xinput_dll_tests
