#pragma once

#include "gameinput_probe/process/executable_path.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace inputnext::system_input::test_support {

struct handle_closer final {
    void operator()(const HANDLE handle) const noexcept {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
            static_cast<void>(CloseHandle(handle));
        }
    }
};

using owned_handle = std::unique_ptr<void, handle_closer>;

struct nested_job_child final {
    owned_handle process;
    owned_handle thread;
    owned_handle output;
    owned_handle control;
    std::string pending_output;
};

class process_attribute_list final {
public:
    process_attribute_list() : storage_{create_storage()}, list_{initialize(storage_)} {}

    process_attribute_list(const process_attribute_list&) = delete;
    process_attribute_list& operator=(const process_attribute_list&) = delete;
    process_attribute_list(process_attribute_list&&) = delete;
    process_attribute_list& operator=(process_attribute_list&&) = delete;

    ~process_attribute_list() noexcept {
        if (list_ != nullptr) {
            DeleteProcThreadAttributeList(list_);
        }
    }

    [[nodiscard]] bool valid() const noexcept { return list_ != nullptr; }

    [[nodiscard]] PPROC_THREAD_ATTRIBUTE_LIST get() const noexcept { return list_; }

private:
    [[nodiscard]] static std::vector<std::byte> create_storage() {
        SIZE_T bytes{};
        static_cast<void>(InitializeProcThreadAttributeList(nullptr, 2U, 0U, &bytes));
        return std::vector<std::byte>(bytes);
    }

    [[nodiscard]] static PPROC_THREAD_ATTRIBUTE_LIST initialize(
        std::vector<std::byte>& storage) noexcept {
        if (storage.empty()) {
            return nullptr;
        }
        auto* list = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        SIZE_T bytes = storage.size();
        if (InitializeProcThreadAttributeList(list, 2U, 0U, &bytes) == FALSE) {
            return nullptr;
        }
        return list;
    }

    std::vector<std::byte> storage_;
    PPROC_THREAD_ATTRIBUTE_LIST list_{};
};

[[nodiscard]] inline owned_handle create_job(const DWORD limits, DWORD& error) {
    owned_handle job{CreateJobObjectW(nullptr, nullptr)};
    if (job == nullptr) {
        error = GetLastError();
        return {};
    }

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION information{};
    information.BasicLimitInformation.LimitFlags = limits;
    if (SetInformationJobObject(job.get(),
            JobObjectExtendedLimitInformation,
            &information,
            sizeof(information)) == FALSE) {
        error = GetLastError();
        return {};
    }
    error = ERROR_SUCCESS;
    return job;
}

