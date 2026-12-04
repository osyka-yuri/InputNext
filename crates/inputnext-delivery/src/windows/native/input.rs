//! Win32 input construction and delivery for operations admitted by the worker.

use std::io;
use std::mem::size_of;

use inputnext_delivery::{Direction, KeyCode, MouseButton, Operation, Target, WheelAxis};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    INPUT, INPUT_0, INPUT_KEYBOARD, INPUT_MOUSE, KEYBDINPUT, KEYEVENTF_EXTENDEDKEY,
    KEYEVENTF_KEYUP, KEYEVENTF_SCANCODE, MOUSEEVENTF_HWHEEL, MOUSEEVENTF_LEFTDOWN,
    MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_MOVE,
    MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_WHEEL, MOUSEEVENTF_XDOWN,
    MOUSEEVENTF_XUP, MOUSEINPUT, SendInput,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{XBUTTON1, XBUTTON2};

use super::last_error;

pub(in crate::windows) fn send_input(operation: Operation) -> io::Result<()> {
    match operation.target {
        Target::Key(key) => send_key_input(key, operation.direction),
        Target::Mouse(button) => send_mouse_input(button, operation.direction),
    }
}

fn send_key_input(key: KeyCode, direction: Direction) -> io::Result<()> {
    let (scan, extended) = split_scan_code(key);
    let mut flags = KEYEVENTF_SCANCODE;
    if extended {
        flags |= KEYEVENTF_EXTENDEDKEY;
    }
    if direction == Direction::Up {
        flags |= KEYEVENTF_KEYUP;
    }
    let input = INPUT {
        r#type: INPUT_KEYBOARD,
        Anonymous: INPUT_0 {
            ki: KEYBDINPUT {
                wVk: 0,
                wScan: scan,
                dwFlags: flags,
                time: 0,
                dwExtraInfo: 0,
            },
        },
    };
    send_one(&input)
}

fn send_mouse_input(button: MouseButton, direction: Direction) -> io::Result<()> {
    let (flags, data) = mouse_input_fields(button, direction);
    send_one(&mouse_input(0, 0, data, flags))
}

pub(in crate::windows) fn send_mouse_move(dx: i32, dy: i32) -> io::Result<()> {
    if dx == 0 && dy == 0 {
        return Ok(());
    }
    send_one(&mouse_move_input(dx, dy))
}

pub(in crate::windows) fn send_mouse_wheel(steps: i16, axis: WheelAxis) -> io::Result<()> {
    send_one(&mouse_wheel_input(steps, axis))
}

fn send_one(input: &INPUT) -> io::Result<()> {
    let size =
        i32::try_from(size_of::<INPUT>()).map_err(|_| io::Error::other("invalid INPUT size"))?;
    // SAFETY: input points to one initialized INPUT and size is its ABI size.
    if unsafe { SendInput(1, input, size) } == 1 {
        Ok(())
    } else {
        Err(last_error())
    }
}

fn mouse_wheel_input(steps: i16, axis: WheelAxis) -> INPUT {
    let delta = i32::from(steps) * 120;
    let flags = match axis {
        WheelAxis::Vertical => MOUSEEVENTF_WHEEL,
        WheelAxis::Horizontal => MOUSEEVENTF_HWHEEL,
    };
    mouse_input(0, 0, delta.cast_unsigned(), flags)
}

fn mouse_move_input(dx: i32, dy: i32) -> INPUT {
    mouse_input(dx, dy, 0, MOUSEEVENTF_MOVE)
}

fn mouse_input(dx: i32, dy: i32, data: u32, flags: u32) -> INPUT {
    INPUT {
        r#type: INPUT_MOUSE,
        Anonymous: INPUT_0 {
            mi: MOUSEINPUT {
                dx,
                dy,
                mouseData: data,
                dwFlags: flags,
                time: 0,
                dwExtraInfo: 0,
            },
        },
    }
}

