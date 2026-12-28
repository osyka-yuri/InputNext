#include "runtime_api.hpp"

#include "gameinput/native/windows_input_profile.hpp"
#include <inputnext/device_metadata.hpp>

#include <GameInput.h>
#include <Windows.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace inputnext::input_qualification::diagnostic {
namespace {
namespace gameinput = GameInput::v4;

[[nodiscard]] std::wstring module_path(HMODULE module) {
    std::vector<wchar_t> buffer(32768U);
    const auto length =
        GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0U || length >= buffer.size()) {
        return {};
    }
    return std::wstring{buffer.data(), length};
}

[[nodiscard]] std::string narrow_ascii(std::wstring_view text) {
    std::string result;
    result.reserve(text.size());
    for (const wchar_t character : text) {
        result.push_back(
            character >= 0x20 && character <= 0x7e ? static_cast<char>(character) : '?');
    }
    return result;
}

[[nodiscard]] std::string to_utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const auto needed = WideCharToMultiByte(CP_UTF8,
        WC_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (needed <= 0) {
        return narrow_ascii(text);
    }
    std::string result(static_cast<std::size_t>(needed), '\0');
    static_cast<void>(WideCharToMultiByte(CP_UTF8,
        WC_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        result.data(),
        needed,
        nullptr,
        nullptr));
    return result;
}
} // namespace

runtime_api::~runtime_api() {
    if (input != nullptr) {
        input->Release();
    }
    if (module != nullptr) {
        FreeLibrary(module);
    }
}

bool runtime_api::initialize() {
    const auto executable = module_path(nullptr);
    if (executable.empty()) {
        return false;
    }
    const auto library = std::filesystem::path{executable}.parent_path() / L"GameInputRedist.dll";
    path = to_utf8(library.native());
    module = LoadLibraryExW(library.c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (module == nullptr) {
        return false;
    }
    using initialize_fn = HRESULT(WINAPI*)(REFIID, LPVOID*);
    const auto init =
        reinterpret_cast<initialize_fn>(GetProcAddress(module, "GameInputInitialize"));
    if (init == nullptr ||
        FAILED(init(gameinput::IID_IGameInput, reinterpret_cast<void**>(&input))) ||
        input == nullptr) {
        return false;
    }
    input_runtime_version = gameinput_detail::loaded_input_runtime_version(module);
    if (input_runtime_version.has_value()) {
        const auto& number = input_runtime_version.value;
        file_version = std::to_string(number.major) + "." + std::to_string(number.minor) + "." +
                       std::to_string(number.build) + "." + std::to_string(number.revision);
    }
    input->EnableBackgroundInput(true);
    return true;
}

} // namespace inputnext::input_qualification::diagnostic
