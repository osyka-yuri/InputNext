# GameInput DualSense input qualification

`inputnext_input_qualification` captures passive GameInput readings for manual review. It leaves the controller mode and output untouched. The diagnostic does not grant production support.

## Build and capture

Build the probe from an x64 Visual Studio Developer PowerShell. The build deploys the pinned GameInput runtime beside the executable.

```powershell
cmake --preset windows-x64-analyze
cmake --build --preset windows-x64-analyze --parallel 16 --target inputnext_input_qualification

$report = Join-Path (Get-Location) 'dualsense-usb-qualification.json'
./build/windows-x64-analyze/tools/input_qualification/inputnext_input_qualification.exe `
  --seconds 20 --output $report
```

Connect one DualSense or DualSense Edge before starting the probe. It selects the first matching Sony device with VID `054C` and PID `0CE6` or `0DF2`. The report lists supported IDs in `target_filter.pids` and the selected ID in `device.pid`. Capture duration ranges from 1 to 60 seconds. The output path must be absolute, and its parent directory must exist. Confirm USB using Windows device properties for the recorded PnP interface.

The probe waits up to five seconds for a matching device and its first reading. The first reading starts the requested interval. Wait for `Capture started` before moving the controller. Check the JSON report after a failed run before repeating it.

After capture starts, swipe without clicking, click and release each half, and move a finger across the midpoint during a held click. Test Create and the mechanical click separately, then overlap their presses and releases. To measure bootstrap, pass `--bootstrap-click-index N` with the observed click button index and hold a click for at least one second. Use `--dualsense-usb-raw` to include USB report coordinates for comparison.

| Option | What it records |
| --- | --- |
| Default capture | Gamepad state, controller buttons and touch surfaces from each reading. The report marks fields that exceed its limits. |
| `--dualsense-usb-raw` | Coordinates from the same reading's 64-byte input report with ID `0x01`. The decoder checks the 15-button layout and requires agreement between the raw click bit and button 13. |
| `--bootstrap-click-index N` | Starts the native history cursor about every 100 ms while the selected button is held and the resolver has a usable baseline. `N` is a zero-based index below the advertised count, up to 63. The cursor uses native coordinates when the device reports one usable touchpad. The report records attempt timing, transition counts and fallback reasons. |
| `--gyro` | Selects a DualSense or DualSense Edge with a verified USB PnP interface, polls its sensor readings, and captures runtime-style reading callbacks. |

Use a 33-second capture to check the callback stream during a sustained L2 hold.

```powershell
$report = Join-Path (Get-Location) 'dualsense-usb-gyro-callbacks.json'
./build/windows-x64-analyze/tools/input_qualification/inputnext_input_qualification.exe `
  --seconds 33 --output $report --gyro
```

Start with L2 released. Hold it while you rotate the controller left and right, tilt it forward and back, and roll it side to side. Release it before the capture ends so the beginning and end of the hold are recorded.

The `gyroscope` section reports the separately polled sensor samples and axis ranges. The `callback_capture.gyro_runtime_callbacks` section shows which input kinds were registered and observed, the results of `GetGamepadState` and `GetSensorsState`, gaps between samples, and L2 transitions. The `sensor_only_samples` field counts callbacks whose gamepad state the runtime skips. Per-record angular velocity is reported in radians per second, with `null` for missing or nonfinite values.

