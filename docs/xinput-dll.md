# XInput DLL bundle

The x86 and x64 bundles provide `xinput1_3.dll`, `xinput1_4.dll` and `xinput9_1_0.dll` through one app-local `inputnext_runtime.dll`. Each uses the [XInput presentation](xinput.md) for GameInput state, events and rumble. Select the architecture of the game executable. Keep all InputNext DLLs in a process from the same bundle.

## Installation

For game installation and removal, see [Install in a game](installation.md). Hosts that load DLLs from another directory must follow the [loader rules](#lifetime-and-compatibility).

## Build

Use the [production distribution](distribution.md) for deployment. To build only a development Release bundle, run from an x64 Developer PowerShell:

```powershell
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release --target inputnext_xinput_bundle
```

The files are written to `build/windows-x64-release/xinput/`. This directory contains the three XInput DLLs, `inputnext_runtime.dll`, `GameInputRedist.dll`, `GameInputRawInputProxy.exe` and `inputnext-delivery.exe`. Debug and sanitizer builds use separate directories.

For a 32-bit game, run the equivalent commands from an x86 Developer PowerShell:

```powershell
cmake --preset windows-x86-release
cmake --build --preset windows-x86-release --target inputnext_xinput_bundle
```

The x86 files are written to `build/windows-x86-release/xinput/`. The architecture follows the game process, even on 64-bit Windows.

See [development setup](development.md) for the toolchain and automated verification commands.

## Manual game check

Launch the game through its usual launcher. Check sticks, triggers and buttons, then rumble, focus loss and return, and controller reconnect. Confirm physical vibration separately from successful API calls. After closing the game, restore the original files if this was a temporary test. Automated loading and ABI tests do not establish game compatibility, physical output or latency.

## Native input check

Build and refresh the staged diagnostic, then run it:

```powershell
cmake --build --preset windows-x64-release --target inputnext_xinput_manual_native_stage
./build/windows-x64-release/tests/cpp/integration/xinput/dll/manual-native/inputnext_xinput_import_probe.exe --native-manual
```

Activate the probe's window with a controller connected during its 120-second observation window. Native startup can extend that time if GameInput does not return. The check requires matching local bundle files and a successful connected-state read through the normally imported DLL while the window is foreground. Missing prerequisites cause failure. It does not test physical rumble or replace the game check.

Use `windows-x86-release` and its build directory for the same check through the x86 DLLs.

## Lifetime and compatibility

The 1.3 and 9.1.0 facades have a normal import dependency on 1.4. With the complete bundle beside the executable and no XInput 1.4 already loaded, Windows loads the local companion before the importing facade initializes. Loading a facade does not start GameInput.

This load order does not override a previously loaded XInput 1.4 or prevent another component from loading a system copy by absolute path. Omitting the local companion can silently select the system DLL. For game replacement, deploy beside the executable. Hosts loading a bundle from another directory must set a dependency search policy, such as `LoadLibraryExW` with `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32`. These rules do not guarantee compatibility with every third-party XInput interceptor.

API discovery creates the shared control owner without starting a native session. `XInputEnable` stores the latest requested state across facades, including before startup. An ordinary call starts the session when foreground is confirmed; a cold background or unavailable observation leaves startup pending. The stored Enable state is applied before the service becomes visible. Native startup failure is terminal for that process; restart after correcting the dependency failure.

An accepted runtime provider remains loaded until process termination. Facades can be unloaded and reloaded after their callers finish. Callers must retain their module reference throughout a call and discard function pointers before releasing the last reference. Call XInput outside `DllMain`. Process termination performs no blocking runtime teardown through DLL detach or static destruction.

Argument checks precede runtime discovery, while flavor-specific unsupported queries take precedence over argument checks. Invalid user indices and required null pointers return `ERROR_BAD_ARGUMENTS` without modifying outputs; `XInputGetKeystroke` also accepts `XUSER_INDEX_ANY`. Ordinal 101 (`XInputWaitForGuideButton`) requires a valid user index and a non-null `context` (`ERROR_BAD_ARGUMENTS` otherwise), while ignoring reserved `flags`. In `xinput1_4.dll`, ordinal 108 rejects unsupported `version` values with `ERROR_INVALID_DATA` after index, flag, and pointer checks.

Where legacy Windows inbox shims diverge, InputNext follows the DirectX SDK contract: `XInputGetDSoundAudioDeviceGuids` (`xinput1_3.dll` and `xinput9_1_0.dll`) rejects invalid indices or null GUID pointers without dereferencing null pointers or zeroing GUIDs, and `XInputGetKeystroke` returns `ERROR_DEVICE_NOT_CONNECTED` on disconnected slots without modifying outputs. When no runtime service is available, validated calls leave outputs unchanged except for `XInputGetBatteryInformation`, which clears the battery buffer. Validated battery queries also clear the buffer on subsequent runtime failures, whereas `XInputGetAudioDeviceIds` can update required counts and retain an earlier endpoint write when returning `ERROR_INSUFFICIENT_BUFFER`; other validated call failures leave outputs unchanged. Service-level contracts for queries and keystrokes are documented in [XInput presentation](xinput.md#queries) and [XInput events](xinput-events.md).

The facades preserve the established XInput export names and ordinals. `xinput1_3.dll` does not export ordinal 108. In `xinput1_4.dll`, ordinal 108 uses the four-argument, 32-byte extended capabilities ABI. The facade translates the existing 28-byte runtime representation without changing runtime ABI v1.

ABI negotiation does not enforce release identity. Mixed-release facade and runtime binaries are unsupported. Follow the [installation instructions](installation.md) when updating. Native Guide wait/cancel and controller power-off retain their unsupported outcomes at the DLL ABI; the [typed C++ Guide waits](xinput-events.md#typed-guide-waits) have a separate contract. The shared runtime exports the [Effects C SDK](effects-sdk.md) query at ordinal 2 and the [Core C SDK](core-sdk.md) query at ordinal 3.
