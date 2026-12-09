#include "file_identity.hpp"

#include <Windows.h>
#include <bcrypt.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace inputnext::xinput_test {
namespace {

class unique_file_handle final {
public:
    explicit unique_file_handle(HANDLE value) noexcept : value_{value} {}

    ~unique_file_handle() {
        if (valid()) {
            static_cast<void>(CloseHandle(value_));
        }
    }

    unique_file_handle(const unique_file_handle&) = delete;
    unique_file_handle& operator=(const unique_file_handle&) = delete;
    unique_file_handle(unique_file_handle&&) = delete;
    unique_file_handle& operator=(unique_file_handle&&) = delete;

    [[nodiscard]] HANDLE get() const noexcept { return value_; }

    [[nodiscard]] bool valid() const noexcept {
        return value_ != INVALID_HANDLE_VALUE && value_ != nullptr;
    }

private:
    HANDLE value_{INVALID_HANDLE_VALUE};
};

struct bcrypt_alg_deleter final {
    void operator()(const BCRYPT_ALG_HANDLE handle) const noexcept {
        static_cast<void>(BCryptCloseAlgorithmProvider(handle, 0U));
    }
};

struct bcrypt_hash_deleter final {
    void operator()(const BCRYPT_HASH_HANDLE handle) const noexcept {
        static_cast<void>(BCryptDestroyHash(handle));
    }
};

using unique_bcrypt_alg = std::unique_ptr<void, bcrypt_alg_deleter>;
using unique_bcrypt_hash = std::unique_ptr<void, bcrypt_hash_deleter>;

} // namespace

std::string wide_to_utf8(const std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8,
        WC_ERR_INVALID_CHARS,
        std::to_address(wide.begin()),
        static_cast<int>(wide.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (needed <= 0) {
        throw std::runtime_error("failed to encode UTF-16 path as UTF-8");
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    const int written = WideCharToMultiByte(CP_UTF8,
        WC_ERR_INVALID_CHARS,
        std::to_address(wide.begin()),
        static_cast<int>(wide.size()),
        utf8.data(),
        needed,
        nullptr,
        nullptr);
    if (written != needed) {
        throw std::runtime_error("failed to complete UTF-16 to UTF-8 encoding");
    }
    return utf8;
}

std::string native_path_to_utf8(const std::filesystem::path& path) {
    return wide_to_utf8(path.wstring());
}

std::filesystem::path utf8_to_native_path(const std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8,
        MB_ERR_INVALID_CHARS,
        std::to_address(utf8.begin()),
        static_cast<int>(utf8.size()),
        nullptr,
        0);
    if (needed <= 0) {
        throw std::runtime_error("invalid UTF-8 filesystem path string");
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    const int written = MultiByteToWideChar(CP_UTF8,
        MB_ERR_INVALID_CHARS,
        std::to_address(utf8.begin()),
        static_cast<int>(utf8.size()),
        wide.data(),
        needed);
    if (written != needed) {
        throw std::runtime_error("failed to complete UTF-8 to UTF-16 path conversion");
    }
    return std::filesystem::path{wide};
}

bool paths_equal_nocase(const std::filesystem::path& lhs, const std::filesystem::path& rhs) {
    const auto lhs_str = lhs.lexically_normal().wstring();
    const auto rhs_str = rhs.lexically_normal().wstring();
    if (lhs_str.size() != rhs_str.size()) {
        return false;
    }
    return CompareStringOrdinal(lhs_str.c_str(),
               static_cast<int>(lhs_str.size()),
               rhs_str.c_str(),
               static_cast<int>(rhs_str.size()),
               TRUE) == CSTR_EQUAL;
}

std::string compute_file_sha256_hex(const std::filesystem::path& file_path) {
    const unique_file_handle file{CreateFileW(file_path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr)};
    if (!file.valid()) {
        throw std::runtime_error("failed to open file for SHA-256 verification");
    }

    BCRYPT_ALG_HANDLE raw_algorithm{};
    if (BCryptOpenAlgorithmProvider(&raw_algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0U) < 0) {
        throw std::runtime_error("failed to open SHA-256 provider");
    }
    const unique_bcrypt_alg algorithm{raw_algorithm};

    BCRYPT_HASH_HANDLE raw_hash{};
    if (BCryptCreateHash(algorithm.get(), &raw_hash, nullptr, 0U, nullptr, 0U, 0U) < 0) {
        throw std::runtime_error("failed to create SHA-256 hash");
    }
    const unique_bcrypt_hash hash{raw_hash};

    std::array<unsigned char, 4096U> chunk{};
    for (;;) {
        DWORD bytes_read = 0U;
        if (ReadFile(file.get(),
                chunk.data(),
                static_cast<DWORD>(chunk.size()),
                &bytes_read,
                nullptr) == FALSE) {
            throw std::runtime_error("failed to read file for SHA-256 verification");
        }
        if (bytes_read == 0U) {
            break;
        }
        if (BCryptHashData(hash.get(), chunk.data(), bytes_read, 0U) < 0) {
            throw std::runtime_error("failed to feed SHA-256 hash");
        }
    }

    std::array<unsigned char, 32U> digest{};
    if (BCryptFinishHash(hash.get(), digest.data(), static_cast<ULONG>(digest.size()), 0U) < 0) {
        throw std::runtime_error("failed to finalize SHA-256 hash");
    }

    constexpr std::string_view hex_digits{"0123456789abcdef"};
    std::string hex;
    hex.reserve(digest.size() * 2U);
    for (const unsigned char byte_value : digest) {
        hex.push_back(hex_digits[static_cast<std::size_t>(byte_value >> 4U)]);
        hex.push_back(hex_digits[static_cast<std::size_t>(byte_value & 0x0FU)]);
    }
    return hex;
}

} // namespace inputnext::xinput_test
