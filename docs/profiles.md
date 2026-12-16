# Per-game profiles

Place `inputnext.toml` beside the game executable to configure remapping, DirectInput
trigger buttons or adaptive-trigger effects. InputNext reads it when the session starts.
Restart the game after editing.

Without a readable file, buttons and triggers keep their usual assignments, supported touchpads use the defaults below, and trigger effects are off. Gamepad remapping applies through InputNext's XInput, DirectInput and Core interfaces.

## Input remapping

This profile swaps Cross and Circle and sends Options when you click the left half of the touchpad.

```toml
[input]
layout = "playstation"
remap = [
    { from = "cross", to = "circle" },
    { from = "circle", to = "cross" },
    { from = "touchpad_left", to = "options" },
]
```

`from` names a physical control or a touchpad gesture. `to` names the final control the game receives. Unlisted sources keep their default assignments. Each source may appear once, even when it has several names. Use `to = "disabled"` to disable that source. For example, disabling physical `create` still lets a touchpad rule send logical `create`.

`layout` selects the names accepted in the file. Universal names work in all layouts and are the default. The connected controller determines which sources are available.

| Control | Universal | PlayStation | Xbox |
| --- | --- | --- | --- |
| Bottom face button | `face_bottom` | `cross` × | `a` |
| Right face button | `face_right` | `circle` ○ | `b` |
| Left face button | `face_left` | `square` □ | `x` |
| Top face button | `face_top` | `triangle` △ | `y` |
| Select and menu | `select`, `menu` | `create`, `options` | `view`, `menu` |
| D-pad ↑ ↓ ← → | `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right` | Same names | Same names |
| Left and right shoulders | `left_shoulder`, `right_shoulder` | `l1`, `r1` | `lb`, `rb` |
| Left and right triggers | `left_trigger`, `right_trigger` | `l2`, `r2` | `lt`, `rt` |
| Left and right stick clicks | `left_stick_click`, `right_stick_click` | `l3`, `r3` | `ls`, `rs` |

These controls can also be gamepad destinations. Stick movement, PS/Guide and Mute are outside the remap controls.

### Trigger thresholds

With `layout = "playstation"`, `{ from = "l2", to = "l1", threshold = 0.7 }` makes L2 send L1 from 70% travel. Trigger rules that send a gamepad button, keyboard key, mouse button or wheel step accept a `threshold`. It defaults to `0.5` and must be finite, greater than `0`, and at most `1`.

A button mapped to a trigger sends full travel when pressed. A trigger mapped to another trigger keeps its analog value. If several sources send the same trigger, the highest value wins. A logical button stays pressed while any of its sources is active.

### Touchpad clicks

Touchpad names are available in `from` in every layout. These assignments also apply without a profile file.

| Source | Default game input |
| --- | --- |
| `touchpad_left` | Select (Create / View) |
| `touchpad_right` | Menu (Options / Menu) |
| `touchpad_unknown_side` | Select (Create / View) |

These mappings respond to a mechanical click. The side comes from the finger position at the start of the click and stays fixed until release. The midpoint counts as right. A click already held at connection, or a click without a usable position, uses `touchpad_unknown_side`. Set all three sources to `"disabled"` to turn off the click mappings.

InputNext verifies the standard DualSense USB descriptor on each connection and reads coordinates from the native touch surface. Both verified button layouts use index 13 for the click. The button may carry the GameInput touchpad label or be unlabeled. Other connections use ordinary remapping. If a supported connection loses reliable click data, InputNext releases the touchpad's contribution and waits for a valid physical release before accepting another click. [Qualification details](input-qualification.md#supervised-usb-qualification)

An emulated gamepad can report a touchpad click as an ordinary button without touch data. InputNext applies ordinary button remapping in that case. If Steam Input replaces the physical controller, set the game's Controller override to **Disable Steam Input** and restart the game.

## Keyboard and mouse input

