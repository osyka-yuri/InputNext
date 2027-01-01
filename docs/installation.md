# Install in a game

Install InputNext separately for each Windows game that uses XInput or the supported [DirectInput 8 input contract](directinput.md).

## Installation

1. Extract `InputNext-<version>-windows-x64.zip` for a 64-bit game or `InputNext-<version>-windows-x86.zip` for a 32-bit game. Choose by the game's architecture, even on 64-bit Windows.
2. Close the game and back up any existing files with the names listed below. Replacing another mod's XInput DLL replaces its controller implementation.
3. For XInput, copy these six files from the archive's `bin/` directly into the folder containing the game's EXE. Keep their original names:

   ```text
   xinput1_3.dll
   xinput1_4.dll
   xinput9_1_0.dll
   inputnext_runtime.dll
   GameInputRedist.dll
   GameInputRawInputProxy.exe
   ```

   To enable DirectInput 8, also copy `dinput8.dll`. For a DirectInput-only installation,
   use `dinput8.dll` and the three shared files `inputnext_runtime.dll`,
   `GameInputRedist.dll` and `GameInputRawInputProxy.exe`. Back up an existing
   `dinput8.dll`; replacing it replaces that mod's entry point.

   When updating, replace all installed InputNext DLLs and EXEs with files from one release archive.

4. Connect the controller and launch the game normally. Check buttons, sticks and triggers. For DualSense and DualSense Edge, use USB for feedback; Bluetooth supports input only.

## GameInput on Wine and Proton

For native DualSense or DualSense Edge support in Steam, select **Disable Steam Input** in the game's **Properties → Controller**. Close any controller emulators before launching the game.

If GameInput lists extra controllers, use this line in the game's **Properties → General → Launch Options** in Steam.

```sh
WINEDLLOVERRIDES="xinput1_4=b;xinput1_3,xinput9_1_0,dinput8=n,b" %command%
```

For standalone Wine, run the same line from the game directory with `wine "./Game.exe"` in place of `%command%`, using the game's executable name.

The override lets GameInput use Wine's built-in XInput 1.4 without reading back InputNext's emulated controller state. The installed InputNext DLLs still handle XInput 1.3, XInput 9.1.0, and DirectInput 8.

If a USB DualSense changes XInput slots or loses feedback after startup under GE-Proton, use this line in **Launch Options** in place of the one above. It disables GE-Proton's automatic Sony XInput fallback. [GE-Proton controller options](https://github.com/GloriousEggroll/proton-ge-custom/blob/GE-Proton11-17/docs/CONTROLLERS.md#automatic-sony-xinput-fallback)

```sh
PROTON_SONY_AUTO_XINPUT=0 WINEDLLOVERRIDES="xinput1_4=b;xinput1_3,xinput9_1_0,dinput8=n,b" %command%
```

Use Wine 11 or later for raw HID input from a USB DualSense through GameInput. Wine and Proton compatibility is experimental.

## Optional per-game profile

Place `inputnext.toml` beside the game EXE to customize controls or trigger effects. The included [example profile](../examples/inputnext.toml) enables two trigger effects. Without a file, InputNext uses the default assignments, including touchpad clicks on supported controllers. See [per-game profiles](profiles.md) for the format and controller support.

For keyboard or mouse bindings, touchpad gestures, cursor control, or gyroscope aiming, copy `inputnext-delivery.exe` beside `inputnext_runtime.dll`. Use both files from the same archive when installing or updating. [Keyboard and mouse setup](profiles.md#keyboard-and-mouse-input)

## Uninstall

Close the game, remove the files installed from this package and restore the backed-up originals. Remove any Wine or Proton launch overrides you added for InputNext.
