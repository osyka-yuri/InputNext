#![allow(
    unsafe_code,
    reason = "This module contains the localized Win32 mouse admission snapshot."
)]

use std::mem::size_of;

use windows_sys::Win32::{
    Foundation::{HWND, POINT, RECT},
    Graphics::Gdi::ScreenToClient,
    UI::WindowsAndMessaging::{
        GA_ROOTOWNER, GUITHREADINFO, GetAncestor, GetClientRect, GetCursorPos, GetGUIThreadInfo,
        GetWindowThreadProcessId, WindowFromPoint,
    },
};

use super::focus::current_target_window;

// A held button gets an idle check even when the controller stops publishing.
pub(super) const HELD_CHECK_INTERVAL_MS: u64 = 50;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) enum MouseCheck {
    /// Foreground, desktop, hit-test, and capture observations admit the operation.
    Allowed,
    /// The game remains eligible. The client-area or capture check denies the operation.
    DeniedLocally,
    /// The foreground window or input desktop could not be confirmed for the game session.
    DeniedSession,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) enum MouseCheckKind {
    NewDown,
    Held,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum CaptureObservation {
    None,
    GameWindowGroup,
    ForeignOrUnknown,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum ThreadCaptureObservation {
    Unavailable,
    None,
    Window(HWND),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct PointerObservation {
    hits_game_client: bool,
    hit_thread: Option<u32>,
}

pub(super) fn check_mouse_admission(
    parent_pid: u32,
    desktop: &[u16],
    kind: MouseCheckKind,
) -> MouseCheck {
    let Ok(Some(foreground)) = current_target_window(parent_pid, desktop) else {
        return MouseCheck::DeniedSession;
    };
    let foreground = foreground as HWND;
    let pointer = pointer_observation(foreground, parent_pid);
    let capture = capture_observation(foreground, pointer.hit_thread, parent_pid);

    // Confirm the same foreground window and input desktop after inspecting the pointer and capture.
    if !matches!(
        current_target_window(parent_pid, desktop),
        Ok(Some(window)) if window == foreground as isize
    ) {
        return MouseCheck::DeniedSession;
    }

    decide_local(pointer.hits_game_client, capture, kind)
}

fn pointer_observation(foreground: HWND, parent_pid: u32) -> PointerObservation {
    let mut screen = POINT::default();
    // SAFETY: GetCursorPos writes one initialized POINT.
    if unsafe { GetCursorPos(&raw mut screen) } == 0 {
        return PointerObservation {
            hits_game_client: false,
            hit_thread: None,
        };
    }
    // SAFETY: WindowFromPoint only inspects the current desktop hit-test result.
    let hit = unsafe { WindowFromPoint(screen) };
    if hit.is_null() {
        return PointerObservation {
            hits_game_client: false,
            hit_thread: None,
        };
    }
    let mut hit_pid = 0_u32;
    // SAFETY: the output is initialized and hit is the borrowed result of WindowFromPoint.
    let hit_thread = unsafe { GetWindowThreadProcessId(hit, &raw mut hit_pid) };
    let hit_thread = (hit_thread != 0).then_some(hit_thread);
    if hit_pid != parent_pid || !same_window_group(foreground, hit) {
        return PointerObservation {
            hits_game_client: false,
            hit_thread,
        };
    }

    let mut client = screen;
    let mut bounds = RECT::default();
    // SAFETY: both Win32 calls write the initialized local point and rectangle.
    if unsafe { ScreenToClient(hit, &raw mut client) } == 0
        || unsafe { GetClientRect(hit, &raw mut bounds) } == 0
    {
        return PointerObservation {
            hits_game_client: false,
            hit_thread,
        };
    }
    PointerObservation {
        hits_game_client: client.x >= bounds.left
            && client.x < bounds.right
            && client.y >= bounds.top
            && client.y < bounds.bottom,
        hit_thread,
    }
}

fn capture_observation(
    foreground: HWND,
    hit_thread: Option<u32>,
    parent_pid: u32,
) -> CaptureObservation {
    let mut foreground_pid = 0_u32;
    // SAFETY: foreground is a borrowed HWND from the current-target snapshot.
    let foreground_thread =
        unsafe { GetWindowThreadProcessId(foreground, &raw mut foreground_pid) };
    if foreground_thread == 0 || foreground_pid != parent_pid {
        return CaptureObservation::ForeignOrUnknown;
    }

    let mut observed_capture = CaptureObservation::None;
    let mut previous_thread = 0;
    for thread in [foreground_thread, hit_thread.unwrap_or_default()] {
        if thread == 0 || thread == previous_thread {
            continue;
        }
        previous_thread = thread;
        let capture = match thread_capture_window(thread) {
            ThreadCaptureObservation::Unavailable => {
                return CaptureObservation::ForeignOrUnknown;
            }
            ThreadCaptureObservation::None => continue,
            ThreadCaptureObservation::Window(window) => window,
        };
        if window_belongs_to(capture, parent_pid) && same_window_group(foreground, capture) {
            observed_capture = CaptureObservation::GameWindowGroup;
        } else {
            return CaptureObservation::ForeignOrUnknown;
        }
    }
    observed_capture
}

fn thread_capture_window(thread: u32) -> ThreadCaptureObservation {
    let mut info = GUITHREADINFO {
        cbSize: u32::try_from(size_of::<GUITHREADINFO>()).unwrap_or(u32::MAX),
        ..GUITHREADINFO::default()
    };
    // SAFETY: the structure has the required size and is writable for this query.
    if unsafe { GetGUIThreadInfo(thread, &raw mut info) } == 0 {
        return ThreadCaptureObservation::Unavailable;
    }
    if info.hwndCapture.is_null() {
        ThreadCaptureObservation::None
    } else {
        ThreadCaptureObservation::Window(info.hwndCapture)
    }
}

fn window_belongs_to(window: HWND, parent_pid: u32) -> bool {
    let mut pid = 0_u32;
    // SAFETY: the output is initialized and the borrowed window comes from a Win32 snapshot.
    unsafe { GetWindowThreadProcessId(window, &raw mut pid) != 0 && pid == parent_pid }
}

fn same_window_group(foreground: HWND, candidate: HWND) -> bool {
    // GA_ROOTOWNER includes child and owned windows associated with the active game window.
    // SAFETY: both HWND values are borrowed from current Win32 observations.
    let foreground_root = unsafe { GetAncestor(foreground, GA_ROOTOWNER) };
    let candidate_root = unsafe { GetAncestor(candidate, GA_ROOTOWNER) };
    !foreground_root.is_null() && foreground_root == candidate_root
}

fn decide_local(
    hits_game_client: bool,
    capture: CaptureObservation,
    kind: MouseCheckKind,
) -> MouseCheck {
    if capture == CaptureObservation::ForeignOrUnknown {
        return MouseCheck::DeniedLocally;
    }
    if hits_game_client
        || (kind == MouseCheckKind::Held && capture == CaptureObservation::GameWindowGroup)
    {
        MouseCheck::Allowed
    } else {
        MouseCheck::DeniedLocally
    }
}

#[cfg(test)]
mod tests {
    use super::{
        CaptureObservation, MouseCheck, MouseCheckKind, check_mouse_admission, decide_local,
    };

    #[test]
    fn game_capture_continues_a_hold_but_never_admits_a_new_down_outside_client() {
        let capture = CaptureObservation::GameWindowGroup;
        assert_eq!(
            decide_local(false, capture, MouseCheckKind::NewDown),
            MouseCheck::DeniedLocally
        );
        assert_eq!(
            decide_local(false, capture, MouseCheckKind::Held),
            MouseCheck::Allowed
        );
    }

    #[test]
    fn a_foreign_hit_with_no_capture_is_denied() {
        let capture = CaptureObservation::None;
        assert_eq!(
            decide_local(false, capture, MouseCheckKind::NewDown),
            MouseCheck::DeniedLocally
        );
        assert_eq!(
            decide_local(false, capture, MouseCheckKind::Held),
            MouseCheck::DeniedLocally
        );
    }

    #[test]
    fn a_client_hit_with_foreign_or_unverified_capture_is_denied() {
        let capture = CaptureObservation::ForeignOrUnknown;
        assert_eq!(
            decide_local(true, capture, MouseCheckKind::NewDown),
            MouseCheck::DeniedLocally
        );
        assert_eq!(
            decide_local(true, capture, MouseCheckKind::Held),
            MouseCheck::DeniedLocally
        );
    }

    #[test]
    fn a_verified_client_hit_with_no_capture_is_admitted() {
        let capture = CaptureObservation::None;
        assert_eq!(
            decide_local(true, capture, MouseCheckKind::NewDown),
            MouseCheck::Allowed
        );
        assert_eq!(
            decide_local(true, capture, MouseCheckKind::Held),
            MouseCheck::Allowed
        );
    }

    #[test]
    fn no_foreground_for_the_target_process_is_a_session_denial() {
        // PID zero cannot own a foreground window on the test runner's desktop.
        assert_eq!(
            check_mouse_admission(0, &[], MouseCheckKind::NewDown),
            MouseCheck::DeniedSession
        );
        assert_eq!(
            check_mouse_admission(0, &[], MouseCheckKind::Held),
            MouseCheck::DeniedSession
        );
    }
}
