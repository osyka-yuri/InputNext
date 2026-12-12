# Development

## Requirements

- Windows with Visual Studio C++ Build Tools and a Windows SDK.
- CMake 4.4.4 or newer and Ninja on `PATH`.
- PowerShell 7.6 or newer for the scripts.
- clang-format and clang-tidy 23.1.7 on `PATH` for quality checks.
- clang-cl 23.1.7 on `PATH` for the Undefined native profile.
- PSScriptAnalyzer 1.25.0 or newer for PowerShell analysis and formatting.

Runtime builds use the Rust toolchain pinned in `rust-toolchain.toml` to build `inputnext-delivery.exe`. For x86 builds, run `rustup target add i686-pc-windows-msvc` from the repository root. [CI and release tooling](ci.md)

Use a Visual Studio Developer PowerShell configured for x64 or x86. CMake defaults to `cl` when no compiler is supplied, using the compiler and SDK from that environment. It preserves the resolved compiler on subsequent configurations and rejects a target that does not match the preset. Project targets use C++23, standard C++ exception handling (`/EHsc`), the static MSVC runtime, strict conformance and warnings as errors. Dependency sources do not inherit project warning options.

Project targets define `NOMINMAX`; dependency targets retain their own compile definitions. Core SDK C consumers build as C17 with the matching C compiler; C++ consumers retain C++23.

MSVC also enables additional conversion, enum-switch and virtual-destructor warnings, `/sdl` security checks, and `/options:strict`. Compiler-specific options are excluded from clang-cl builds.

Catch2 3.16.1 is downloaded and SHA-256 verified during the first test-enabled configure. It builds as C++23 to match the test executables and their standard-library support. Native GameInput builds also download and verify the pinned Microsoft GameInput package. The profile parser uses toml++ 3.5.1, downloaded with an exact SHA-256 and compiled once with a private TOML 1.0 interface. Subsequent builds reuse dependencies in their build directory. Ordinary tests require no controller hardware. Dependencies are pinned; builds do not silently follow upstream releases.

The scripts declare PowerShell 7.6 through `#Requires` and run in the process used to invoke them. Use `pwsh -NoProfile -File ./tools/verify.ps1` from an appropriate Developer shell when selecting an installed PowerShell executable explicitly.

## Build and test

From an x64 Developer PowerShell:

```powershell
./tools/verify.ps1 -Architecture x64
```

For x86, open an x86 Developer PowerShell and run:

```powershell
./tools/verify.ps1 -Architecture x86
```

The script configures, builds, and runs CTest. Any failed step returns an error. Logs and a CTest JUnit report are saved under `build/windows-<architecture>/verification/<run>/`. CTest output for each discovered Catch2 case is stored in its test target's build directory under `results/`.

Run the quality gates as well:

```powershell
./tools/verify.ps1 -Architecture x64 -CheckQuality
```

This first checks PowerShell analysis and formatting and C/C++ formatting, then enables clang-tidy for the Default native profile while compiling project targets, builds, and runs CTest. clang-tidy uses the same target architecture and exception model as the build. Analysis warnings fail the build. Third-party targets are excluded from the project analysis policy. Unchanged objects reuse their previous analysis; changes to `.clang-tidy` invalidate project objects.

Without `-CheckQuality`, the script explicitly disables clang-tidy for the build. Quality checks never rewrite sources or install tools.

Headers must compile on their own. Include directly used declarations rather than relying on unrelated headers, and keep a source file's corresponding header first. Preserve required SDK include order. Include-cleaner excludes Windows SDK `um`/`shared` headers, selected CRT wrappers and toml++ headers; intentional project re-exports use IWYU annotations.

### Native analysis and sanitizers

Select a native profile:

| Profile | Architecture | Compiler | Checks |
| --- | --- | --- | --- |
| `Default` | x64, x86 | MSVC-compatible | Ordinary build; clang-tidy with `-CheckQuality` |
| `Release` | x64, x86 | MSVC-compatible | Release preset with mandatory historical DXSDK XInput checks |
| `Analyze` | x64 | MSVC | `/analyze` for production and test targets |
| `Address` | x64, x86 | MSVC | AddressSanitizer |
| `Undefined` | x64 | clang-cl | UndefinedBehaviorSanitizer, with recovery disabled |