[[nodiscard]] inline bool start_nested_job_child(const std::wstring_view test_name,
    const HANDLE outer_job,
    const HANDLE middle_job,
    const HANDLE inner_job,
    nested_job_child& child,
    DWORD& error) {
    SECURITY_ATTRIBUTES security{.nLength = sizeof(security),
        .lpSecurityDescriptor = nullptr,
        .bInheritHandle = TRUE};
    HANDLE raw_read{};
    HANDLE raw_write{};
    if (CreatePipe(&raw_read, &raw_write, &security, 0U) == FALSE) {
        error = GetLastError();
        return false;
    }
    owned_handle output{raw_read};
    owned_handle child_output{raw_write};
    if (SetHandleInformation(output.get(), HANDLE_FLAG_INHERIT, 0U) == FALSE) {
        error = GetLastError();
        return false;
    }

    HANDLE raw_control_read{};
    HANDLE raw_control_write{};
    if (CreatePipe(&raw_control_read, &raw_control_write, &security, 0U) == FALSE) {
        error = GetLastError();
        return false;
    }
    owned_handle child_control{raw_control_read};
    owned_handle control{raw_control_write};
    if (SetHandleInformation(control.get(), HANDLE_FLAG_INHERIT, 0U) == FALSE) {
        error = GetLastError();
        return false;
    }

    const process_attribute_list attributes;
    if (!attributes.valid()) {
        error = GetLastError();
        return false;
    }
    std::array inherited_handles{child_output.get(), child_control.get()};
    if (UpdateProcThreadAttribute(attributes.get(),
            0U,
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            static_cast<void*>(inherited_handles.data()),
            sizeof(inherited_handles),
            nullptr,
            nullptr) == FALSE) {
        error = GetLastError();
        return false;
    }

    const auto executable = gameinput_detail::current_executable_path();
    if (executable.empty()) {
        error = ERROR_FILE_NOT_FOUND;
        return false;
    }
    std::wstring command = L"\"" + executable.native() + L"\" \"" + std::wstring{test_name} + L"\"";
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = child_control.get();
    startup.StartupInfo.hStdOutput = child_output.get();
    startup.StartupInfo.hStdError = child_output.get();
    startup.lpAttributeList = attributes.get();
    PROCESS_INFORMATION process{};
    const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
    if (CreateProcessW(executable.c_str(),
            command.data(),
            nullptr,
            nullptr,
            TRUE,
            flags,
            nullptr,
            executable.parent_path().c_str(),
            &startup.StartupInfo,
            &process) == FALSE) {
        error = GetLastError();
        return false;
    }
    child_output.reset();
    child_control.reset();
    owned_handle process_handle{process.hProcess};
    owned_handle thread_handle{process.hThread};

    for (const HANDLE job : {outer_job, middle_job, inner_job}) {
        if (job == nullptr) {
            continue;
        }
        if (AssignProcessToJobObject(job, process_handle.get()) == FALSE) {
            error = GetLastError();
        } else {
            BOOL in_job{};
            if (IsProcessInJob(process_handle.get(), job, &in_job) == FALSE) {
                error = GetLastError();
            } else {
                error = in_job == FALSE ? ERROR_INVALID_DATA : ERROR_SUCCESS;
            }
        }
        if (error != ERROR_SUCCESS) {
            static_cast<void>(TerminateProcess(process_handle.get(), error));
            static_cast<void>(WaitForSingleObject(process_handle.get(), 2'000U));
            return false;
        }
    }

    if (ResumeThread(thread_handle.get()) == static_cast<DWORD>(-1)) {
        error = GetLastError();
        static_cast<void>(TerminateProcess(process_handle.get(), error));
        static_cast<void>(WaitForSingleObject(process_handle.get(), 2'000U));
        return false;
    }
    child = {.process = std::move(process_handle),
        .thread = std::move(thread_handle),
        .output = std::move(output),
        .control = std::move(control),
        .pending_output = {}};
    error = ERROR_SUCCESS;
    return true;
}

inline void pump_window_messages() noexcept {
    for (MSG message{}; PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE) != FALSE;) {
        static_cast<void>(DispatchMessageW(&message));
    }
}

[[nodiscard]] inline bool wait_for_child_line(nested_job_child& child,
    const std::string_view prefix,
    std::string& line,
    const DWORD timeout_ms) {
    const auto deadline = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < deadline) {
        pump_window_messages();
        const auto newline = child.pending_output.find('\n');
        if (newline != std::string::npos) {
            line = child.pending_output.substr(0U, newline);
            child.pending_output.erase(0U, newline + 1U);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.starts_with(prefix)) {
                return true;
            }
            continue;
        }

        DWORD available{};
        if (PeekNamedPipe(child.output.get(), nullptr, 0U, nullptr, &available, nullptr) == FALSE) {
            return false;
        }
        if (available != 0U) {
            std::array<char, 256U> chunk{};
            DWORD read{};
            if (ReadFile(child.output.get(),
                    chunk.data(),
                    static_cast<DWORD>(std::min<std::size_t>(available, chunk.size())),
                    &read,
                    nullptr) == FALSE) {
                return false;
            }
            child.pending_output.append(chunk.data(), read);
        } else {
            if (WaitForSingleObject(child.process.get(), 0U) == WAIT_OBJECT_0) {
                return false;
            }
            static_cast<void>(
                MsgWaitForMultipleObjectsEx(0U, nullptr, 10U, QS_ALLINPUT, MWMO_INPUTAVAILABLE));
        }
    }
    return false;
}

[[nodiscard]] inline bool write_child_line(const std::string_view line) noexcept {
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (output == nullptr || output == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written{};
    return WriteFile(output, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) !=
               FALSE &&
           written == line.size();
}

constexpr char arm_command{'A'};

[[nodiscard]] inline bool arm_child(const nested_job_child& child) noexcept {
    DWORD written{};
    return WriteFile(child.control.get(), &arm_command, 1U, &written, nullptr) != FALSE &&
           written == 1U;
}

[[nodiscard]] inline bool wait_for_arm() noexcept {
    char command{};
    DWORD read{};
    return ReadFile(GetStdHandle(STD_INPUT_HANDLE), &command, 1U, &read, nullptr) != FALSE &&
           read == 1U && command == arm_command;
}

} // namespace inputnext::system_input::test_support
