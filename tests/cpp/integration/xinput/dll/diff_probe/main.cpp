#include "../ord108_export.hpp"
#include "cases.hpp"
#include "controlled_runtime.hpp"
#include "module_identity.hpp"
#include "probe_types.hpp"
#include "runtime_abi_probe.hpp"

#include <Windows.h>

#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace inputnext::xinput_diff_probe {
namespace {

[[nodiscard]] probe_mode parse_mode(const std::wstring_view text) {
    if (text == L"contract") {
        return probe_mode::contract;
    }
    if (text == L"disconnected") {
        return probe_mode::disconnected;
    }
    if (text == L"hardware") {
        return probe_mode::hardware;
    }
    if (text == L"runtime-abi") {
        return probe_mode::runtime_abi;
    }
    throw std::runtime_error("unknown probe mode argument");
}

[[nodiscard]] dll_flavor parse_flavor(const std::wstring_view text) {
    if (text == L"1.3") {
        return dll_flavor::v1_3;
    }
    if (text == L"1.4") {
        return dll_flavor::v1_4;
    }
    if (text == L"9.1.0") {
        return dll_flavor::v9_1_0;
    }
    throw std::runtime_error("unknown XInput flavor argument");
}

[[nodiscard]] probe_options parse_arguments(const int argc, wchar_t** const argv) {
    if (argc < 3) {
        throw std::runtime_error(
            "usage: inputnext_xinput_diff_probe <contract|disconnected|hardware|runtime-abi> "
            "<system|dir|dll|runtime-path> <flavor|path> [path] [--safe-null-dsound] "
            "[--exercise-disconnect]");
    }
    probe_options options{};
    options.mode = parse_mode(argv[1]);
    if (options.mode == probe_mode::runtime_abi) {
        options.source = dll_source::runtime_abi;
        options.target_path = std::filesystem::path{argv[2]};
        return options;
    }

    if (argc < 4) {
        throw std::runtime_error("missing source or flavor argument for DLL probe mode");
    }
    const std::wstring_view source_arg{argv[2]};
    options.flavor = parse_flavor(argv[3]);

    int next_arg = 4;
    if (source_arg == L"system") {
        options.source = dll_source::system;
    } else if (source_arg == L"dir") {
        if (argc < 5) {
            throw std::runtime_error("missing directory path for dir source");
        }
        options.source = dll_source::directory;
        options.target_path = std::filesystem::path{argv[4]};
        next_arg = 5;
    } else if (source_arg == L"dll") {
        if (argc < 5) {
            throw std::runtime_error("missing file path for dll source");
        }
        options.source = dll_source::explicit_file;
        options.target_path = std::filesystem::path{argv[4]};
        next_arg = 5;
    } else {
        throw std::runtime_error("unknown DLL source argument");
    }

    for (int idx = next_arg; idx < argc; ++idx) {
        const std::wstring_view flag{argv[idx]};
        if (flag == L"--safe-null-dsound") {
            options.safe_null_dsound = true;
        } else if (flag == L"--exercise-disconnect") {
            if (options.mode != probe_mode::disconnected) {
                throw std::runtime_error("--exercise-disconnect requires disconnected mode");
            }
            options.exercise_disconnect = true;
        } else {
            throw std::runtime_error("unknown probe option flag");
        }
    }
    return options;
}

[[nodiscard]] int run_probe(const probe_options& options) {
    if (options.mode == probe_mode::runtime_abi) {
        return run_runtime_abi_probe(options.target_path);
    }

    {
        const module_handle module = load_target_module(options);

#ifdef _M_IX86
        std::cout << "arch=x86\n";
#else
        std::cout << "arch=x64\n";
#endif
        std::cout << "flavor=" << flavor_label(options.flavor) << '\n';
        std::cout << "mode=" << mode_label(options.mode) << '\n';
        emit_module_identity("module", module.get());
        std::cout << "ord108_present="
                  << (inputnext::xinput_test::has_xinput_ord108_export(module.get()) ? 1 : 0)
                  << '\n';

        if (options.mode == probe_mode::contract) {
            run_contract_cases(module.get(), options);
        } else {
            run_live_cases(module.get(), options);
        }

        if (options.flavor != dll_flavor::v1_4) {
            emit_module_identity("companion14", GetModuleHandleW(L"xinput1_4.dll"));
        }
    }
    shutdown_controlled_runtime();
    return 0;
}

} // namespace
} // namespace inputnext::xinput_diff_probe

int wmain(const int argc, wchar_t** const argv) {
    try {
        const auto options = inputnext::xinput_diff_probe::parse_arguments(argc, argv);
        return inputnext::xinput_diff_probe::run_probe(options);
    } catch (const std::exception& error) {
        static_cast<void>(std::fprintf(stderr, "xinput_diff_probe_error=%s\n", error.what()));
        return 2;
    } catch (...) {
        static_cast<void>(std::fputs("xinput_diff_probe_error=unknown\n", stderr));
        return 3;
    }
}
