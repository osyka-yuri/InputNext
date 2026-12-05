#include "pipe_io.hpp"
#include "transport.hpp"
#include "wire.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <sddl.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace inputnext::system_input::detail {
namespace {

using clock = pipe_clock;
using std::chrono::milliseconds;
constexpr milliseconds initialization_timeout{2000};

class child_process_guard final {
public:
    explicit child_process_guard(const HANDLE process) noexcept : process_(process) {}

    child_process_guard(const child_process_guard&) = delete;
    child_process_guard& operator=(const child_process_guard&) = delete;
    child_process_guard(child_process_guard&&) = delete;
    child_process_guard& operator=(child_process_guard&&) = delete;

    ~child_process_guard() noexcept {
        if (!keep_ && process_ != nullptr && process_ != INVALID_HANDLE_VALUE) {
            static_cast<void>(TerminateProcess(process_, ERROR_PROCESS_ABORTED));
            static_cast<void>(WaitForSingleObject(process_, 2000U));
        }
    }

    void keep() noexcept { keep_ = true; }

private:
    HANDLE process_{};
    bool keep_{};
};

class local_memory final {
public:
    explicit local_memory(const HLOCAL value = nullptr) noexcept : value_(value) {}

    local_memory(const local_memory&) = delete;
    local_memory& operator=(const local_memory&) = delete;
    local_memory(local_memory&&) = delete;
    local_memory& operator=(local_memory&&) = delete;

    ~local_memory() noexcept {
        if (value_ != nullptr) {
            static_cast<void>(LocalFree(value_));
        }
    }

    [[nodiscard]] HLOCAL get() const noexcept { return value_; }

private:
    HLOCAL value_{};
};

[[nodiscard]] std::uint64_t filetime_value(const FILETIME value) noexcept {
    ULARGE_INTEGER combined{};
    combined.LowPart = value.dwLowDateTime;
    combined.HighPart = value.dwHighDateTime;
    return combined.QuadPart;
}

[[nodiscard]] bool process_creation_time(const HANDLE process,
    std::uint64_t& creation_time) noexcept {
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(process, &created, &exited, &kernel, &user) == FALSE) {
        return false;
    }
    creation_time = filetime_value(created);
    return creation_time != 0U;
}

[[nodiscard]] bool logon_sid_string(std::wstring& output, DWORD& error) noexcept {
    HANDLE raw_token{};
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token) == FALSE) {
        error = GetLastError();
        return false;
    }
    const unique_handle token{raw_token};

    DWORD required{};
    static_cast<void>(GetTokenInformation(token.get(), TokenGroups, nullptr, 0U, &required));
    if (required == 0U) {
        error = GetLastError();
        return false;
    }
    std::vector<std::byte> storage;
    try {
        storage.resize(static_cast<std::size_t>(required));
    } catch (...) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    if (GetTokenInformation(token.get(), TokenGroups, storage.data(), required, &required) ==
        FALSE) {
        error = GetLastError();
        return false;
    }

    const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(storage.data());
    for (DWORD index{}; index < groups->GroupCount; ++index) {
        const auto& group = groups->Groups[index];
        if ((group.Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID) {
            LPWSTR raw_sid{};
            if (ConvertSidToStringSidW(group.Sid, &raw_sid) == FALSE) {
                error = GetLastError();
                return false;
            }
            const local_memory sid{reinterpret_cast<HLOCAL>(raw_sid)};
            try {
                output.assign(raw_sid);
            } catch (...) {
                error = ERROR_NOT_ENOUGH_MEMORY;
                return false;
            }
            return true;
        }
    }
    error = ERROR_NO_SUCH_LOGON_SESSION;
    return false;
}

[[nodiscard]] bool
random_bytes(std::uint8_t* output, const std::size_t length, DWORD& error) noexcept {
    if (length > static_cast<std::size_t>(std::numeric_limits<ULONG>::max())) {
        error = ERROR_INVALID_PARAMETER;
        return false;
    }
    const auto status = BCryptGenRandom(nullptr,
        output,
        static_cast<ULONG>(length),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) {
        error = static_cast<DWORD>(status);
        return false;
    }
    return true;
}

[[nodiscard]] std::wstring hex_lower(const std::uint8_t* bytes, const std::size_t length) {
    constexpr std::array<wchar_t, 16U> digits{L'0',
        L'1',
        L'2',
        L'3',
        L'4',
        L'5',
        L'6',
        L'7',
        L'8',
        L'9',
        L'a',
        L'b',
        L'c',
        L'd',
        L'e',
        L'f'};
    std::wstring result;
    result.reserve(length * 2U);
    for (std::size_t index{}; index < length; ++index) {
        result.push_back(digits[static_cast<std::size_t>(bytes[index] >> 4U)]);
        result.push_back(digits[static_cast<std::size_t>(bytes[index] & 0x0fU)]);
    }
    return result;
}

