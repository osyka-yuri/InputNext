#![allow(
    unsafe_code,
    reason = "This module contains the narrow Win32 calls used for native ownership and input delivery."
)]

use std::io;
use std::mem::size_of;
use std::os::windows::io::{AsHandle, AsRawHandle, BorrowedHandle, FromRawHandle, OwnedHandle};
use std::sync::OnceLock;
use std::sync::atomic::{AtomicU32, Ordering};

use inputnext_keyboard::{Direction, KeyCode, Operation};
use windows_sys::Win32::Foundation::{ERROR_GEN_FAILURE, ERROR_SUCCESS, FILETIME};
use windows_sys::Win32::System::Performance::{QueryPerformanceCounter, QueryPerformanceFrequency};
use windows_sys::Win32::System::SystemInformation::GetTickCount64;
use windows_sys::Win32::System::Threading::{
    CreateEventW, GetCurrentThreadId, GetProcessTimes, ResetEvent, SetEvent,
};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    INPUT, INPUT_0, INPUT_KEYBOARD, KEYBDINPUT, KEYEVENTF_EXTENDEDKEY, KEYEVENTF_KEYUP,
    KEYEVENTF_SCANCODE, SendInput,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    MWMO_INPUTAVAILABLE, MsgWaitForMultipleObjectsEx, QS_ALLINPUT,
};
use windows_sys::Win32::{
    Foundation::HANDLE,
    System::StationsAndDesktops::{
        CloseDesktop, DESKTOP_READOBJECTS, GetProcessWindowStation, GetThreadDesktop,
        GetUserObjectInformationW, OpenInputDesktop, UOI_NAME,
    },
};

static QPC_FREQUENCY: OnceLock<Result<u64, i32>> = OnceLock::new();

pub(super) fn wait_for_messages_and_handles(handles: &[HANDLE], timeout_ms: u32) -> u32 {
    let count = u32::try_from(handles.len()).unwrap_or(u32::MAX);
    // SAFETY: the slice is contiguous and all callers retain the handles throughout the wait.
    unsafe {
        MsgWaitForMultipleObjectsEx(
            count,
            handles.as_ptr(),
            timeout_ms,
            QS_ALLINPUT,
            MWMO_INPUTAVAILABLE,
        )
    }
}

fn create_event(manual_reset: bool) -> io::Result<OwnedHandle> {
    // SAFETY: the unnamed event starts unsignaled and its handle is not inheritable.
    let event = unsafe {
        CreateEventW(
            std::ptr::null(),
            i32::from(manual_reset),
            0,
            std::ptr::null(),
        )
    };
    if event.is_null() {
        return Err(last_error());
    }
    // SAFETY: CreateEventW returned a new owned handle.
    Ok(unsafe { OwnedHandle::from_raw_handle(event.cast()) })
}

fn signal_event(event: &OwnedHandle) -> Result<(), u32> {
    // SAFETY: the borrowed event handle remains owned through the call.
    if unsafe { SetEvent(event.as_raw_handle().cast()) } != 0 {
        return Ok(());
    }
    let error = last_error()
        .raw_os_error()
        .map_or(ERROR_GEN_FAILURE, i32::cast_unsigned);
    Err(if error == ERROR_SUCCESS {
        ERROR_GEN_FAILURE
    } else {
        error
    })
}

#[derive(Debug)]
pub(super) struct WakeEvents {
    delivery: OwnedHandle,
    supervisor: OwnedHandle,
    fault: OwnedHandle,
    failure: AtomicU32,
}

impl WakeEvents {
    pub(super) fn new() -> io::Result<Self> {
        Ok(Self {
            delivery: checked_wake_event(false)?,
            supervisor: checked_wake_event(false)?,
            fault: checked_wake_event(true)?,
            failure: AtomicU32::new(ERROR_SUCCESS),
        })
    }

    pub(super) fn delivery(&self) -> BorrowedHandle<'_> {
        self.delivery.as_handle()
    }

    pub(super) fn supervisor(&self) -> BorrowedHandle<'_> {
        self.supervisor.as_handle()
    }

    pub(super) fn fault(&self) -> BorrowedHandle<'_> {
        self.fault.as_handle()
    }

    pub(super) fn failure_code(&self) -> Option<u32> {
        let code = self.failure.load(Ordering::Acquire);
        (code != ERROR_SUCCESS).then_some(code)
    }

    pub(super) fn wake_delivery(&self) {
        self.signal(&self.delivery);
    }

    pub(super) fn wake_supervisor(&self) {
        self.signal(&self.supervisor);
    }

    fn signal(&self, event: &OwnedHandle) {
        if let Err(code) = signal_event(event) {
            let _ = self.failure.compare_exchange(
                ERROR_SUCCESS,
                code,
                Ordering::AcqRel,
                Ordering::Acquire,
            );
            // The sticky fault is visible to both waiters, even if one consumed an earlier wake.
            if signal_event(&self.fault).is_err() {
                // If even the independent fault event is unusable, try the normal paths once.
                let _ = signal_event(&self.delivery);
                let _ = signal_event(&self.supervisor);
            }
        }
    }
}

