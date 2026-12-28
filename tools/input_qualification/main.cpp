#include "capture_session.hpp"
#include "capture_window.hpp"
#include "runtime_api.hpp"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <string_view>

namespace {

namespace diagnostic = inputnext::input_qualification::diagnostic;
using diagnostic::capture_options;

[[nodiscard]] bool parse_number(std::wstring_view text, std::uint32_t& result) noexcept {
    if (text.empty()) {
        return false;
    }
    std::uint32_t value{};
    for (const wchar_t character : text) {
        if (character < L'0' || character > L'9') {
            return false;
        }
        const auto digit = static_cast<std::uint32_t>(character - L'0');
        if (value > (std::numeric_limits<std::uint32_t>::max() - digit) / 10U) {
            return false;
        }
        value = (value * 10U) + digit;
    }
    result = value;
    return true;
}

[[nodiscard]] bool parse_option_value(capture_options& parsed,
    const std::wstring_view argument,
    const wchar_t* value) {
    if (argument == L"--seconds") {
        return parsed.seconds == 0U && parse_number(value, parsed.seconds) && parsed.seconds > 0U &&
               parsed.seconds <= 60U;
    }
    if (argument == L"--output" && parsed.output.empty()) {
        parsed.output = std::filesystem::path{value};
        return parsed.output.is_absolute();
    }
    if (argument == L"--bootstrap-click-index" && !parsed.bootstrap_click_index.has_value()) {
        std::uint32_t click_index{};
        if (parse_number(value, click_index) && click_index < 64U) {
            parsed.bootstrap_click_index = click_index;
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::optional<capture_options> parse_options(int argc, wchar_t** argv) {
    capture_options parsed{};
    for (int index = 1; index < argc; ++index) {
        const std::wstring_view argument{argv[index]};
        if (argument == L"--dualsense-usb-raw" && !parsed.dualsense_usb_raw) {
            parsed.dualsense_usb_raw = true;
            continue;
        }
        if (argument == L"--gyro" && !parsed.gyro) {
            parsed.gyro = true;
            continue;
        }
        if (index + 1 >= argc || !parse_option_value(parsed, argument, argv[index + 1])) {
            return std::nullopt;
        }
        ++index;
    }
    if (parsed.seconds == 0U || parsed.output.empty()) {
        return std::nullopt;
    }
    return parsed;
}

[[nodiscard]] int run(const capture_options& arguments) {
    diagnostic::runtime_api runtime{};
    if (!runtime.initialize()) {
        std::wcerr << L"GameInput initialization failed. Expected app-local GameInputRedist.dll "
                      L"beside the executable.\n";
        return diagnostic::report_initialization_failure(runtime, arguments);
    }

    std::wcout << L"Waiting up to " << diagnostic::capture_window::startup_timeout.count()
               << L" seconds for the first GameInput reading. Begin when capture starts.\n";
    if (arguments.gyro) {
        std::wcout << L"For a callback test, capture for at least 30 seconds. Hold L2 while "
                      L"rotating the USB DualSense left and right, forward and back, and side "
                      L"to side. Release L2 before the capture ends. The report separates "
                      L"GameInput sensor polling from runtime-style reading callbacks.\n";
    }
    if (arguments.touch_details()) {
        std::wcout << L"Touch without clicking; click left and release; click right and release; "
                      L"hold each click while moving the finger; then press ordinary View and "
                      L"hand it off to a touchpad click.\n";
    }
    if (arguments.dualsense_usb_raw) {
        std::wcout << L"Experimental DualSense USB raw touch decoding is requested. It will only "
                      L"read a single advertised 64-byte input report (ID 1) with the observed "
                      L"15-button layout; it does not grant production support.\n";
        std::wcout << L"For side and latching evidence: touch without clicking and swipe; hold "
                      L"the left click for about one second and release; repeat on the right; "
                      L"then hold a click while moving across the center.\n";
    }
    if (arguments.bootstrap_click_index.has_value()) {
        std::wcout
            << L"Experimental native bootstrap measurement will use raw controller button index "
            << *arguments.bootstrap_click_index
            << L" after callback source baseline is observed; this diagnostic does not qualify or "
               L"grant production support.\n";
    }
    std::wcout.flush();

    return diagnostic::run_capture(runtime, arguments);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        const auto arguments = parse_options(argc, argv);
        if (!arguments.has_value()) {
            std::wcerr << L"Usage: inputnext_input_qualification --seconds 1..60 --output "
                          L"<absolute-json-path> [--bootstrap-click-index 0..63] "
                          L"[--dualsense-usb-raw] [--gyro]\n";
            return 2;
        }
        return run(*arguments);
    } catch (const std::exception& error) {
        static_cast<void>(std::fprintf(stderr, "Input qualification failed: %s\n", error.what()));
        return 4;
    } catch (...) {
        static_cast<void>(std::fputs("Input qualification failed: unknown exception\n", stderr));
        return 4;
    }
}
