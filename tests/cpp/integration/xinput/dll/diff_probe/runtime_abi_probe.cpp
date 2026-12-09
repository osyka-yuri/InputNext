#include "runtime_abi_probe.hpp"

#include "module_identity.hpp"
#include "runtime/abi/xinput/api.hpp"
#include <input_next_core.h>
#include <input_next_effects.h>

#include <Windows.h>

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace inputnext::xinput_diff_probe {
namespace {

template <typename Table>
void emit_table_summary(const std::string_view prefix, const Table* const table) {
    if (table != nullptr) {
        std::cout << prefix << ".v1=size:" << table->struct_size << ",abi:" << table->abi_version
                  << '\n';
    } else {
        std::cout << prefix << ".v1=null\n";
    }
}

} // namespace

int run_runtime_abi_probe(const std::filesystem::path& runtime_path) {
    HMODULE loaded = LoadLibraryExW(std::filesystem::absolute(runtime_path).c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (loaded == nullptr) {
        throw std::runtime_error("failed to load target inputnext_runtime.dll");
    }
    const module_handle module{loaded};

    const auto query_xinput = reinterpret_cast<input_next_runtime_query_api_fn>(
        GetProcAddress(module.get(), "input_next_runtime_query_api"));
    const auto query_effects = reinterpret_cast<pfn_input_next_runtime_query_effects_api>(
        GetProcAddress(module.get(), MAKEINTRESOURCEA(2U)));
    const auto query_core = reinterpret_cast<pfn_input_next_runtime_query_core_api>(
        GetProcAddress(module.get(), MAKEINTRESOURCEA(3U)));
    if (query_xinput == nullptr || query_effects == nullptr || query_core == nullptr) {
        throw std::runtime_error("missing runtime API query entry point");
    }

    const input_next_runtime_api_v1* const xinput_v0 = query_xinput(0U);
    const input_next_runtime_api_v1* const xinput_v1 = query_xinput(1U);
    const input_next_runtime_api_v1* const xinput_v2 = query_xinput(2U);
    const input_next_runtime_api_v1* const xinput_vmax = query_xinput(0xFFFF'FFFFU);
    const input_next_effects_api_v1* const effects_v0 = query_effects(0U);
    const input_next_effects_api_v1* const effects_v1 = query_effects(1U);
    const input_next_effects_api_v1* const effects_vbad = query_effects(99U);
    const input_next_core_api_v1* const core_v0 = query_core(0U);
    const input_next_core_api_v1* const core_v1 = query_core(1U);
    const input_next_core_api_v1* const core_vbad = query_core(99U);

    std::cout << "xinput.v0=" << (xinput_v0 == nullptr ? "null" : "nonnull") << '\n';
    std::cout << "xinput.v2=" << (xinput_v2 == nullptr ? "null" : "nonnull") << '\n';
    std::cout << "xinput.vmax=" << (xinput_vmax == nullptr ? "null" : "nonnull") << '\n';
    emit_table_summary("xinput", xinput_v1);
    std::cout << "effects.v0=" << (effects_v0 == nullptr ? "null" : "nonnull") << '\n';
    std::cout << "effects.vbad=" << (effects_vbad == nullptr ? "null" : "nonnull") << '\n';
    emit_table_summary("effects", effects_v1);
    std::cout << "core.v0=" << (core_v0 == nullptr ? "null" : "nonnull") << '\n';
    std::cout << "core.vbad=" << (core_vbad == nullptr ? "null" : "nonnull") << '\n';
    emit_table_summary("core", core_v1);
    return 0;
}

} // namespace inputnext::xinput_diff_probe