fn checked_wake_event(manual_reset: bool) -> io::Result<OwnedHandle> {
    let event = create_event(manual_reset)?;
    signal_event(&event).map_err(|code| io::Error::from_raw_os_error(code.cast_signed()))?;
    // SAFETY: initialization has not shared the new handle with a caller or waiter.
    if unsafe { ResetEvent(event.as_raw_handle().cast()) } == 0 {
        return Err(last_error());
    }
    Ok(event)
}

pub(super) fn current_qpc() -> io::Result<(u64, u64)> {
    let frequency = *QPC_FREQUENCY.get_or_init(|| {
        let mut frequency = 0_i64;
        // SAFETY: QueryPerformanceFrequency writes one initialized i64.
        if unsafe { QueryPerformanceFrequency(&raw mut frequency) } == 0 || frequency <= 0 {
            Err(last_error().raw_os_error().unwrap_or_default())
        } else {
            Ok(frequency.cast_unsigned())
        }
    });
    let frequency = frequency.map_err(io::Error::from_raw_os_error)?;
    let mut qpc = 0_i64;
    // SAFETY: QueryPerformanceCounter writes one initialized i64.
    if unsafe { QueryPerformanceCounter(&raw mut qpc) } == 0 || qpc < 0 {
        return Err(last_error());
    }
    Ok((qpc.cast_unsigned(), frequency))
}

pub(super) fn qpc_is_fresh(captured: u64, now: u64, frequency: u64, max_age_ms: u64) -> bool {
    if captured == 0 || frequency == 0 || now < captured {
        return false;
    }
    (u128::from(now - captured) * 1_000) < (u128::from(frequency) * u128::from(max_age_ms))
}

