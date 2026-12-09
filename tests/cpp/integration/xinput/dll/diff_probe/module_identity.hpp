#pragma once

#include "probe_types.hpp"

#include <Windows.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

namespace inputnext::xinput_diff_probe {

class module_handle final {
public:
    explicit module_handle(HMODULE value = nullptr) noexcept : value_{value} {}

    ~module_handle() { static_cast<void>(close()); }

    module_handle(const module_handle&) = delete;
    module_handle& operator=(const module_handle&) = delete;

    module_handle(module_handle&& other) noexcept : value_{std::exchange(other.value_, nullptr)} {}

    module_handle& operator=(module_handle&& other) noexcept {
        if (this != &other) {
            static_cast<void>(close());
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] HMODULE get() const noexcept { return value_; }

    bool close() noexcept {
        if (value_ == nullptr) {
            return true;
        }
        const BOOL freed = FreeLibrary(value_);
        value_ = nullptr;
        return freed != FALSE;
    }

private:
    HMODULE value_{};
};

struct module_identity final {
    std::string loaded_path;
    std::string real_disk_path;
    std::uint16_t pe_machine{};
    std::uint32_t timestamp{};
    std::uint32_t size_of_image{};
    std::string sha256_hex;
};

[[nodiscard]] module_handle load_target_module(const probe_options& options);
[[nodiscard]] module_identity inspect_module_identity(HMODULE module);
void emit_module_identity(std::string_view prefix, HMODULE module);

} // namespace inputnext::xinput_diff_probe