New input requires the game to be in the foreground and to accept injected keyboard or mouse input alongside gamepad input. InputNext allows one delivery session per desktop in a Windows logon session. The game and companion must have the same integrity level. On Windows, the companion must also have UIAccess disabled. [Companion setup](installation.md#optional-per-game-profile)

Keyboard and mouse delivery on Wine and Proton is experimental. InputNext ignores Wine's UIAccess flag only when Wine reports it even without a token. Windows privilege isolation and sleep notifications may be unavailable.

Mapping a physical control to keyboard or mouse input replaces its gamepad assignment even when delivery is unavailable.

The companion attempts to release a key or mouse button when its last mapped source releases or disconnects, or when delivery resets after focus loss or game exit. A controller that stops reporting while connected can leave input held until reset. Forcibly terminating the companion can leave input held too. Pressing and releasing the affected key or button on a physical keyboard or mouse usually clears it.

`SendInput` inserts events into the Windows input stream. If focus or mouse routing changes after the final check, a press can reach a different window, including another elevated window when the game runs as administrator. A synthetic release can affect the same key or button held on a physical device. [Windows SendInput](https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-sendinput)

Delivery requires Windows power notifications. A sleep notification pauses delivery and starts releasing held inputs. On resume, the companion finishes pending releases, rechecks focus and the game connection, and requires fresh controller input. Release held controls before pressing them again. If the resume notification is missing after a reported sleep, restart the game. If neither notification arrives, focus and connection checks still apply.

### Keyboard targets

Use `to = { key = "space" }` to map a source to one physical key. This example maps the bottom face button to Space and a left touchpad click to F5.

```toml
[input]
remap = [
    { from = "face_bottom", to = { key = "space" } },
    { from = "touchpad_left", to = { key = "f5" } },
]
```

Letters, digits and punctuation use their physical positions on a US keyboard.

| Keys | Accepted names |
| --- | --- |
| Letters, digits and function keys | `a`–`z`, `0`–`9`, `f1`–`f12` |
| Punctuation | `minus`, `equals`, `left_bracket`, `right_bracket`, `semicolon`, `apostrophe`, `grave`, `backslash`, `comma`, `period`, `slash` |
| Editing and locks | `escape`, `backspace`, `tab`, `enter`, `space`, `caps_lock`, `num_lock`, `scroll_lock` |
| Modifiers | `left_ctrl`, `right_ctrl`, `left_shift`, `right_shift`, `left_alt`, `right_alt` |
| Navigation | `up`, `down`, `left`, `right`, `home`, `end`, `page_up`, `page_down`, `insert`, `delete` |
| Numeric keypad | `numpad_0`–`numpad_9`, `numpad_decimal`, `numpad_add`, `numpad_subtract`, `numpad_multiply`, `numpad_divide`, `numpad_enter` |

### Mouse button targets

Use `to = { mouse_button = "left" }` to send a mouse-button press and release from a controller control. Accepted names are `left`, `right`, `middle`, `x1` and `x2`.

```toml
[input]
remap = [
    { from = "right_shoulder", to = { mouse_button = "right" } },
    { from = "touchpad_left", to = { mouse_button = "left" } },
]
```

A new press requires the pointer over the foreground game's client area. A hold can continue outside that area while a game window captures the mouse. Losing the window or capture can end the hold. After an interrupted hold, release the mapped control before pressing it again. [Windows mouse capture](https://learn.microsoft.com/windows/win32/inputdev/about-mouse-input#mouse-capture)

### Mouse wheel targets

`{ from = "right_shoulder", to = { mouse_wheel = "down" } }` sends one downward wheel step per press. A trigger sends one step when it reaches its [press threshold](#trigger-thresholds), and a mapped gesture sends one at completion. Accepted directions are `up`, `down`, `left` and `right`. Wheel events require the pointer over the foreground game's client area.

### Touchpad cursor and gestures

Cursor movement and gestures require a supported DualSense over USB. Lift all fingers before resuming after a focus change or controller replacement. [USB device qualification](input-qualification.md#supervised-usb-qualification)

[Mechanical clicks](#touchpad-clicks) keep their own assignments. A gesture sends a brief press or wheel step. Games that poll input state can miss these brief presses.

#### Touchpad cursor

Enable one-finger relative mouse movement.

```toml
[input.touchpad_cursor]
enabled = true
```

One controller supplies the pointer at a time. If a second finger touches the surface, lift both fingers before starting another pointer stroke. Windows mouse speed settings apply.

#### Touchpad swipes

Map a direction to a [key](#keyboard-targets), [mouse button](#mouse-button-targets) or
[wheel step](#mouse-wheel-targets). Move one finger and lift to send the action once.
Each direction works independently. Only mapped directions send actions.
The [example profile](../examples/touchpad-gestures.toml) maps the eight directions to
number keys, with extra actions on L1 and R1.

| Horizontal component | Upward | Across | Downward |
| --- | --- | --- | --- |
| Left | `swipe_up_left` | `swipe_left` | `swipe_down_left` |
| None | `swipe_up` | | `swipe_down` |
| Right | `swipe_up_right` | `swipe_right` | `swipe_down_right` |

```toml
[input]
remap = [
    { from = "swipe_left", to = { key = "q" } },
    { from = "swipe_right", to = { key = "e" } },
    { from = "swipe_up", to = { mouse_button = "middle" } },
    { from = "swipe_up_right", to = { key = "f5" } },
]
```

InputNext compares the start and end positions. With all eight directions mapped,
each has a 45° sector. Swipes within 22.5° of an axis use the distance along that
axis. Diagonals use straight-line distance. For example, moving right by 900 counts
and up by 440 counts triggers a mapped `swipe_up_right`.

If the diagonal has no active assignment for the starting zone, modifiers, finger
count and stroke length, the original four-direction rule still applies. A movement
at least twice as large on one axis as on the other uses that axis. Other unassigned
diagonals stay silent.
With cursor control enabled, a stroke can both move the pointer and qualify as a swipe.

#### Zones and modifiers

Use a table in `from` to specialize a gesture. In this example, swiping up normally
sends F1. Starting on the left half sends F2 instead. Holding the left shoulder button
at the start selects F3 on either half. A long swipe from the right edge sends F4.

```toml
[input]
remap = [
    { from = "swipe_up", to = { key = "f1" } },
    { from = { gesture = "swipe_up", zone = "left" }, to = { key = "f2" } },
    { from = { gesture = "swipe_up", modifiers = ["left_shoulder"] }, to = { key = "f3" } },
    { from = { gesture = "swipe_left", zone = "edge_right", long = true }, to = { key = "f4" } },
    { from = { gesture = "tap", zone = [0.25, 0.0, 0.75, 0.25] }, to = { key = "f6" } },
]
```

The first touch fixes the zone and the held buttons until all fingers lift. Two fingers
that land together use their midpoint. If a second finger joins later, the first finger
sets the zone. Crossing a boundary or releasing a modifier keeps the original selection.

- `zone` accepts `left`, `right`, `top`, `bottom`, `top_left`, `top_right`, `bottom_left`,
  `bottom_right`, or `center` (the middle half of each dimension). The edge strips
  `edge_left`, `edge_right`, `edge_top` and `edge_bottom` cover the outer eighth.
- For a custom rectangle use `[left, top, right, bottom]` from 0 to 1, measured from
  the top left. Left and top boundaries are included. Right and bottom are excluded.
  On a 1920 by 1080 surface the last valid point is (1919, 1079). The right half
  starts at x = 960 and includes the last column.
- `modifiers` lists distinct physical gamepad buttons in the selected layout. Triggers
  and touchpad clicks are excluded. The buttons keep their normal assignments, including
  any remaps. Extra held buttons are allowed. The gesture uses the physical buttons
  held at the start. A later release does not change the chosen rule.
- `long = true` requires the long distance. A shorter swipe can still use an ordinary rule.

Only one rule runs. More required buttons take priority, followed by a qualifying long
swipe, then a more specific zone. Equal choices with different buttons follow profile
order. A rule with `to = "disabled"` can mask a more general assignment. Duplicate
selectors and overlapping zones of equal priority where neither contains the other
invalidate the input section. The short name and its equivalent table count as one selector.
For instance, `two_finger_tap` is equivalent to `{ gesture = "tap", fingers = 2 }`.
The runtime shares 64 system assignments across buttons and gestures. The [profile limits](#validation-and-errors) also apply. With a structured
`from` and one key per rule, a minimal profile fits 42 rules. Eight directions and a tap
in each of four quadrants use 36. Install matching runtime and delivery binaries.
Existing bindings retain their wire identifiers. Older delivery versions reject
a session that advertises an unsupported indexed gesture.

#### Swipe settings

All fields are optional. These values illustrate an exclusive gesture area with a
half-second time limit. Without `maximum_duration_ms`, strokes have no time limit.

```toml
[input]
remap = [
    { from = { gesture = "swipe_down_right", modifiers = ["left_shoulder"] }, to = { key = "f5" } },
]

[input.touchpad_cursor]
enabled = true

[input.touchpad_swipes]
minimum_distance = 80
long_distance = 400
maximum_duration_ms = 500
exclusive = true
```

Distances use raw touchpad counts. `minimum_distance` defaults to 80 (40–4096).
`long_distance` defaults to 400 (41–8192) and must exceed the minimum. The optional
time limit accepts 1–10000 milliseconds. Use integers for all three settings.
The minimum and time limit also apply to motion gestures below.

`exclusive` defaults to `false`. When enabled, any active one-finger motion assignment
at the starting position reserves the entire stroke, even if it finishes too short or
in an unmapped direction. In this example the cursor works normally until you hold the
left shoulder button and start a new stroke.

#### Other motion gestures

```toml
[input]
remap = [
    { from = { gesture = "swipe_up", then = "swipe_right" }, to = { key = "f1" } },
    { from = "circle_cw", to = { key = "f2" } },
    { from = { gesture = "swipe_down", fingers = 2 }, to = { key = "f3" } },
    { from = "pinch_out", to = { mouse_wheel = "up" } },
    { from = "rotate_ccw", to = { key = "f4" } },
]
```

- For a right angle, use two perpendicular horizontal or vertical directions joined by
  `then`. Draw both legs with one finger without lifting. Each leg must meet the minimum.
  Omit `long`. An active corner mapping takes priority over the diagonal between
  its endpoints. Disabling the corner in a zone leaves an independently mapped
  diagonal available there, even when circles are enabled.
- Trace one circle with one finger for `circle_cw` (clockwise) or `circle_ccw`
  (counterclockwise). Lift near the starting point. A slightly oval shape and
  continuing along the curve past the start are fine. The recognizer checks for a
  return near the start during the first turn and rejects repeated loops, sharp
  corners and long straight sides.
- Add `fingers = 2` to a swipe to move both fingers together. Move them apart for
  `pinch_out` or together for `pinch_in`. The fingers may meet. Avoid crossing
  them or closing and reopening the grip in the same stroke. Lift both fingers
  between pinches. Turn both around their midpoint for
  `rotate_cw` or `rotate_ccw`. Pinch and rotation use two fingers automatically.
  For a clockwise turn, start with one finger on each side of the center and
  move the left finger up and the right finger down along opposite arcs. Keep
  the midpoint roughly in place. Lift both fingers before starting another gesture.

Spacing can vary by the larger of 18% of the initial spacing and one quarter of
`minimum_distance`. With more observations, a clear turn can also accommodate a
gradual change of grip of up to 55% of the initial spacing. The extra allowance
depends on the angle and requires the turn to dominate the change in spacing.
A separate pinch, a large squeeze followed by a return to the original spacing,
or repeated changes of grip can disqualify the turn.

With enough intermediate readings, the recognizer can follow the direction past
180° and through a full turn. Aim for about 30° to one full turn. The recognizer
rejects a net turn above 450° and observed steps of 135° or more. Two positions
alone cannot distinguish a 270° turn from a 90° turn in the opposite direction.
Only motions assigned at the starting point compete for the action.

For a short turn (about 45° to 120°), one finger may briefly slip off the
touchpad and return near the same edge with a new contact ID. InputNext can
recover one such interruption if the other finger keeps tracing the turn and
both fingers are visible again within 200 ms of the last paired reading.
There must be enough rotation visible with both fingers on the pad. A click,
a second interruption or an ambiguous return cancels recovery. Only an
assigned rotation can fire after recovery, once both fingers lift. For the
most consistent results, start with enough room to keep both fingers on the pad.

Two-finger motion rules reserve the pair instead of scrolling wherever their zone
and modifiers match. Use a modifier or a separate area to keep scrolling elsewhere.
For a two-finger swipe, keep the fingers moving together until the first lift.
If the fingers trade places during a turn, returning to their starting order
does not turn the motion into a swipe. Lift both fingers to send a single action
and start over. A second finger cancels any one-finger gesture.

#### Touchpad taps, scrolling and dragging

- **Tap.** Map `tap` or `two_finger_tap` to a key, mouse button or wheel step. Touch briefly and lift. Bring both fingers down together for a two-finger tap.
- **Long press.** Map `long_press` to send one action on lift after at least 500 ms.
  Keep the finger within 32 counts of its starting position throughout.
- **Double tap.** Map `double_tap` to tap twice with one finger. Start the second tap
  within 80 counts of the first, with both lifts at most 200 ms apart. Only a matching
  double-tap assignment delays the first tap. An idle timer allows an extra 12 ms
  for queued readings without extending the 200 ms interval between lifts.
  A single tap keeps its original timestamp. Physical button changes take effect
  while it waits. Delivery drops the tap if it reaches 250 ms of age.
  Choose either `double_tap` or `tap_drag` in a profile.
- **Scroll.** Set `enabled = true` under `[input.touchpad_scroll]`. With the pointer over the foreground game's client area, move two fingers together vertically or horizontally. Lift both fingers to start a new gesture.
- **Tap-to-drag.** Set `tap_drag = true` under `[input.touchpad_cursor]` with cursor control enabled and `tap` mapped to the left mouse button. Tap once to send a left click, quickly touch down near the same spot, then move your finger to drag. Drag holds the left mouse button. Lift to release.

Drag starts from the ordinary `tap` mapping. A zone-specific tap or an exclusive
one-finger motion assignment takes priority over dragging in that area.
Cursor control and scrolling work independently of tap bindings.
If a contact cancels a drag and qualifies as a swipe, the drag ends before the swipe
assignment runs.

```toml
[input]
remap = [
    { from = "tap", to = { mouse_button = "left" } },
    { from = "two_finger_tap", to = { mouse_button = "right" } },
]

[input.touchpad_cursor]
enabled = true
tap_drag = true

[input.touchpad_scroll]
enabled = true
```

## DirectInput configuration

```toml
[directinput]
digital_triggers = true
trigger_threshold = 0.5
```

- `digital_triggers` is a boolean that defaults to `false`. Set it to `true` to
  expose LT and RT as buttons.
- `trigger_threshold` sets the travel required to press either button. It accepts
  a fraction of full travel in `(0, 1]` and defaults to `0.5`.

See [DirectInput objects and formats](directinput.md#objects-and-formats) for
button IDs and threshold rounding.

## Trigger effects

The [example profile](../examples/inputnext.toml) enables the two trigger effects below. Effects apply to the physical triggers of all [assigned XInput controllers](xinput.md#positions-and-state) with a [supported output backend](gameinput-output.md#backend-selection). Higher-priority effects take precedence until cleared or expired. InputNext reapplies the profile after foreground restoration or controller reassignment.

```toml
[effects.left_trigger]
mode = "feedback"
start = 0.20
strength = 0.60

[effects.right_trigger]
mode = "weapon"
start = 0.25
end = 0.75
strength = 0.80
```

Only `effects.left_trigger` and `effects.right_trigger` configure trigger policies. Omitted or empty trigger sections contribute no effect. A nonempty section requires `mode`.

| Mode | Required fields besides `mode` | Optional fields | Effect |
| --- | --- | --- | --- |
| `off` | None | None | Neutral trigger |
| `feedback` | None | `start`, `strength` | Resistance from a selected position |
| `weapon` | `start`, `end` | `strength` | Resistance between two supported detents |
| `vibration` | `frequency` | `start`, `strength` | Vibration from a selected position |
| `curve` | `strengths` | None | Resistance levels for ten zones |
| `slope` | `start`, `end`, `start_strength`, `end_strength` | None | Interpolated resistance levels |
| `vibration_curve` | `amplitudes`, `frequency` | None | Vibration amplitudes for ten zones |

Positions and scalar strengths must be finite numbers in `[0, 1]`. Optional `start` defaults to `0`; optional `strength` defaults to `0.5`. `frequency` must be a whole number from 1 through 255, expressed as an integer or float such as `120.0`. It is a controller parameter, not a calibrated frequency in Hz. `strengths` and `amplitudes` require exactly ten integers from 0 through 8.

Uniform effects round positions to the nearest of ten hardware positions (`round(position * 9)`) and strengths to levels 0–8. Weapon start must quantize to zone 2–7; end must quantize to a later zone through 8. Its strength must quantize to a nonzero level. Both weapon and slope require `start < end`.

For slope, boundaries use ten travel intervals: `min(floor(position * 10), 9)`. Endpoint strengths are quantized before linear interpolation. Zones before start are zero; zones after end retain the end strength. If both boundaries fall in one zone, that zone receives the start strength and later zones receive the end strength.

For example, this slope produces `[0, 0, 1, 2, 3, 5, 6, 7, 8, 8]`:

```toml
[effects.left_trigger]
mode = "slope"
start = 0.2
end = 0.8
start_strength = 0.1
end_strength = 1.0
```

An all-zero curve or slope becomes `off`. Feedback and vibration with a strength that rounds to zero also become `off`.

## Validation and errors

Profiles use UTF-8 TOML 1.0. Limits are 64 KiB per file, 32 nesting levels and
128 tables, including the root and implicit tables. InputNext uses all profile
defaults when a file exceeds a limit or contains invalid TOML, such as duplicate
keys or tables.

The loader denies shared write access while reading. An open writer makes loading fail; finish saving before starting the game.

An invalid `input` or `directinput` section uses its defaults. An invalid trigger
policy disables that trigger's effect. Other valid settings still apply.

InputNext ignores unknown top-level sections and reports configuration errors through
Windows debugger output.

Build the optional validator from an x64 Visual Studio Developer PowerShell. It uses the runtime's configuration parser.

```powershell
cmake --preset windows-x64 -DINPUTNEXT_BUILD_PROFILE_VALIDATOR=ON
cmake --build --preset windows-x64 --parallel 16 --target inputnext_profile_validator
./build/windows-x64/tools/profile_validator/inputnext_profile_validator.exe ./examples/inputnext.toml
```

The validator returns `0` for a valid profile, `1` for a file or configuration error, and `2` for invalid command-line usage. `input_remap=identity` means ordinary buttons and triggers keep their default assignments. `touchpad_routes=enabled` reports mechanical click assignments. Device support is checked at connection time.

Shutdown closes profile contexts before output backends; [output cleanup](gameinput-output.md#ownership) describes the native completion and neutralization limits.