pub(super) fn send_input(operation: Operation) -> io::Result<()> {
    let (scan, extended) = split_scan_code(operation.key);
    let mut flags = KEYEVENTF_SCANCODE;
    if extended {
        flags |= KEYEVENTF_EXTENDEDKEY;
    }
    if operation.direction == Direction::Up {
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
    let size =
        i32::try_from(size_of::<INPUT>()).map_err(|_| io::Error::other("invalid INPUT size"))?;
    // SAFETY: the input points to one initialized keyboard INPUT and the size matches INPUT.
    if unsafe { SendInput(1, &raw const input, size) } == 1 {
        Ok(())
    } else {
        Err(last_error())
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

pub(super) fn current_desktop_name() -> io::Result<String> {
    // SAFETY: GetThreadDesktop returns a borrowed handle for the running thread.
    let thread_desktop = unsafe { GetThreadDesktop(GetCurrentThreadId()) };
    if thread_desktop.is_null() {
        return Err(last_error());
    }
    let thread_name = user_object_name(thread_desktop)?;
    let station_name = window_station_name()?;
    Ok(format!("{station_name}/{thread_name}"))
}

pub(super) fn active_input_desktop_name() -> io::Result<String> {
    // SAFETY: OpenInputDesktop returns an owned desktop handle on success.
    let desktop = unsafe { OpenInputDesktop(0, 0, DESKTOP_READOBJECTS) };
    if desktop.is_null() {
        return Err(last_error());
    }
    let result = user_object_name(desktop);
    // SAFETY: this is the owned handle returned by OpenInputDesktop.
    unsafe { CloseDesktop(desktop) };
    let desktop_name = result?;
    let station_name = window_station_name()?;
    Ok(format!("{station_name}/{desktop_name}"))
}

fn window_station_name() -> io::Result<String> {
    // SAFETY: GetProcessWindowStation returns a borrowed handle for this process.
    let station = unsafe { GetProcessWindowStation() };
    if station.is_null() {
        return Err(last_error());
    }
    user_object_name(station)
}

fn user_object_name(handle: HANDLE) -> io::Result<String> {
    const CAPACITY_BYTES: u32 = 1024;
    let mut buffer = [0_u16; CAPACITY_BYTES as usize / size_of::<u16>()];
    let mut required = 0_u32;
    // SAFETY: the UTF-16 buffer and size output meet the Win32 alignment and capacity contract.
    if unsafe {
        GetUserObjectInformationW(
            handle,
            UOI_NAME,
            buffer.as_mut_ptr().cast(),
            CAPACITY_BYTES,
            &raw mut required,
        )
    } == 0
    {
        return Err(last_error());
    }
    let length = buffer
        .iter()
        .position(|unit| *unit == 0)
        .filter(|length| *length > 0)
        .ok_or_else(|| io::Error::other("invalid desktop name length"))?;
    String::from_utf16(&buffer[..length]).map_err(|_| io::Error::other("invalid desktop name"))
}

pub(super) fn process_creation_time(handle: HANDLE) -> io::Result<u64> {
    let mut creation = FILETIME::default();
    let mut exit = FILETIME::default();
    let mut kernel = FILETIME::default();
    let mut user = FILETIME::default();
    // SAFETY: all FILETIME output pointers refer to initialized writable locals.
    if unsafe {
        GetProcessTimes(
            handle,
            &raw mut creation,
            &raw mut exit,
            &raw mut kernel,
            &raw mut user,
        )
    } == 0
    {
        return Err(last_error());
    }
    Ok((u64::from(creation.dwHighDateTime) << 32) | u64::from(creation.dwLowDateTime))
}

pub(super) fn uptime_ms() -> u64 {
    // SAFETY: GetTickCount64 has no pointer arguments or preconditions.
    unsafe { GetTickCount64() }
}

pub(super) fn last_error() -> io::Error {
    io::Error::last_os_error()
}

#[cfg(test)]
mod tests {
    use std::io;
    use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
    use std::ptr::null_mut;

    use windows_sys::Win32::{
        Foundation::{DuplicateHandle, ERROR_ACCESS_DENIED, WAIT_OBJECT_0, WAIT_TIMEOUT},
        System::Threading::{
            CreateEventW, GetCurrentProcess, GetCurrentThreadId, SYNCHRONIZATION_SYNCHRONIZE,
            WaitForSingleObject,
        },
        UI::WindowsAndMessaging::{
            MSG, PM_NOREMOVE, PM_REMOVE, PeekMessageW, PostThreadMessageW, WM_APP,
        },
    };

    use super::{WakeEvents, wait_for_messages_and_handles};

    #[test]
    fn wake_fault_remains_visible_after_one_waiter_has_consumed_its_signal() -> io::Result<()> {
        let mut wakes = WakeEvents::new()?;
        let mut wait_only = null_mut();
        // SAFETY: duplicate a live owned handle with wait rights only in the current process.
        let duplicated = unsafe {
            let process = GetCurrentProcess();
            DuplicateHandle(
                process,
                wakes.supervisor.as_raw_handle(),
                process,
                &raw mut wait_only,
                SYNCHRONIZATION_SYNCHRONIZE,
                0,
                0,
            )
        };
        if duplicated == 0 {
            return Err(io::Error::last_os_error());
        }
        // SAFETY: DuplicateHandle returned a new, independently owned handle.
        wakes.supervisor = unsafe { OwnedHandle::from_raw_handle(wait_only) };
        wakes.wake_delivery();
        // SAFETY: both borrowed events remain live throughout the zero-time observations.
        let wait = |event: std::os::windows::io::BorrowedHandle<'_>| unsafe {
            WaitForSingleObject(event.as_raw_handle(), 0)
        };
        assert_eq!(wait(wakes.delivery()), WAIT_OBJECT_0);
        assert_eq!(wait(wakes.delivery()), WAIT_TIMEOUT);
        assert_eq!(wakes.failure_code(), None);

        wakes.wake_supervisor();
        assert_eq!(wakes.failure_code(), Some(ERROR_ACCESS_DENIED));
        assert_eq!(wait(wakes.supervisor()), WAIT_TIMEOUT);
        assert_eq!(wait(wakes.fault()), WAIT_OBJECT_0);
        assert_eq!(wait(wakes.fault()), WAIT_OBJECT_0);
        Ok(())
    }

    #[test]
    fn wait_accepts_kernel_events_and_messages_the_thread_has_already_seen() -> io::Result<()> {
        // SAFETY: create an unnamed private auto-reset event in the signaled state.
        let event = unsafe { CreateEventW(std::ptr::null(), 0, 1, std::ptr::null()) };
        if event.is_null() {
            return Err(io::Error::last_os_error());
        }
        // SAFETY: CreateEventW returned a new owned handle.
        let event = unsafe { OwnedHandle::from_raw_handle(event) };
        let handles = [event.as_raw_handle()];
        assert_eq!(wait_for_messages_and_handles(&handles, 0), WAIT_OBJECT_0);

        let mut message = MSG::default();
        // SAFETY: the initialized writable message buffer also ensures this thread has a queue.
        unsafe { PeekMessageW(&raw mut message, null_mut(), WM_APP, WM_APP, PM_NOREMOVE) };
        // SAFETY: only this test thread's queue receives the application-defined message.
        if unsafe { PostThreadMessageW(GetCurrentThreadId(), WM_APP, 0, 0) } == 0 {
            return Err(io::Error::last_os_error());
        }
        // SAFETY: observe the message while leaving it queued. The wait must still recognize it.
        assert_ne!(
            unsafe { PeekMessageW(&raw mut message, null_mut(), WM_APP, WM_APP, PM_NOREMOVE) },
            0
        );
        assert_eq!(
            wait_for_messages_and_handles(&handles, 0),
            WAIT_OBJECT_0 + 1
        );
        // SAFETY: remove the posted test message from this thread's queue.
        assert_ne!(
            unsafe { PeekMessageW(&raw mut message, null_mut(), WM_APP, WM_APP, PM_REMOVE) },
            0
        );
        assert_eq!(wait_for_messages_and_handles(&handles, 0), WAIT_TIMEOUT);
        Ok(())
    }
}
