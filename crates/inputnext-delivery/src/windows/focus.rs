#![allow(
    unsafe_code,
    reason = "WinEvent hooks and foreground window snapshots use Win32 handles."
)]

use std::{cell::Cell, io, ptr::null_mut};

use windows_sys::Win32::{
    Foundation::{ERROR_ACCESS_DENIED, ERROR_INVALID_HANDLE, HWND},
    UI::{
        Accessibility::{HWINEVENTHOOK, SetWinEventHook, UnhookWinEvent},
        WindowsAndMessaging::{
            DispatchMessageW, EVENT_SYSTEM_DESKTOPSWITCH, EVENT_SYSTEM_FOREGROUND,
            GetForegroundWindow, GetWindowThreadProcessId, MSG, PM_REMOVE, PeekMessageW,
            WINEVENT_OUTOFCONTEXT, WM_QUIT,
        },
    },
};

use super::native::{active_input_desktop_name, last_error};

const MESSAGE_BUDGET: usize = 64;

thread_local! {
    static FOCUS_EVENTS: Cell<u64> = const { Cell::new(0) };
}

#[derive(Debug)]
pub(super) struct FocusObserver {
    _foreground: EventHook,
    _desktop: EventHook,
    observed_events: u64,
    window: Option<isize>,
    epoch: u64,
}

impl FocusObserver {
    pub(super) fn install(parent_pid: u32, desktop: &[u16]) -> io::Result<Self> {
        let foreground = EventHook::install(EVENT_SYSTEM_FOREGROUND)?;
        let desktop_switch = EventHook::install(EVENT_SYSTEM_DESKTOPSWITCH)?;
        Ok(Self {
            _foreground: foreground,
            _desktop: desktop_switch,
            observed_events: FOCUS_EVENTS.get(),
            window: current_target_window(parent_pid, desktop)?,
            epoch: 0,
        })
    }

    pub(super) fn pump_and_refresh(&mut self, parent_pid: u32) -> io::Result<()> {
        let mut message = MSG::default();
        for _ in 0..MESSAGE_BUDGET {
            // SAFETY: message is an initialized output buffer on the hook's owning thread.
            // Peeking services the out-of-context callback on this same thread.
            if unsafe { PeekMessageW(&raw mut message, null_mut(), 0, 0, PM_REMOVE) } == 0 {
                let observed_events = FOCUS_EVENTS.get();
                let window = foreground_target(parent_pid).map(|window| window as isize);
                if observed_events != self.observed_events || window != self.window {
                    self.epoch = self.epoch.checked_add(1).ok_or_else(|| {
                        io::Error::other("foreground observation epoch exhausted")
                    })?;
                    self.observed_events = observed_events;
                    self.window = window;
                }
                return Ok(());
            }
            if message.message == WM_QUIT {
                return Err(io::Error::other("foreground observation stopped"));
            }
            if !message.hwnd.is_null() {
                // SAFETY: this message came from the current thread's message queue.
                unsafe { DispatchMessageW(&raw const message) };
            }
        }
        Err(io::Error::other("foreground observation backlog"))
    }

    pub(super) fn is_eligible(&self, parent_pid: u32, desktop: &[u16]) -> io::Result<bool> {
        let target = current_target_window(parent_pid, desktop)?;
        Ok(target.is_some() && target == self.window && FOCUS_EVENTS.get() == self.observed_events)
    }

    pub(super) fn epoch(&self) -> u64 {
        self.epoch
    }
}

pub(super) fn current_target_window(parent_pid: u32, desktop: &[u16]) -> io::Result<Option<isize>> {
    let Some(window) = foreground_target(parent_pid) else {
        return Ok(None);
    };
    match active_input_desktop_name() {
        Ok(active) if active.encode_utf16().eq(desktop.iter().copied()) => {}
        Ok(_) => return Ok(None),
        Err(error) => {
            // Secure desktops may reject OpenInputDesktop, and the desktop can disappear while
            // being inspected. Both observations make the current target ineligible.
            if matches!(error.raw_os_error(), Some(code) if code.cast_unsigned() == ERROR_ACCESS_DENIED || code.cast_unsigned() == ERROR_INVALID_HANDLE)
            {
                return Ok(None);
            }
            return Err(error);
        }
    }
    Ok((foreground_target(parent_pid) == Some(window)).then_some(window as isize))
}

fn foreground_target(parent_pid: u32) -> Option<HWND> {
    // SAFETY: both calls inspect the borrowed foreground HWND. The PID output is writable.
    let window = unsafe { GetForegroundWindow() };
    if window.is_null() {
        return None;
    }
    let mut pid = 0;
    let thread = unsafe { GetWindowThreadProcessId(window, &raw mut pid) };
    (thread != 0 && pid == parent_pid).then_some(window)
}

#[derive(Debug)]
struct EventHook(HWINEVENTHOOK);

impl EventHook {
    fn install(event: u32) -> io::Result<Self> {
        // SAFETY: this static callback matches WINEVENTPROC. An out-of-context hook invokes it
        // on the thread which installed the hook and pumps messages.
        let hook = unsafe {
            SetWinEventHook(
                event,
                event,
                null_mut(),
                Some(record_event),
                0,
                0,
                WINEVENT_OUTOFCONTEXT,
            )
        };
        if hook.is_null() {
            return Err(last_error());
        }
        Ok(Self(hook))
    }
}

impl Drop for EventHook {
    fn drop(&mut self) {
        // SAFETY: the hook is owned here and the raw handle keeps EventHook on its owning thread.
        let _ = unsafe { UnhookWinEvent(self.0) };
    }
}

extern "system" fn record_event(
    _hook: HWINEVENTHOOK,
    _event: u32,
    _window: HWND,
    _object: i32,
    _child: i32,
    _thread: u32,
    _time: u32,
) {
    FOCUS_EVENTS.set(FOCUS_EVENTS.get().wrapping_add(1));
}