```powershell
./tools/verify.ps1 -Architecture x64 -NativeProfile Release
./tools/verify.ps1 -Architecture x86 -NativeProfile Release
./tools/verify.ps1 -Architecture x64 -NativeProfile Analyze
./tools/verify.ps1 -Architecture x64 -NativeProfile Address
./tools/verify.ps1 -Architecture x86 -NativeProfile Address
./tools/verify.ps1 -Architecture x64 -NativeProfile Undefined
```

Ordinary local runs skip historical DirectX SDK differential tests when the reference DLLs are absent. Enable mandatory verification via `./tools/verify.ps1 -NativeProfile Release`, `-RequireDxsdkReferences`, the `windows-x64-release` / `windows-x86-release` CTest presets, configure-time `-DINPUTNEXT_REQUIRE_DXSDK_REFERENCES=ON` (or `-DINPUTNEXT_PRODUCTION=ON` when tests are enabled), or `INPUTNEXT_REQUIRE_DXSDK_REFERENCES=1` (or `true`) in the test environment.

Mandatory DirectX SDK verification requires:

- All four XInput slots (0–3) unoccupied on the host for both architectures, including virtual controllers, so disconnected-slot checks and `XUSER_INDEX_ANY` zero-device parity run completely against Microsoft binaries.
- Architecture-matched reference binaries verified against the SHA-256 hashes pinned in `dxsdk_reference_specs()` (`tests/cpp/integration/xinput/dll/diff_references.cpp`):

| Reference binary | x64 variable | x86 variable | Generic fallback |
| --- | --- | --- | --- |
| DirectX SDK June 2010 (`xinput1_3.dll`) | `INPUTNEXT_DXSDK_XINPUT13_X64_PATH` | `INPUTNEXT_DXSDK_XINPUT13_X86_PATH` | `INPUTNEXT_DXSDK_XINPUT13_PATH` |
| DirectX SDK October 2005 (`xinput9_1_0.dll`) | `INPUTNEXT_DXSDK_XINPUT910_X64_PATH` | `INPUTNEXT_DXSDK_XINPUT910_X86_PATH` | `INPUTNEXT_DXSDK_XINPUT910_PATH` |

The generic variable is used only when the matching architecture-specific variable is unset. If a generic variable resolves to the opposite architecture's pinned hash, that target is treated as missing for the active architecture. Any missing file or SHA-256 mismatch on an explicit or resolved reference path fails the test immediately rather than skipping.

Profiles use separate build directories with `-analyze`, `-asan`, or `-ubsan` suffixes and retain verification logs there. `Analyze` also builds a separate production-only tree. Diagnostic profiles keep compiler warnings as errors; `-CheckQuality` checks formatting and PowerShell without adding clang-tidy to their compilation.

The Address profile requires the MSVC AddressSanitizer component. It disables incompatible runtime checks and incremental linking. Undefined uses the static release CRT and checks C++ sanitizer runtime linkage during configuration. Pure C targets use the C sanitizer runtime; C++ links also require vptr support. These profiles instrument project targets and Catch2; prebuilt SDK binaries are unchanged.

Undefined pins clang-cl 23.1.7 and verifies both compiler-rt library hashes. Its isolated overflow probe must produce the expected UBSan report and terminate with recovery disabled. An uninstrumented or recovering probe fails this check.

The XInput export test checks the complete PE export tables. Default, Release and Address require only the established InputNext exports. Undefined additionally requires the exact compiler-rt name set in `tests/support/abi/ubsan_runtime_exports.hpp`, independently of its ordinal assignment. Prefix masks and unknown symbols are rejected. Review this list and the runtime hashes in `cmake/Sanitizers.cmake` together when updating LLVM.

These profiles also have matching build and test presets, for example:

```powershell
cmake --preset windows-x64-asan
cmake --build --preset windows-x64-asan
ctest --preset windows-x64-asan
```

Stress tests are optional and are built only when explicitly enabled:

```powershell
./tools/verify.ps1 -Architecture x64 -CheckQuality -IncludeStress
```

Use `-IncludeStress -TestRegex '^devices\.stress\.'` to run only the device stress cases. The script explicitly disables their build option on ordinary runs, so a previous stress run does not change the next run's selection.