A plain `--gyro` run uses the callback filter for the [gyro aiming example](profiles.md#gyroscope-aiming). It keeps the default mechanical click mappings on a qualified touchpad. On a USB DualSense with both features available, the filter is `0x640044`. Without a qualified touchpad, the gyro filter is `0x240040`. The probe uses the example settings regardless of any installed game profile.

Use `--dualsense-usb-raw` or `--bootstrap-click-index` alongside `--gyro` to collect detailed touch data as well. These modes explicitly request touch and controller-button events for diagnosis. Test mouse movement separately in the actual game.

## Reading the report

Reports use schema `inputnext.gameinput-qualification.v2`. Compared with v1, `target_filter.pid` is now the `target_filter.pids` array because the probe accepts both DualSense product IDs `0ce6` and `0df2`. Consumers that previously read one PID should check membership in this array. The selected controller, when present, remains in `device.pid`.

`capture_seconds` is the requested duration. In `capture_timing`, `startup_status` is `started`, `initialization_failed`, `registration_failed`, `device_not_observed` or `no_reading`. The probe measures `startup_wait_us` and `callback_span_us` on the local monotonic clock. The span runs from the first accepted callback to the last, so it can be shorter than the requested duration. A single reading has a span of zero. Per-record timestamps still come from GameInput.

The JSON records the SDK and runtime versions, architecture, device descriptor, PnP path, capture limits and overlap checks. The callback and forward native streams each retain up to 16,384 readings. This covers 60 seconds at 250 Hz. Check `truncated` and `dropped` at higher rates. For a DualSense Edge reporting at 1,000 Hz, use a 14-second capture to stay within the record limit.

After the first callback, the probe obtains an independent current reading and searches back up to 256 transitions for that callback's canonical identity. If the search fails, `first_callback_not_found_in_history` marks the comparison as incomplete. The forward walk follows consecutive readings from this point and never restarts after a gap. Without a callback it stays `not_started`. A separate backward walk samples up to 256 transitions after capture. Use forward coverage to assess continuity.

Capture integrity requires all required fields, nonempty callback and forward streams, zero callback drops, and a complete forward walk within the limit. Both streams must have valid identities and nondecreasing timestamps. The probe compares retained readings by canonical `IUnknown` identity and requires at least one matching pair with consistent payloads across all pairs. Identity values are local to the capture. The walk describes the sequence GameInput supplied.

### Exit codes

| Exit code | Meaning |
| --- | --- |
| `0` | The requested capture interval completed with at least one callback reading. This does not mean the qualification checks passed. |
| `2` | The command line is invalid. |
| `3` | GameInput initialization, callback registration, or callback unregistration failed. |
| `4` | An exception occurred, including failure to create or write the report. |
| `5` | No matching device was observed before the startup timeout. |
| `6` | A matching device was observed, but no callback reading arrived before the startup timeout. |

The probe still writes a report after GameInput initialization fails, a startup timeout, or a callback error. Check `registration_errors` and `unregistration_errors` separately. Either error takes precedence over a timeout or partial capture. Unregistration errors preserve the original `startup_status`. A report write failure always returns `4`.

### Qualification

The `qualification` field summarizes observations for manual review.

| Status | Meaning |
| --- | --- |
| `inconclusive_*` | The device, descriptor, capture coverage or matched interaction evidence was insufficient. |
| `touch_metadata_not_exposed_no_unlabeled_change_observed_manual_review_required` | The device returned all button labels but exposed neither a touch surface nor a semantic click label. The capture showed no unlabeled button transition. |
| `unlabeled_button_change_observed_manual_review_required` | An unlabeled button changed. Correlate its index and timing with the physical clicks. |
| `observations_captured_manual_review_required_no_auto_qualification` | A typed touch interaction matched by identity and payload. Check the recorded gestures. |
| `raw_usb_touch_unavailable_unverified_button_layout_or_report_descriptor` | The observed layout or report descriptor did not match the raw decoder. |
| `raw_usb_touch_capture_incomplete_or_incoherent_manual_review_required` | Required capture data or raw reports were missing, incomplete or inconsistent. |
| `raw_usb_touch_observations_captured_manual_review_required_no_auto_qualification` | Both streams supplied consistent raw reports. An idle capture can return this result. Check each requested gesture before using it as qualification evidence. |

## Supervised USB qualification

Composite input history and touchpad mapping require a DualSense (`054C:0CE6`) or DualSense Edge (`054C:0DF2`) over verified native USB, `Gamepad`, `ControllerButton`, and `Touch` capabilities, the expected 15-button layout, and one 1920 × 1080 touch surface supporting up to two contacts.

InputNext checks these capabilities and descriptors at runtime. Use the supervised capture to investigate changes in device descriptors or touch behavior.

### Native touch observations

Supervised x64 and x86 captures matched callback and forward history readings by identity and payload, with no callback drops. Left and right clicks carried native touch coordinates in the same reading as button 13. Swipes without a click produced touch contacts alone.

Button 13 was observed both with the `GameInputLabelTouchpadButton` label and without a label. InputNext accepts either when the rest of the layout matches.

### Earlier raw USB measurements

The same standard DualSense was tested on x64 and x86 with app-local GameInput `4.0.306.0`. It exposed 15 controller buttons and zero typed touch surfaces. The unlabeled button at index 13 tracked the mechanical click. The 64-byte report with ID `0x01` supplied two contact slots on a 1920 × 1080 surface through `GetRawReport()`. [DualSense driver layout](https://github.com/torvalds/linux/blob/master/drivers/hid/hid-playstation.c)

| Capture | Architecture | Matching callback/native readings | Successful native starts | Attempts reaching 256 transitions | Total attempt time, p50 / p95 / max |
| --- | --- | ---: | ---: | ---: | ---: |
| Mechanical click | x64 | 3,486 | 11/47 | 36 | 353 / 630 / 746 µs |
| Mechanical click | x86 | 3,524 | 11/49 | 38 | 541 / 1,214 / 1,279 µs |
| Raw coordinates | x64 | 4,727 | 12/35 | 23 | 705 / 1,257 / 1,514 µs |
| Raw coordinates | x86 | 4,727 | 12/35 | 23 | 939 / 1,903 / 2,310 µs |

Every callback reading matched a forward native reading with the same payload. The raw capture matched decoded contacts and resolved sides at left and right click onsets. Swiping across the midpoint without clicking produced no mapped press.
