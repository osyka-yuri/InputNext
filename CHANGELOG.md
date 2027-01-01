# Changelog

## [1.7.0] - Gyroscope Aiming

### Added

- Aim with the gyroscope on a DualSense or DualSense Edge over USB. Choose which button or trigger to hold and adjust sensitivity, inversion and the dead zone in `[input.gyro]`.
- Use touchpad clicks, cursor control and gestures on DualSense Edge over USB.
- Game integrations can use Core ABI 1 to check whether gyro aiming is active without starting a session.
- Check gyroscope readings and callback timing on both DualSense models with the optional `--gyro` diagnostic.

Gyro aiming is off by default. It requires `inputnext-delivery.exe` and a game that accepts mouse and gamepad input together. Touchpad clicks still work while aiming. Lift your fingers after aiming to resume cursor control and gestures.

## [1.6.0] - Advanced Remapping

### Added

- Assign an action to a combination of buttons and triggers on one controller. For example, hold LB and D-pad Up to send F5. Longer combinations take priority when buttons overlap.
- Assign several actions to one control or combination. Mix gamepad controls, keyboard keys, mouse buttons and wheel steps. Shared keys and mouse buttons stay pressed until their last binding releases them.
- Apply the same button combinations to current and historical gamepad readings. Reading history does not resend keyboard or mouse input.

## [1.5.0] - Advanced Touchpad Gestures

### Added

- Bind diagonal, long and two-finger swipes, double taps, long presses, circles, right-angle strokes, pinches and rotations on supported USB DualSense touchpads.
- Choose actions by starting zone and held buttons. Adjust swipe distance and duration, or reserve gestures so they do not move the mouse cursor. See `examples/touchpad-gestures.toml` in the archive.

### Upgrade Notes

Install `inputnext_runtime.dll` and `inputnext-delivery.exe` from the same archive. Older companions cannot read the new gesture bindings.

### Fixed

- Restore keyboard and mouse input on Wine and Proton, including the first wheel step when touchpad cursor control is disabled. Wine and Proton support remains experimental.

### Changed

- Update the bundled Microsoft GameInput runtime to 4.1.327.

## [1.4.3]

### Fixed

- Restore USB DualSense rumble and adaptive triggers on Wine and Proton.

### Documentation

- Document the GE-Proton launch option for USB DualSense controllers that move to another XInput slot after startup.

## [1.4.2]

### Fixed

- Fix XInput argument validation and error handling. Correct the extended capabilities ABI (ordinal 108) in XInput 1.4 and remove that export from XInput 1.3.
- Allow DirectInput 8 to initialize when the system `dinput8.dll` lacks `GetdfDIJoystick`, as on Wine.

### Changed

- Update the bundled Microsoft GameInput runtime to 4.1.324.

### Documentation

- Document how to avoid duplicate GameInput controllers on Wine and Proton.

## [1.4.1]

### Fixed

- Restore USB DualSense touchpad clicks, cursor control, and gestures broken by the GameInput update.

## [1.4.0]

### Added

- Map controller buttons, triggers, and supported DualSense touchpad clicks to mouse buttons or wheel steps in per-game profiles.
- Enable one-finger cursor control, two-finger scrolling, and tap-to-drag on supported USB DualSense controllers. Bind swipes and one- or two-finger taps to keys, mouse buttons, or wheel steps.

### Changed

- `inputnext-delivery.exe` replaces `inputnext-keyboard.exe`. Install it and `inputnext_runtime.dll` from the same archive beside the game's executable.
- Update the bundled Microsoft GameInput runtime to 4.1.315.

## [1.3.0]

### Added

- Map controller buttons, triggers, and DualSense touchpad clicks on supported connections to individual keys in `inputnext.toml`. Games must accept injected keyboard input alongside gamepad input.
- Install the bundled `inputnext-keyboard.exe` beside `inputnext_runtime.dll` to enable keyboard delivery. The companion attempts to release held keys on focus loss, sleep, or game exit.

## [1.2.0]

### Added

- DirectInput 8 support for x86 and x64 games through `dinput8.dll`, including immediate and buffered gamepad input, event notifications, and foreground and background exclusive acquisition on supported devices.
- Software force feedback in foreground exclusive mode. Supported gamepads render constant, ramp, and periodic effects as rumble.
- Optional digital trigger buttons. Set `digital_triggers = true` in `inputnext.toml` to expose LT and RT as buttons alongside their analog axes.

### Changed

- Updated GameInput to 4.1.314. On supported DualSense USB connections, InputNext now uses native touch coordinates to determine which side of the touchpad was clicked.

## [1.1.0]

### Added

- Remap buttons and analog triggers per game through `inputnext.toml`. Profiles accept Universal, PlayStation, and Xbox control names. Mapped input is available through XInput and the Core SDK.
- On supported DualSense USB connections, mechanical touchpad clicks default to View on the left and Menu on the right. Both sides can be remapped or disabled.

### Fixed

- XInput delivers the required key releases when input history resets, preventing keys already reported to the game from getting stuck.

## [1.0.0]

- GameInput-backed XInput replacements (`xinput1_3.dll`, `xinput1_4.dll`, `xinput9_1_0.dll`) sharing a single runtime.
- Core and Effects C SDKs for controller input, input history, and feedback, with C/C++ examples.
- DualSense and DualSense Edge support for USB rumble, adaptive triggers, LEDs, and HD haptics. Bluetooth supports input only; HD haptics require a compatible audio endpoint.
- Per-game profiles for persistent trigger effects. Game-driven effects require an Effects SDK integration.
- Separate x86 and x64 packages with runtime binaries, SDKs, examples, debug symbols, checksums, and third-party notices.