The equivalent native commands are:

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64
ctest --preset windows-x64
```

CTest requires the test executables to be built first. List cases or select one by its full name:

```powershell
ctest --preset windows-x64 --show-only
./tools/verify.ps1 -Architecture x64 -TestRegex '^harness\.cpp23_is_enabled$'
```

Catch2 tags also provide CTest labels. Run one test level after building:

```powershell
ctest --preset windows-x64 -L '^unit$'
ctest --preset windows-x64 -L '^component$'
```

An empty selection is an error. The harness checks C++23 support and verifies that an intentional assertion failure returns a nonzero status and releases its fixture resource. The intentional failure runs only inside its parent check; it is excluded from ordinary Catch2 discovery.

Configure without tests to omit Catch2 entirely:

```powershell
cmake --preset windows-x64 -B build/windows-x64-no-tests -DBUILD_TESTING=OFF
cmake --build build/windows-x64-no-tests
```

`INPUTNEXT_BUILD_DIAGNOSTICS` controls the interactive diagnostic independently of tests and defaults to `OFF`. The x86 and x64 development presets enable it; Release and production presets disable it. It requires the GameInput runtime and is separate from the runtime DLLs and XInput bundle.

For production distribution archives without tests or interactive diagnostics:

```powershell
cmake --preset windows-x64-production
cmake --build --preset windows-x64-production
```

Use `windows-x86-production` from an x86 Developer PowerShell for the corresponding 32-bit archives. See [distribution](distribution.md) for contents and verification.

`INPUTNEXT_BUILD_GAMEINPUT` defaults to `ON` for both architectures. Each build deploys the matching GameInput runtime and Raw Input proxy. Configure a portable-only build explicitly to omit the SDK and diagnostic:

```powershell
cmake --preset windows-x64 -B build/windows-x64-portable -DBUILD_TESTING=OFF -DINPUTNEXT_BUILD_GAMEINPUT=OFF -DINPUTNEXT_BUILD_DIAGNOSTICS=OFF
cmake --build build/windows-x64-portable
```

Portable libraries, including history capture and merging, require no GameInput package or controller hardware.

Output policy, authority and native execution also build for both architectures without GameInput. Policy has no device or focus implementation dependency; authority uses the registry and focus observer. Execution adds scheduling and owned native sinks. Ready input and XInput reads do not wait for native delivery.

Focus observation and XInput presentation also build for both architectures without GameInput. Their native types and current-process focus source use the Windows SDK.

## XInput bundle

See [distribution](distribution.md) for optimized packages and archive verification, and [XInput DLL bundle](xinput-dll.md) for development Release bundles, deployment and manual checks. The bundle is omitted when GameInput is disabled.

The [Core SDK](core-sdk.md) is exposed by the same runtime. `INPUTNEXT_BUILD_SDK_EXAMPLES=ON` builds its optional C/C++ example separately from the bundle. Pure C and C++ ABI contract checks are included in ordinary tests.

The [DirectInput 8 facade](directinput.md) uses the same runtime. Build
`inputnext_dinput_bundle` to include `dinput8.dll` alongside the XInput bundle. Its
format, COM, input, focus and DLL checks participate in the matching architecture's
ordinary verification and diagnostic profiles.

## Formatting

The C++ style starts from LLVM with four-space indentation, a 100-column limit, left-aligned pointers and references, and LF line endings. Wrapped parameter and argument lists use one item per line. Includes are sorted within existing blocks; comment text is preserved.

Use the repository's `.clang-format` with clang-format 23.1.7. Check C/C++ source without changing it:

```powershell
clang-format --dry-run --Werror tests/harness/runner_checks.cpp
```

Run PowerShell analysis and formatting and C/C++ formatting without rebuilding:

```powershell
./tools/check_quality.ps1
```

PowerShell uses the built-in `CodeFormattingOTBS` profile: four-space indentation and opening braces on the same line. Static analysis uses PSScriptAnalyzer's default rules. To apply formatting explicitly, run the module's formatter and review the result:

```powershell
Import-Module PSScriptAnalyzer -MinimumVersion 1.25.0
$path = './tools/verify.ps1'
$source = Get-Content -LiteralPath $path -Raw
$formatted = Invoke-Formatter -ScriptDefinition $source -Settings CodeFormattingOTBS
Set-Content -LiteralPath $path -Value $formatted -NoNewline -Encoding utf8NoBOM
```

The formatting check compares normalized line endings. Both formatting and static analysis must pass.

## Test organization

Catch2 is the C++ test framework. CTest discovers cases individually, and Catch2 tags become CTest labels. Place cases under `tests/cpp/<level>/<subsystem>` and classify them by their dependency boundary:

| Level | Scope |
|---|---|
| Unit | Values, validation, arithmetic, codecs and projections tested in isolation. |
| Component | A production component exercised with controlled dependencies. |
| Integration | Production components composed together, or filesystem, native API, DLL and process boundaries. |

For example, `unit/xinput` checks translation and key mapping, `component/xinput` checks presentation through production bindings and focus observation, and `integration/xinput/dll` checks exports, dispatch, loading and module lifetime. `tests/harness` checks the runner and its failure cleanup.

Under `tests/cpp/integration/xinput/dll`, differential ABI suites use `inputnext_xinput_diff_probe` alongside `controlled_runtime_fixture` to test PE exports, argument validation precedence, x86 `stdcall` stack cleanup, guarded output buffers, disconnected parity against Microsoft DLLs, connected-slot callbacks, and disconnect transitions without controller hardware. Automated ABI and fixture tests do not cover physical controller hardware, live driver metadata, physical vibration, or game compatibility; use [manual checks](xinput-dll.md#manual-game-check) and [GameInput hardware checks](gameinput.md).

When at least one XInput controller slot is connected, run `inputnext_xinput_diff_probe` explicitly in `hardware` mode (`hardware <system|dir|dll> <1.3|1.4|9.1.0> [path]`) for manual result comparison; it is not an automated compatibility test:

```powershell
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release --target inputnext_xinput_bundle inputnext_xinput_diff_probe
./build/windows-x64-release/tests/cpp/integration/xinput/dll/inputnext_xinput_diff_probe.exe hardware system 1.4
./build/windows-x64-release/tests/cpp/integration/xinput/dll/inputnext_xinput_diff_probe.exe hardware dir 1.4 ./build/windows-x64-release/xinput
```

`hardware` mode checks `XInputGetState` immediately on startup, fails if zero slots are connected, and prints connected-slot `XInputGetCapabilities`, `1.4` ordinal 108, and `1.3`/`1.4` gamepad `XInputGetBatteryInformation` results alongside x86 stack cleanup and guard status for side-by-side manual inspection.

Controlled native ports let integration suites exercise recovery, ownership and blocked operations without controller hardware. GameInput, native history, SDK mapping, diagnostic supervision and DLL integration tests build for both architectures. Diagnostic supervision tests require `INPUTNEXT_BUILD_DIAGNOSTICS=ON`.

The native callback-drain case under `tests/cpp/integration/gameinput/native` requires a physical controller and runs explicitly as described in [GameInput](gameinput.md). Its exception-handling regression uses an active callback and joinable thread in an isolated child process without a controller. Hardware checks remain separate from automatic CTest runs.

Group cases by behavioral contract and share focused fixtures and synchronization helpers. Concurrency is a test property, not a separate integration level. Workers collect outcomes; assertions run after cleanup and join. Tests use explicit synchronization to reach the required interleaving, with bounded timeouts for failure isolation.

Only executor component tests link the instrumented executor. Both variants share the production engine; production libraries and integration tests contain no startup fault controls.

### Native system input qualification

Use a dedicated interactive Windows VM or an isolated test session. Run the build from a foreground Developer PowerShell at the repository root.

```powershell
$arch = 'x64' # Use 'x86' in an x86 Developer PowerShell.
cmake --preset "windows-$arch"
cmake --build --preset "windows-$arch" --target inputnext_runtime_session_tests
```

Keep the test window in focus and leave the keyboard and mouse untouched during the run. When changing token checks, run the qualification from both a standard and an elevated PowerShell.

```powershell
$env:INPUTNEXT_SYSTEM_INPUT_QUALIFICATION_ISOLATED = '1'
try {
    & "./build/windows-$arch/tests/cpp/integration/runtime/session/inputnext_runtime_session_tests.exe" 'runtime.system_input.qualification.*'
} finally {
    Remove-Item Env:INPUTNEXT_SYSTEM_INPUT_QUALIFICATION_ISOLATED
}
```

The suite checks Right Arrow (extended scan code), left mouse button and one press and release per swipe. The two-window case rejects a new press outside the game during capture and checks release when capture ends. The motion cases verify relative movement without button mappings, the first scroll step with pointer movement disabled, and click delivery with and without a motion burst. The Job cases check releases after the game process or its inner Job terminates while the companion survives in the outer Job.

Check every result. A skipped case remains unqualified. Exit code `4` means all selected cases were skipped. Exit code `2` means the filter matched no cases.

CTest excludes these cases because they send native input. Qualify sleep and resume separately in a normally launched game with a physical controller. Test a key binding and a mouse-button binding by holding each mapped control across sleep and resume. Verify that cleanup releases it, it stays released while the control is held, and the next press works.