[[nodiscard]] std::wstring quote_argument(const std::wstring& argument) {
    std::wstring result;
    result.reserve(argument.size() + 2U);
    result.push_back(L'"');
    std::size_t slashes{};
    for (const auto character : argument) {
        if (character == L'\\') {
            ++slashes;
            continue;
        }
        if (character == L'"') {
            result.append((slashes * 2U) + 1U, L'\\');
            result.push_back(L'"');
            slashes = 0U;
            continue;
        }
        result.append(slashes, L'\\');
        slashes = 0U;
        result.push_back(character);
    }
    result.append(slashes * 2U, L'\\');
    result.push_back(L'"');
    return result;
}

[[nodiscard]] std::wstring pipe_name(const std::array<std::uint8_t, 16U>& random) {
    constexpr std::wstring_view root{L"\\\\.\\pipe\\InputNext.Delivery."};
    return std::wstring{root} + hex_lower(random.data(), random.size());
}

[[nodiscard]] bool create_pipe(const std::wstring& name, HANDLE& pipe, DWORD& error) noexcept {
    std::wstring sid;
    if (!logon_sid_string(sid, error)) {
        return false;
    }
    std::wstring descriptor_text;
    try {
        descriptor_text = L"D:P(A;;GA;;;" + sid + L")";
    } catch (...) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    PSECURITY_DESCRIPTOR raw_descriptor{};
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(descriptor_text.c_str(),
            SDDL_REVISION_1,
            &raw_descriptor,
            nullptr) == FALSE) {
        error = GetLastError();
        return false;
    }
    const local_memory descriptor{reinterpret_cast<HLOCAL>(raw_descriptor)};
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.lpSecurityDescriptor = raw_descriptor;
    security.bInheritHandle = FALSE;

    constexpr DWORD open_mode{
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE};
    constexpr DWORD pipe_mode{
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS};
    pipe = CreateNamedPipeW(name.c_str(),
        open_mode,
        pipe_mode,
        1U,
        static_cast<DWORD>(wire::max_frame_size),
        static_cast<DWORD>(wire::max_frame_size),
        0U,
        &security);
    if (!handle_valid(pipe)) {
        error = GetLastError();
        return false;
    }
    static_cast<void>(SetHandleInformation(pipe, HANDLE_FLAG_INHERIT, 0U));
    return true;
}

struct child_identity final {
    HANDLE handle{};
    DWORD process_id{};
    std::uint64_t creation_time{};
};

[[nodiscard]] bool peer_matches_child(const pipe_context& context,
    const child_identity& child,
    DWORD& error) noexcept {
    ULONG client_pid{};
    if (GetNamedPipeClientProcessId(context.pipe, &client_pid) == FALSE) {
        error = GetLastError();
        return false;
    }
    if (client_pid == 0U || client_pid != child.process_id ||
        GetProcessId(child.handle) != child.process_id ||
        WaitForSingleObject(child.handle, 0U) != WAIT_TIMEOUT) {
        error = ERROR_INVALID_OWNER;
        return false;
    }
    const unique_handle client{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
        FALSE,
        static_cast<DWORD>(client_pid))};
    if (!handle_valid(client.get())) {
        error = GetLastError();
        return false;
    }
    std::uint64_t observed_creation{};
    std::uint64_t retained_creation{};
    if (!process_creation_time(client.get(), observed_creation) ||
        !process_creation_time(child.handle, retained_creation)) {
        error = GetLastError();
        return false;
    }
    if (observed_creation != child.creation_time || retained_creation != child.creation_time ||
        WaitForSingleObject(client.get(), 0U) != WAIT_TIMEOUT) {
        error = ERROR_INVALID_OWNER;
        return false;
    }
    return true;
}

[[nodiscard]] DWORD error_or_invalid(const DWORD error) noexcept {
    return error != ERROR_SUCCESS ? error : ERROR_INVALID_DATA;
}

[[nodiscard]] bool handshake(const pipe_context& context,
    const clock::time_point deadline,
    const wire::handshake& hello,
    transport_failure& failure) noexcept {
    wire::frame_buffer encoded{};
    std::size_t encoded_size{};
    if (!wire::encode(hello, encoded, encoded_size)) {
        failure = {.reason = wire::reason_protocol, .native_error = ERROR_INVALID_DATA};
        return false;
    }
    pipe_operation writer;
    pipe_frame_reader reader;
    if (!writer.valid() || !handle_valid(reader.event_handle())) {
        failure = {.reason = wire::reason_bootstrap, .native_error = ERROR_INVALID_HANDLE};
        return false;
    }

    DWORD error{};
    if (!write_wire_frame(writer,
            context,
            std::span{encoded}.first(encoded_size),
            deadline,
            error)) {
        failure = {.reason = wire::reason_bootstrap, .native_error = error_or_invalid(error)};
        return false;
    }
    std::span<const std::uint8_t> response_bytes;
    if (!wait_for_frame(reader, context, deadline, response_bytes, error)) {
        failure = {.reason = wire::reason_bootstrap, .native_error = error_or_invalid(error)};
        return false;
    }
    wire::handshake ready{};
    if (!wire::decode(response_bytes.data(), response_bytes.size(), ready)) {
        wire::message response{};
        if (wire::decode(response_bytes.data(), response_bytes.size(), response) &&
            response.type == wire::kind::error) {
            failure = {.reason = response.reason, .native_error = response.native_error};
            return false;
        }
        failure = {.reason = wire::reason_protocol, .native_error = ERROR_INVALID_DATA};
        return false;
    }
    if (!wire::ready_matches_hello(hello, ready) ||
        WaitForSingleObject(context.process, 0U) != WAIT_TIMEOUT) {
        failure = {.reason = wire::reason_protocol, .native_error = ERROR_INVALID_DATA};
        return false;
    }
    return true;
}

} // namespace

