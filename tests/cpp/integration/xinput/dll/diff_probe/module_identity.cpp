#include "module_identity.hpp"

#include "../file_identity.hpp"
#include "probe_types.hpp"

#include <Psapi.h>
#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace inputnext::xinput_diff_probe {
namespace {

[[nodiscard]] std::wstring get_module_path_wide(const HMODULE module) {
    std::wstring buffer(512U, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0U) {
            throw std::runtime_error("GetModuleFileNameW failed for loaded module");
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            return buffer;
        }
        if (buffer.size() >= 32'768U) {
            throw std::runtime_error("GetModuleFileNameW exceeded maximum path buffer");
        }
        buffer.resize(std::min<std::size_t>(buffer.size() * 2U, 32'768U));
    }
}

[[nodiscard]] std::filesystem::path resolve_wow64_real_path(
    const std::filesystem::path& loaded_path) {
    auto canonical_loaded = std::filesystem::weakly_canonical(loaded_path);
#ifdef _M_IX86
    BOOL is_wow64 = FALSE;
    if (IsWow64Process(GetCurrentProcess(), &is_wow64) != FALSE && is_wow64 != FALSE) {
        std::wstring sysdir(512U, L'\0');
        const UINT syslen = GetSystemDirectoryW(sysdir.data(), static_cast<UINT>(sysdir.size()));
        std::wstring wow64dir(512U, L'\0');
        const UINT wowlen =
            GetSystemWow64DirectoryW(wow64dir.data(), static_cast<UINT>(wow64dir.size()));
        if (syslen > 0U && wowlen > 0U) {
            sysdir.resize(syslen);
            wow64dir.resize(wowlen);
            const auto norm_sys = std::filesystem::weakly_canonical(sysdir).wstring();
            const auto loaded_str = canonical_loaded.wstring();
            if (loaded_str.size() > norm_sys.size() &&
                CompareStringOrdinal(loaded_str.c_str(),
                    static_cast<int>(norm_sys.size()),
                    norm_sys.c_str(),
                    static_cast<int>(norm_sys.size()),
                    TRUE) == CSTR_EQUAL &&
                (loaded_str[norm_sys.size()] == L'\\' || loaded_str[norm_sys.size()] == L'/')) {
                return std::filesystem::weakly_canonical(
                    std::filesystem::path{wow64dir} /
                    std::filesystem::path{loaded_str.substr(norm_sys.size() + 1U)});
            }
        }
    }
#endif
    return canonical_loaded;
}

template <typename Header, std::size_t Bytes = sizeof(Header)>
[[nodiscard]] Header read_image_header(const MODULEINFO& image, const std::size_t offset) {
    static_assert(Bytes <= sizeof(Header));
    const auto* const base = static_cast<const std::byte*>(image.lpBaseOfDll);
    const auto base_address = reinterpret_cast<std::uintptr_t>(base);
    if (base == nullptr ||
        image.SizeOfImage > std::numeric_limits<std::uintptr_t>::max() - base_address ||
        offset > image.SizeOfImage || Bytes > image.SizeOfImage - offset) {
        throw std::runtime_error("PE header exceeds loaded image");
    }

    Header header{};
    SIZE_T bytes_read{};
    const auto header_bytes = std::span{base, image.SizeOfImage}.subspan(offset, Bytes);
    if (ReadProcessMemory(GetCurrentProcess(), header_bytes.data(), &header, Bytes, &bytes_read) ==
            FALSE ||
        bytes_read != Bytes) {
        throw std::runtime_error("could not read PE header from loaded image");
    }
    return header;
}

void read_pe_headers_from_memory(const HMODULE module, module_identity& identity) {
    MODULEINFO image{};
    if (K32GetModuleInformation(GetCurrentProcess(), module, &image, sizeof(image)) == FALSE) {
        throw std::runtime_error("could not locate loaded image");
    }

    const auto dos_header = read_image_header<IMAGE_DOS_HEADER>(image, 0U);
    if (dos_header.e_magic != IMAGE_DOS_SIGNATURE ||
        std::cmp_less(dos_header.e_lfanew, sizeof(dos_header))) {
        throw std::runtime_error("invalid DOS header in loaded module");
    }

    // The loader maps modules for the probe's architecture, including under WOW64.
    constexpr auto optional_bytes = offsetof(IMAGE_OPTIONAL_HEADER, SizeOfImage) + sizeof(DWORD);
    constexpr auto nt_bytes = offsetof(IMAGE_NT_HEADERS, OptionalHeader) + optional_bytes;
    const auto nt_header = read_image_header<IMAGE_NT_HEADERS, nt_bytes>(image,
        static_cast<std::size_t>(dos_header.e_lfanew));
    if (nt_header.Signature != IMAGE_NT_SIGNATURE ||
        nt_header.FileHeader.SizeOfOptionalHeader < optional_bytes ||
        nt_header.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC) {
        throw std::runtime_error("invalid PE header in loaded module");
    }

    identity.pe_machine = nt_header.FileHeader.Machine;
    identity.timestamp = nt_header.FileHeader.TimeDateStamp;
    identity.size_of_image = nt_header.OptionalHeader.SizeOfImage;
}

enum class hex_width : std::uint8_t {
    width16 = 4U,
    width32 = 8U,
};

[[nodiscard]] std::string format_hex_prefixed(const std::uint64_t value, const hex_width width) {
    constexpr std::string_view hex_digits{"0123456789abcdef"};
    const auto hex_digits_count = static_cast<int>(width);
    std::string text;
    text.reserve(static_cast<std::size_t>(hex_digits_count) + 2U);
    text.append("0x");
    for (int shift = (hex_digits_count - 1) * 4; shift >= 0; shift -= 4) {
        text.push_back(
            hex_digits[static_cast<std::size_t>((value >> static_cast<unsigned>(shift)) & 0x0FU)]);
    }
    return text;
}

} // namespace

module_handle load_target_module(const probe_options& options) {
    const std::wstring_view dll_name = flavor_dll_name(options.flavor);
    if (options.source == dll_source::system) {
        const std::wstring system_name{dll_name};
        HMODULE loaded = LoadLibraryExW(system_name.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (loaded == nullptr) {
            throw std::runtime_error("failed to load system XInput DLL");
        }
        return module_handle{loaded};
    }

    const std::filesystem::path full_path =
        options.source == dll_source::directory
            ? std::filesystem::absolute(options.target_path) / dll_name
            : std::filesystem::absolute(options.target_path);
    HMODULE loaded = LoadLibraryExW(full_path.c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (loaded == nullptr) {
        throw std::runtime_error("failed to load target XInput DLL: " +
                                 inputnext::xinput_test::native_path_to_utf8(full_path));
    }
    return module_handle{loaded};
}

module_identity inspect_module_identity(const HMODULE module) {
    module_identity identity{};
    if (module == nullptr) {
        return identity;
    }
    const auto wide_loaded = get_module_path_wide(module);
    const auto disk_path = resolve_wow64_real_path(wide_loaded);
    identity.loaded_path = inputnext::xinput_test::wide_to_utf8(wide_loaded);
    identity.real_disk_path = inputnext::xinput_test::native_path_to_utf8(disk_path);
    read_pe_headers_from_memory(module, identity);
    identity.sha256_hex = inputnext::xinput_test::compute_file_sha256_hex(disk_path);
    return identity;
}

void emit_module_identity(const std::string_view prefix, const HMODULE module) {
    if (module == nullptr) {
        std::cout << prefix << ".present=0\n";
        return;
    }
    const auto identity = inspect_module_identity(module);
    std::cout << prefix << ".present=1\n";
    std::cout << prefix << ".path=" << identity.loaded_path << '\n';
    std::cout << prefix << ".real_path=" << identity.real_disk_path << '\n';
    std::cout << prefix
              << ".machine=" << format_hex_prefixed(identity.pe_machine, hex_width::width16)
              << '\n';
    std::cout << prefix
              << ".timestamp=" << format_hex_prefixed(identity.timestamp, hex_width::width32)
              << '\n';
    std::cout << prefix << ".size_of_image=" << identity.size_of_image << '\n';
    std::cout << prefix << ".sha256=" << identity.sha256_hex << '\n';
}

} // namespace inputnext::xinput_diff_probe