fn mouse_input_fields(button: MouseButton, direction: Direction) -> (u32, u32) {
    let down = direction == Direction::Down;
    match (button.id(), down) {
        (1, true) => (MOUSEEVENTF_LEFTDOWN, 0),
        (1, false) => (MOUSEEVENTF_LEFTUP, 0),
        (2, true) => (MOUSEEVENTF_RIGHTDOWN, 0),
        (2, false) => (MOUSEEVENTF_RIGHTUP, 0),
        (3, true) => (MOUSEEVENTF_MIDDLEDOWN, 0),
        (3, false) => (MOUSEEVENTF_MIDDLEUP, 0),
        (4, true) => (MOUSEEVENTF_XDOWN, u32::from(XBUTTON1)),
        (4, false) => (MOUSEEVENTF_XUP, u32::from(XBUTTON1)),
        (5, true) => (MOUSEEVENTF_XDOWN, u32::from(XBUTTON2)),
        (5, false) => (MOUSEEVENTF_XUP, u32::from(XBUTTON2)),
        // MouseButton has a private representation and the checked constructor admits 1..=5.
        _ => (0, 0),
    }
}

fn split_scan_code(key: KeyCode) -> (u16, bool) {
    let value = key.id();
    if value & 0xff00 == 0xe000 {
        (value & 0x00ff, true)
    } else {
        (value, false)
    }
}

#[cfg(test)]
mod mouse_tests {
    use inputnext_delivery::{Direction, MouseButton, WheelAxis};
    use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
        MOUSEEVENTF_HWHEEL, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MIDDLEDOWN,
        MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_MOVE, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP,
        MOUSEEVENTF_WHEEL, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP,
    };
    use windows_sys::Win32::UI::WindowsAndMessaging::{XBUTTON1, XBUTTON2};

    use super::{mouse_input_fields, mouse_move_input, mouse_wheel_input};

    #[test]
    fn native_mouse_flags_match_all_five_stable_button_ids() {
        let expected = [
            (1, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0),
            (2, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0),
            (3, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0),
            (4, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, u32::from(XBUTTON1)),
            (5, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, u32::from(XBUTTON2)),
        ];
        for (id, down, up, data) in expected {
            let Some(button) = MouseButton::from_id(id) else {
                panic!("valid button id");
            };
            assert_eq!(mouse_input_fields(button, Direction::Down), (down, data));
            assert_eq!(mouse_input_fields(button, Direction::Up), (up, data));
        }
    }

    #[test]
    fn native_mouse_move_uses_relative_move_flag() {
        // Keep the event construction in one function; flag and delta values are checked at the
        // platform boundary by `mouse_move_input`, separate from the live SendInput call.
        let input = mouse_move_input(7, -4);
        // SAFETY: mouse_move_input constructs the INPUT union with its mouse variant active.
        let move_input = unsafe { input.Anonymous.mi };
        assert_eq!(move_input.dwFlags, MOUSEEVENTF_MOVE);
        assert_eq!(move_input.dx, 7);
        assert_eq!(move_input.dy, -4);
        assert_eq!(move_input.mouseData, 0);
    }

    #[test]
    fn wheel_steps_use_signed_detents_and_axis_specific_flags() {
        for (steps, axis, flags, delta) in [
            (2, WheelAxis::Vertical, MOUSEEVENTF_WHEEL, 240_u32),
            (
                -3,
                WheelAxis::Vertical,
                MOUSEEVENTF_WHEEL,
                (-360_i32).cast_unsigned(),
            ),
            (1, WheelAxis::Horizontal, MOUSEEVENTF_HWHEEL, 120_u32),
            (
                -1,
                WheelAxis::Horizontal,
                MOUSEEVENTF_HWHEEL,
                (-120_i32).cast_unsigned(),
            ),
        ] {
            let input = mouse_wheel_input(steps, axis);
            // SAFETY: mouse_wheel_input constructs the INPUT union with its mouse variant active.
            let wheel = unsafe { input.Anonymous.mi };
            assert_eq!(wheel.dwFlags, flags);
            assert_eq!(wheel.mouseData, delta);
            assert_eq!(wheel.dx, 0);
            assert_eq!(wheel.dy, 0);
        }
    }
}