bool transport::launch_and_connect(const std::filesystem::path& executable,
    const wire::handshake& hello,
    const HANDLE cancellation,
    transport& output,
    transport_failure& failure) noexcept {
    failure = {.reason = wire::reason_bootstrap, .native_error = ERROR_INVALID_PARAMETER};
    try {
        if (!executable.is_absolute() || executable.filename() != L"inputnext-delivery.exe" ||
            hello.type != wire::kind::hello) {
            return false;
        }
        std::array<std::uint8_t, 16U> pipe_random{};
        DWORD error{};
        if (!random_bytes(pipe_random.data(), pipe_random.size(), error)) {
            failure.native_error = error_or_invalid(error);
            return false;
        }
        const auto name = pipe_name(pipe_random);
        HANDLE raw_pipe{INVALID_HANDLE_VALUE};
        if (!create_pipe(name, raw_pipe, error)) {
            failure.native_error = error_or_invalid(error);
            return false;
        }
        unique_handle pipe{raw_pipe};

        std::uint64_t parent_creation{};
        if (!process_creation_time(GetCurrentProcess(), parent_creation)) {
            failure.native_error = error_or_invalid(GetLastError());
            return false;
        }
        const auto parent_pid = GetCurrentProcessId();
        std::wstring command = quote_argument(executable.native());
        command.push_back(L' ');
        command += quote_argument(name);
        command.push_back(L' ');
        command += quote_argument(hex_lower(hello.nonce.data(), hello.nonce.size()));
        command.push_back(L' ');
        command += quote_argument(std::to_wstring(parent_pid));
        command.push_back(L' ');
        command += quote_argument(std::to_wstring(parent_creation));
        const auto directory = executable.parent_path();
        PROCESS_INFORMATION process_info{};
        const auto start_companion = [&](const DWORD flags) -> DWORD {
            // CreateProcessW can modify its command buffer on either attempt.
            auto arguments = command;
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            process_info = {};
            if (CreateProcessW(executable.c_str(),
                    arguments.data(),
                    nullptr,
                    nullptr,
                    FALSE,
                    CREATE_NO_WINDOW | flags,
                    nullptr,
                    directory.c_str(),
                    &startup,
                    &process_info) == FALSE) {
                return error_or_invalid(GetLastError());
            }
            return ERROR_SUCCESS;
        };
        error = start_companion(CREATE_BREAKAWAY_FROM_JOB);
        BOOL parent_in_job{};
        // A Job can deny breakaway while allowing an ordinary child process.
        if (error == ERROR_ACCESS_DENIED &&
            IsProcessInJob(GetCurrentProcess(), nullptr, &parent_in_job) != FALSE &&
            parent_in_job != FALSE) {
            error = start_companion(0U);
        }
        if (error != ERROR_SUCCESS) {
            failure.native_error = error;
            return false;
        }
        unique_handle child{process_info.hProcess};
        const unique_handle child_thread{process_info.hThread};
        child_process_guard child_guard{child.get()};
        static_cast<void>(SetHandleInformation(child.get(), HANDLE_FLAG_INHERIT, 0U));
        static_cast<void>(SetHandleInformation(child_thread.get(), HANDLE_FLAG_INHERIT, 0U));

        std::uint64_t child_creation{};
        if (!process_creation_time(child.get(), child_creation)) {
            failure.native_error = error_or_invalid(GetLastError());
            return false;
        }
        const auto deadline = clock::now() + initialization_timeout;
        const pipe_context context{.pipe = pipe.get(),
            .process = child.get(),
            .cancellation = cancellation};
        if (!connect_pipe(context, deadline, error)) {
            failure.native_error = error_or_invalid(error);
            return false;
        }
        if (!peer_matches_child(context,
                {.handle = child.get(),
                    .process_id = process_info.dwProcessId,
                    .creation_time = child_creation},
                error)) {
            failure.reason = wire::reason_protocol;
            failure.native_error = error_or_invalid(error);
            return false;
        }

        if (!handshake(context, deadline, hello, failure)) {
            return false;
        }

        if (!output.adopt_connection(std::move(pipe), std::move(child))) {
            failure = {.reason = wire::reason_bootstrap, .native_error = ERROR_INVALID_HANDLE};
            return false;
        }
        child_guard.keep();
        failure = {};
        return true;
    } catch (...) {
        failure.reason = wire::reason_bootstrap;
        failure.native_error = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

} // namespace inputnext::system_input::detail
